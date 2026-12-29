// SPDX-License-Identifier: Apache-2.0
#include "Ssc.h"

#include <cerrno>
#include <ctime>
#include <linux/qrtr.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace pbem00::sensors::ssc {
using namespace wire;
namespace {
constexpr uint32_t kService = 400;
constexpr uint16_t kRequest = 0x20, kReport = 0x21, kJumbo = 0x22;
constexpr size_t kMaxRequest = 1000;
constexpr size_t kMaxFrame = 65536;

sockaddr_qrtr address(Endpoint ep) {
    sockaddr_qrtr addr{};
    addr.sq_family = AF_QIPCRTR;
    addr.sq_node = ep.node;
    addr.sq_port = ep.port;
    return addr;
}

int readPacket(int fd, sockaddr_qrtr& peer, Bytes& packet, int timeoutMs, int controlFd = -1) {
    pollfd p[] = {{fd, POLLIN, 0}, {controlFd, POLLIN, 0}};
    int rc = poll(p, controlFd < 0 ? 1 : 2, timeoutMs);
    if (rc < 0) return -errno;
    if (!rc) return -ETIMEDOUT;
    if (p[1].revents & POLLIN) return -ECANCELED;
    if (!(p[0].revents & POLLIN)) return -ENETRESET;
    socklen_t n = sizeof(peer);
    packet.resize(kMaxFrame);
    ssize_t len = recvfrom(fd, packet.data(), packet.size(), MSG_TRUNC | MSG_DONTWAIT,
                           reinterpret_cast<sockaddr*>(&peer), &n);
    if (len < 0) return -errno;
    if (size_t(len) > packet.size() || n != sizeof(peer) || peer.sq_family != AF_QIPCRTR)
        return -EBADMSG;
    packet.resize(len);
    return 0;
}

bool parseUid(View input, Uid& uid) {
    Reader r(input);
    unsigned mask = 0;
    Field f;
    while (r.next(f)) {
        if (f.id == 1 && f.kind == 1) { uid.low = f.value; mask |= 1; }
        if (f.id == 2 && f.kind == 1) { uid.high = f.value; mask |= 2; }
    }
    return r.done() && mask == 3 && (uid.low || uid.high);
}

bool parseEvents(View input, std::vector<Event>& events) {
    Reader reader(input);
    Field f;
    Uid uid;
    bool haveUid = false;
    while (reader.next(f)) {
        if (f.kind != 2) continue;
        if (f.id == 1) {
            if (haveUid || !parseUid(f.bytes, uid)) return false;
            haveUid = true;
        } else if (f.id == 2) {
            Reader r(f.bytes);
            Event event;
            Field e;
            unsigned fields = 0;
            while (r.next(e)) {
                if (e.id == 1 && e.kind == 5) { event.id = e.value; fields |= 1; }
                if (e.id == 2 && e.kind == 1) { event.ticks = e.value; fields |= 2; }
                if (e.id == 3 && e.kind == 2) event.payload = e.bytes;
            }
            if (!r.done() || fields != 3 || events.size() >= 4096) return false;
            events.push_back(std::move(event));
        }
    }
    if (!reader.done() || !haveUid || events.empty()) return false;
    for (auto& event : events) event.uid = uid;
    return true;
}
}  // namespace

