// SPDX-License-Identifier: Apache-2.0
#include "Registry.h"

#include "Mapping.h"

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>

namespace pbem00::sensors::registry {
namespace detail {
Result attributeResult(ssc::Uid uid, int rc, bool available, wire::View type) {
    // Never bootstrap from a transport error, a malformed attribute or an unknown SUID.
    constexpr ssc::Uid kRegistry{0x5e2541b4701e2275ULL, 0xe12754a7007f2759ULL};
    if (rc == -ETIMEDOUT && uid == kRegistry) return AttributeTimeout;
    if (rc) return AttributeFailed;
    if (!available) return Unavailable;
    return type == "registry" ? Ready : WrongType;
}

int itemCount(wire::View payload, wire::View group) {
    wire::Reader r(payload);
    wire::Field f;
    wire::View name, data;
    bool named = false, found = false;
    while (r.next(f)) {
        if (f.id == 1) {
            if (named || f.kind != 2) return -EBADMSG;
            named = true;
            name = f.bytes;
        } else if (f.id == 2) {
            if (found || f.kind != 2) return -EBADMSG;
            found = true;
            data = f.bytes;
        }
    }
    if (!name.empty() && !name.back()) name.remove_suffix(1);
    if (!r.done() || !named || !found || name != group) return -EBADMSG;
    wire::Reader list(data);
    int items = 0;
    while (list.next(f)) {
        if (f.id != 3) continue;
        if (f.kind != 2 || f.bytes.empty()) return -EBADMSG;
        ++items;
    }
    return list.done() ? items : -EBADMSG;
}
}  // namespace detail

namespace {
struct Group { const char* name; int items; };
constexpr Group defaults[] = {{"default_sensors.accel", 1}, {"default_sensors.gyro", 1},
    {"default_sensors.mag", 1}, {"default_sensors.ambient_light", 1}, {"default_sensors.proximity", 1}};
constexpr Group leaves[] = {{"lsm6dsm_0_platform.accel.fac_cal.bias", 3},
    {"lsm6dsm_0_platform.accel.fac_cal.corr_mat", 9}, {"tsl2540_platform.als.fac_cal", 2},
    {"tsl2540_platform.coefficient", 12}, {"tsl2540_platform.coefficient_1", 12},
    {"stk3x3x_0_platform.ps.fac_cal", 7}};

// One read-only client per fixed group. A late reply must not satisfy another read.
int readGroup(ssc::Endpoint ep, ssc::Uid uid, const char* group, int64_t deadline) {
    ssc::Client client(ep);
    wire::Message req;
    req.blob(1, wire::View(group, std::strlen(group) + 1));
    const int tx = client.send(uid, 512, req.bytes);
    if (tx < 0) return tx;
    for (;;) {
        const auto left = deadline - ssc::nowMs();
        if (left <= 0) return -ETIMEDOUT;
        ssc::Reply reply;
        const int rc = client.receive(reply, left);
        if (rc == -EINTR || rc == -EAGAIN) continue;
        if (rc) return rc;
        if (reply.transaction == tx && reply.error) return reply.error;
        for (const auto& event : reply.events) {
            if (event.uid != uid) continue;
            if (event.id == ssc::kErrorEvent) return -EPROTO;
            if (event.id == 514) return detail::itemCount(event.payload, group);
        }
    }
}
}  // namespace

Result check(ssc::Endpoint ep, Scope scope, bool verbose) {
    // Boot-time only. Bound the whole group scan, not just each individual read.
    const auto deadline = ssc::nowMs() + 2500;
    std::vector<ssc::Uid> ids;
    int rc = lookup(ep, "registry", ids, false);
    if (verbose) std::printf("registry: lookup=%d count=%zu\n", rc, ids.size());
    if (!rc && ids.empty()) return Empty;
    if (rc || ids.size() != 1) return LookupFailed;
    Attributes attrs;
    const auto start = ssc::nowMs();
    rc = attributes(ep, ids.front(), attrs);
    if (verbose) {
        std::printf("registry: attr=%d elapsed_ms=%" PRId64, rc, ssc::nowMs() - start);
        if (rc) std::printf(" reason=%s\n", std::strerror(-rc));
        else std::printf(" available=%d type_match=%d\n", attrs.available, attrs.type == "registry");
    }
    auto result = detail::attributeResult(ids.front(), rc, attrs.available, attrs.type);
    if (result != Ready) return result;
    auto scan = [&](const auto& groups) {
        for (const auto& [name, expected] : groups) {
            const auto now = ssc::nowMs();
            if (now >= deadline) return ReadFailed;
            const auto count = readGroup(ep, ids.front(), name, std::min(deadline, now + 800));
            if (verbose) std::printf("%s items=%d\n", name, count);
            if (count < 0) return ReadFailed;
            if (count != expected) return GroupMismatch;
        }
        return Ready;
    };
    if (scope != Scope::Board) result = scan(defaults);
    if (result != Ready || scope == Scope::Defaults) return result;
    return scan(leaves);
}
}  // namespace pbem00::sensors::registry