int64_t nowMs() {
    timespec t{};
    clock_gettime(CLOCK_BOOTTIME, &t);
    return int64_t(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

int locate(Endpoint& endpoint, int timeoutMs) {
    int fd = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -errno;
    struct Close { int fd; ~Close() { close(fd); } } guard{fd};
    sockaddr_qrtr local{};
    socklen_t len = sizeof(local);
    if (getsockname(fd, reinterpret_cast<sockaddr*>(&local), &len) < 0) return -errno;
    local.sq_port = QRTR_PORT_CTRL;
    qrtr_ctrl_pkt query{};
    query.cmd = QRTR_TYPE_NEW_LOOKUP;
    query.server.service = kService;
    if (sendto(fd, &query, sizeof(query), 0, reinterpret_cast<sockaddr*>(&local), len) < 0)
        return -errno;
    auto end = nowMs() + timeoutMs;
    Bytes packet;
    for (;;) {
        sockaddr_qrtr peer{};
        auto remaining = end - nowMs();
        if (remaining <= 0) return -ETIMEDOUT;
        int rc = readPacket(fd, peer, packet, remaining);
        if (rc == -EINTR || rc == -EAGAIN) continue;
        if (rc) return rc;
        if (peer.sq_port != QRTR_PORT_CTRL || packet.size() < sizeof(qrtr_ctrl_pkt)) continue;
        qrtr_ctrl_pkt msg{};
        memcpy(&msg, packet.data(), sizeof(msg));
        if (msg.cmd == QRTR_TYPE_NEW_SERVER && msg.server.service == kService &&
            msg.server.instance == 1 && msg.server.port && msg.server.node) {
            endpoint = {msg.server.node, msg.server.port};
            return 0;
        }
    }
}

bool readLookup(View payload, std::string& name, std::vector<Uid>& ids) {
    Reader reader(payload);
    name.clear();
    ids.clear();
    Field f;
    while (reader.next(f)) {
        if (f.kind != 2) continue;
        if (f.id == 1) {
            if (f.bytes.size() > 128) return false;
            name.assign(f.bytes);
            if (!name.empty() && !name.back()) name.pop_back();
        } else if (f.id == 2) {
            Uid uid;
            if (ids.size() >= 64 || !parseUid(f.bytes, uid)) return false;
            ids.push_back(uid);
        }
    }
    return reader.done() && !name.empty();
}

Bytes request(Uid uid, uint32_t id, View payload, bool wake, uint32_t batchUs) {
    Message suid, suspend, body, req;
    suid.fixed64(1, uid.low).fixed64(2, uid.high);
    suspend.number(1, 1).number(2, wake ? 0 : 1);  // APSS processor, delivery type
    if (batchUs) body.blob(1, Message().number(1, batchUs).bytes);
    body.blob(2, payload);
    return req.blob(1, suid.bytes).fixed32(2, id).blob(3, suspend.bytes).blob(4, body.bytes).bytes;
}

bool decode(View frame, Reply& reply) {
    if (frame.size() < 7 || load(frame.substr(5, 2)) != frame.size() - 7) return false;
    const auto type = uint8_t(frame[0]);
    const auto id = load(frame.substr(3, 2));
    const bool response = type == 2 && id == kRequest;
    if (!response && !(type == 4 && (id == kReport || id == kJumbo))) return false;
    Reply result;
    if (response) result.transaction = load(frame.substr(1, 2));
    bool found = false;
    frame.remove_prefix(7);
    while (!frame.empty()) {
        if (frame.size() < 3) return false;
        auto tag = uint8_t(frame[0]);
        auto n = load(frame.substr(1, 2));
        frame.remove_prefix(3);
        if (n > frame.size()) return false;
        auto value = frame.substr(0, n);
        frame.remove_prefix(n);
        if (tag == 2) {
            if (found) return false;
            found = true;
            if (response) {
                if (n != 4) return false;
                if (load(value.substr(0, 2))) result.error = -EREMOTEIO;
            } else if (n < 2 || load(value.substr(0, 2)) != n - 2 ||
                       !parseEvents(value.substr(2), result.events)) return false;
        } else if (response && tag == 0x11 && load(value)) {
            result.error = -EPROTO;
        }
    }
    if (!found) return false;
    reply = std::move(result);
    return true;
}

Client::Client(Endpoint endpoint) : endpoint_(endpoint),
    fd_(socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)) {}
Client::~Client() { if (fd_ >= 0) close(fd_); }

int Client::lookup(View name, bool updates, bool defaultOnly) {
    Message msg;
    msg.blob(1, name).number(2, updates).number(3, defaultOnly);
    return send(kLookup, kLookupRequest, msg.bytes);
}

int Client::send(Uid uid, uint32_t id, View payload, bool wake, uint32_t batchUs) {
    if (fd_ < 0) return -ENOTCONN;
    Bytes body = request(uid, id, payload, wake, batchUs);
    if (body.size() > kMaxRequest) return -EMSGSIZE;
    if (++transaction_ == 0) ++transaction_;
    Bytes frame(1, '\0');
    put(frame, transaction_, 2); put(frame, kRequest, 2); put(frame, body.size() + 5, 2);
    put(frame, 1, 1); put(frame, body.size() + 2, 2); put(frame, body.size(), 2);
    frame.append(body);
    auto peer = address(endpoint_);
    ssize_t n = sendto(fd_, frame.data(), frame.size(), 0, reinterpret_cast<sockaddr*>(&peer), sizeof(peer));
    return n < 0 ? -errno : transaction_;
}

int Client::receive(Reply& reply, int timeoutMs, int controlFd) {
    if (fd_ < 0) return -ENOTCONN;
    sockaddr_qrtr peer{};
    Bytes frame;
    int rc = readPacket(fd_, peer, frame, timeoutMs, controlFd);
    if (rc) return rc;
    if (peer.sq_node != endpoint_.node || peer.sq_port != endpoint_.port) return -EAGAIN;
    return decode(frame, reply) ? 0 : -EBADMSG;
}

}  // namespace pbem00::sensors::ssc
