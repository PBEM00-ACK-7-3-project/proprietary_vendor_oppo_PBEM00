// SPDX-License-Identifier: Apache-2.0
#include "Mapping.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <ctime>
#include <functional>
#include <limits>
#include <numbers>
#include <optional>

namespace pbem00::sensors {
namespace {
using namespace wire;

// sns_std_sensor_attr_id (SEE). Do not infer the fitted device from the JSON inventory.
enum Attribute : unsigned {
    Name = 0, Vendor = 1, Type = 2, Available = 3, Api = 5, Rates = 6, Resolutions = 7,
    ActiveCurrent = 9, Ranges = 11, StreamType = 16, Physical = 21,
    SelectedResolution = 23, SelectedRange = 24,
};

// Keep the provenance of selected values private; public Attributes stays in SSC units.
struct Metadata : Attributes {
    bool selectedRange{}, selectedRes{}, hasRes{};
};

bool values(unsigned id, View bytes, Metadata& attr, unsigned depth) {
    if (depth > 3) return false;
    Reader list(bytes);
    Field item, f;
    while (list.next(item)) {
        if (item.id != 1 || item.kind != 2) continue;
        Reader data(item.bytes);
        while (data.next(f)) {
            if (f.id == 1 && f.kind == 2) {
                if (!values(id, f.bytes, attr, depth + 1)) return false;
            } else if (f.id == 2 && f.kind == 2 && (id <= Type || id == Api)) {
                auto text = f.bytes;
                if (!text.empty() && text.back() == 0) text.remove_suffix(1);
                if (id == Api) {
                    // Unknown APIs must not prevent unrelated sensors from enumerating.
                    attr.api = text.size() <= 256 ? text : View{};
                    continue;
                }
                if (text.size() > 256 || text.find('\0') != View::npos) return false;
                (id == Name ? attr.name : id == Vendor ? attr.vendor : attr.type) = text;
            } else if (f.id == 3 && f.kind == 5) {
                float number = asFloat(f.value);
                if (!std::isfinite(number)) return false;
                switch (id) {
                    case Rates:
                        if (number > 0 && number <= 10000) attr.rates.push_back(number);
                        break;
                    case Ranges:
                    case SelectedRange: attr.range = std::max(attr.range, std::abs(number)); break;
                    case Resolutions:
                    case SelectedResolution:
                        if (number > 0 && (!attr.resolution || number < attr.resolution))
                            attr.resolution = number;
                        break;
                }
            } else if (f.id == 4 && f.kind == 1) {
                if (id == StreamType && f.value <= 2) attr.streamType = f.value;
                if (id == ActiveCurrent && f.value <= 1000000)
                    attr.power = std::max(attr.power, float(f.value) / 1000.0f);
            } else if (f.id == 5 && f.kind == 0) {
                if (id == Available) attr.available = f.value == 1;
                if (id == Physical) attr.physical = f.value == 1;
            }
        }
        if (!data.done()) return false;
    }
    return list.done();
}

template <typename Match>
int waitFor(ssc::Client& client, int transaction, Match match) {
    if (transaction < 0) return transaction;
    const auto deadline = ssc::nowMs() + 450;
    for (;;) {
        auto left = deadline - ssc::nowMs();
        if (left <= 0) return -ETIMEDOUT;
        ssc::Reply reply;
        int rc = client.receive(reply, left);
        if (rc == -EAGAIN || rc == -EINTR) continue;
        if (rc) return rc;
        if (reply.transaction == transaction && reply.error) return reply.error;
        for (const auto& event : reply.events) {
            if (event.id == ssc::kErrorEvent) return -EPROTO;
            if (match(event)) return 0;
        }
    }
}

// The public handle equals the Android type. Never enumerate a virtual fallback
// as a second physical device or turn an empty SUID response into a sensor.
struct Candidate { const char* name; int type; uint32_t flags; };
constexpr uint32_t kWake = 1, kChange = 2, kOnce = 4;
constexpr Candidate kCandidates[] = {
    {"accel", 1, 0}, {"mag", 2, 0}, {"gyro", 4, 0}, {"ambient_light", 5, kChange},
    {"proximity", 8, kChange | kWake}, {"proximity_fake", 8, kChange | kWake},
    {"gravity", 9, 0}, {"linear_acceleration", 10, 0}, {"rotv", 11, 0},
    {"game_rv", 15, 0}, {"sig_motion", 17, kOnce | kWake},
    {"step_counter", 19, kChange}, {"geomag_rv", 20, 0}, {"device_orient", 27, kChange},
};

// These selected pairs are in g and mg/LSB, or dps and dps/LSB. This says
// nothing about event units. Never rescale a generic or already-SI pair.
bool normalizeImu(Metadata& a) {
    if (!a.physical || a.name != "lsm6dsm" || a.vendor != "STMicro" ||
        !a.selectedRange || !a.selectedRes) return false;
    if (a.type == "accel" && a.api == "sns_accel.proto" && a.range == 4 && a.resolution == .122f) {
        constexpr float kStandardGravity = 9.80665f;
        a.range *= kStandardGravity;
        a.resolution *= kStandardGravity / 1000;
        return true;
    }
    if (a.type == "gyro" && a.api == "sns_gyro.proto" && a.range == 2000 && a.resolution == .070f) {
        constexpr float kRadiansPerDegree = std::numbers::pi_v<float> / 180;
        a.range *= kRadiansPerDegree;
        a.resolution *= kRadiansPerDegree;
        return true;
    }
    return false;
}

bool combinedGravity(ssc::Uid uid, const Metadata& a) {
    // Only this discovered QTI source was observed sending six floats in 1025.
    // The capture is an allowlist, never a substitute for a live lookup.
    constexpr ssc::Uid kObserved{0xa74398c0f65bf52eULL, 0xc5d45a2d6850a6a5ULL};
    return uid == kObserved && a.name == "gravity" && a.type == "gravity" &&
           a.vendor == "qualcomm" && a.api == "qti_gravity.proto" && !a.physical &&
           a.streamType == 0 && a.selectedRange && a.range > 0 && a.power > 0;
}

bool descriptor(const Candidate& c, const Attributes& a, Info& out) {
    if (!a.available || a.name.empty() || a.vendor.empty() || a.type != c.name || a.streamType < 0)
        return false;
    int minDelay = 0, maxDelay = 0;
    // Only continuous sensors expose sampling periods. Never advertise a
    // streaming source with Android on-change delays or a one-shot trigger.
    if (c.flags == 0) {
        if (a.streamType != 0 || a.rates.empty()) return false;
        const auto [lo, hi] = std::minmax_element(a.rates.begin(), a.rates.end());
        if (*lo < 0.001f) return false;
        minDelay = int(std::ceil(1000000.0 / *hi));
        maxDelay = std::max(minDelay, int(1000000.0 / *lo));
    } else if (a.streamType == 0 || ((c.flags & kChange) && a.streamType != 1)) {
        return false;
    }
    float range = a.range, res = a.resolution;
    switch (c.type) {
        case 8: range = res = 5; break;  // Binary proximity, Android convention in cm.
        case 11: case 15: case 20: range = 1; res = std::numeric_limits<float>::epsilon(); break;
        case 17: range = res = 1; minDelay = -1; maxDelay = 0; break;
        case 19: range = float(UINT32_MAX); res = 1; break;
        case 27: range = 3; res = 1; break;
        default: if (!(range > 0 && res > 0)) return false;
    }
    out = {c.type, c.type, a.name, a.vendor, range, res, a.power, minDelay, maxDelay, c.flags};
    return true;
}

bool readScalar(View payload, uint32_t& value) {
    Reader r(payload);
    Field f;
    bool found = false;
    while (r.next(f)) {
        if (f.id == 1 && f.kind == 0 && f.value <= UINT32_MAX) { value = f.value; found = true; }
    }
    return r.done() && found;
}

bool readHardwareSteps(View payload, uint32_t& steps) {
    Reader reader(payload);
    Field f;
    bool count = false, status = false;
    while (reader.next(f)) {
        if (f.id == 1) {
            if (count || (f.kind != 5 && !(f.kind == 2 && f.bytes.size() == 4))) return false;
            const float value = asFloat(load(f.bytes));
            // Beyond 2^24 adjacent integers are not distinguishable in a float.
            if (!(value >= 0 && value <= (1u << 24)) || std::trunc(value) != value) return false;
            steps = uint32_t(value);
            count = true;
        } else if (f.id == 2) {
            if (status || f.kind != 0 || f.value < 1 || f.value > 3) return false;
            status = true;
        }
    }
    return reader.done() && count && status;
}

bool readFloats(View payload, Sample& out, size_t needed) {
    Reader r(payload);
    Field f;
    size_t count = 0;
    auto add = [&](float v) {
        if (!std::isfinite(v) || count == out.data.size()) return false;
        out.data[count++] = v;
        return true;
    };
    while (r.next(f)) {
        if (f.id == 1 && f.kind == 5 && !add(asFloat(f.value))) return false;
        if (f.id == 1 && f.kind == 2) {
            if (f.bytes.size() % 4) return false;
            while (!f.bytes.empty()) {
                if (!add(asFloat(load(f.bytes.substr(0, 4))))) return false;
                f.bytes.remove_prefix(4);
            }
        }
        if (f.id == 2 && f.kind == 0 && f.value <= 3) out.accuracy = f.value;
    }
    if (!r.done() || count < needed) return false;
    if ((out.type == 11 || out.type == 20) && count == 4) out.data[4] = -1;
    return true;
}

bool readMetadata(View payload, Metadata& attrs) {
    Metadata result;
    Reader list(payload);
    Field item, f;
    while (list.next(item)) {
        if (item.id != 1 || item.kind != 2) continue;
        wire::Reader r(item.bytes);
        uint64_t id = UINT64_MAX;
        wire::View data;
        while (r.next(f)) {
            if (f.id == 1 && f.kind == 0) id = f.value;
            if (f.id == 2 && f.kind == 2) data = f.bytes;
        }
        if (!r.done() || id > INT32_MAX) return false;
        if ((id == Ranges && result.selectedRange) || (id == Resolutions && result.selectedRes)) continue;
        if (id == Resolutions || id == SelectedResolution) result.hasRes = true;
        if (id == SelectedRange) { result.selectedRange = true; result.range = 0; }
        if (id == SelectedResolution) { result.selectedRes = true; result.resolution = 0; }
        if (!values(id, data, result, 0)) return false;
    }
    if (!list.done() || result.type.empty()) return false;
    attrs = std::move(result);
    return true;
}

using detail::AcceptAttributes;

int requestAttributes(ssc::Endpoint endpoint, ssc::Uid uid, const AcceptAttributes& accept) {
    ssc::Client client(endpoint);
    Message req;
    req.number(1, 0);
    bool malformed = false;
    const int rc = waitFor(client, client.send(uid, ssc::kAttrRequest, req.bytes), [&](const ssc::Event& e) {
        if (e.uid != uid || e.id != ssc::kAttrEvent) return false;
        if (accept(e.payload)) return true;
        malformed = true;
        return false;
    });
    // A rejected payload is not evidence of a silent Registry. Still allow
    // a later valid event within the original discovery budget.
    return rc == -ETIMEDOUT && malformed ? -EBADMSG : rc;
}
}  // namespace

bool readAttributes(wire::View payload, Attributes& attrs) {
    Metadata result;
    if (!readMetadata(payload, result)) return false;
    attrs = std::move(result);
    return true;
}

int lookup(ssc::Endpoint endpoint, wire::View name, std::vector<ssc::Uid>& ids, bool defaultOnly) {
    ssc::Client client(endpoint);
    ids.clear();
    return waitFor(client, client.lookup(name, false, defaultOnly), [&](const ssc::Event& e) {
        std::string type;
        return e.uid == ssc::kLookup && e.id == ssc::kLookupEvent &&
               ssc::readLookup(e.payload, type, ids) && type == name;
    });
}

int attributes(ssc::Endpoint endpoint, ssc::Uid uid, Attributes& attrs) {
    return requestAttributes(endpoint, uid, [&](View payload) { return readAttributes(payload, attrs); });
}

namespace detail {
std::vector<Source> mapSources(
        const std::function<int(View, std::vector<ssc::Uid>&, bool)>& find,
        const std::function<int(ssc::Uid, const AcceptAttributes&)>& fetch) {
    std::vector<Source> result;
    float accelResolution = 0;
    std::optional<Source> linear;
    for (const auto& c : kCandidates) {
        if (std::any_of(result.begin(), result.end(), [&](const auto& entry) {
                return entry.info.handle == c.type;
            })) continue;
        std::vector<ssc::Uid> ids;
        if (find(c.name, ids, true) != 0) continue;
        if (ids.empty() && find(c.name, ids, false) != 0) continue;
        // Never mask an ambiguous, failed or malformed native linear source.
        if (c.type == 10 && ids.empty() && linear) {
            result.push_back(std::move(*linear));
            continue;
        }
        if (ids.size() != 1 || ids.front() == ssc::Uid{}) continue;
        Metadata a;
        if (fetch(ids.front(), [&](View payload) { return readMetadata(payload, a); })) continue;
        // Only the physical LSM6DSM was observed sending an integral 1025 float.
        if (c.type == 19 && !a.isHardwareStepCounter()) continue;
        const bool normalized = normalizeImu(a);
        const bool combined = c.type == 9 && accelResolution > 0 && combinedGravity(ids.front(), a);
        // QTI reports its own SI range, rates and current but omits both resolution attributes.
        if (combined && !a.hasRes) a.resolution = accelResolution;
        Info info;
        if (!descriptor(c, a, info)) continue;
        if (c.type == 1 && normalized) accelResolution = info.resolution;
        result.push_back({std::move(info), ids.front(), c.name, a.streamType == 0});
        const bool gyro = c.type == 4 && normalized;
        const bool mag = c.type == 2 && a.physical && a.name == "mmc3530kj" &&
                         a.vendor == "MEMSIC" && a.api == "sns_mag.proto";
        if (gyro || mag) {
            auto& source = result.back();
            source.needsBias = true;
            const View type = gyro ? "gyro_cal" : "mag_cal";
            std::vector<ssc::Uid> cal;
            Metadata m;
            if (!find(type, cal, false) && cal.size() == 1 && cal[0] != ssc::Uid{} && cal[0] != source.uid &&
                !fetch(cal[0], [&](View payload) { return readMetadata(payload, m); }) &&
                m.type == type && m.available && !m.physical && m.streamType == 1 &&
                m.api == (gyro ? "sns_gyro_cal.proto" : "sns_mag_cal.proto") &&
                m.name == (gyro ? "gyro_cal" : "mag_fusion") && m.vendor == (gyro ? "qualcomm" : "oppo"))
                source.calibration = cal[0];
        }
        if (combined) {
            linear = result.back();  // Same discovered SUID and datatype, second triplet of 1025.
            linear->info.handle = linear->info.type = 10;
        }
    }
    return result;
}
}  // namespace detail

std::vector<Source> enumerate(ssc::Endpoint endpoint) {
    return detail::mapSources(
            [&](View name, std::vector<ssc::Uid>& ids, bool def) { return lookup(endpoint, name, ids, def); },
            [&](ssc::Uid uid, const AcceptAttributes& accept) { return requestAttributes(endpoint, uid, accept); });
}

void Calibration::update(const ssc::Event& e, float range) {
    if (e.id != ssc::kCalEvent || !e.ticks || e.ticks <= latest) return;
    // Accept the bias-only sns_cal_event from this board, never a factory
    // calibration packet with scale factors or a matrix from the physical UID.
    Bias bias{e.ticks};
    Reader r(e.payload);
    Field f;
    size_t n = 0;
    bool status = false;
    while (r.next(f)) {
        if (f.id == 1 && (f.kind == 5 || f.kind == 2)) {
            if (f.bytes.size() % 4) return;
            while (!f.bytes.empty()) {
                const auto v = asFloat(load(f.bytes.substr(0, 4)));
                if (n == bias.value.size() || !std::isfinite(v) || std::abs(v) > range) return;
                bias.value[n++] = v;
                f.bytes.remove_prefix(4);
            }
        } else if (f.id == 4 && f.kind == 0 && !status && f.value <= 3) {
            status = true;
            bias.accuracy = f.value;
        } else return;
    }
    if (!r.done() || n != 3 || !status) return;
    latest = e.ticks;
    if (!bias.accuracy) bias.value = {};
    const auto& last = history[(next + history.size() - 1) % history.size()];
    if (last.ticks && last.value == bias.value && last.accuracy == bias.accuracy) return;
    history[next] = bias;
    next = (next + 1) % history.size();
}

void Calibration::correct(uint64_t ticks, Sample& sample) {
    applied = {};
    for (size_t i = 1; i <= history.size(); ++i) {
        const auto& candidate = history[(next + history.size() - i) % history.size()];
        if (candidate.ticks <= ticks) { applied = candidate; break; }
    }
    // Missing or unreliable bias must not promote an uncorrected raw vector to HIGH.
    sample.accuracy = std::min(sample.accuracy, applied.accuracy);
    for (size_t i = 0; i < 3; ++i) sample.data[i] -= applied.value[i];
}

bool translate(const Source& source, const ssc::Event& e, int64_t timeNs,
               Sequence& seq, Sample& out) {
    if (timeNs <= 0) return false;
    if (source.needsBias && source.calibration != ssc::Uid{} && source.calibration == e.uid) {
        seq.bias.update(e, source.info.maxRange);
        return false;
    }
    if (source.uid != e.uid || timeNs < seq.lastNs) return false;
    out = {};
    out.handle = source.info.handle;
    out.type = source.info.type;
    out.timestampNs = timeNs;
    uint32_t scalar = 0;
    switch (out.type) {
        case 8:
            if (e.id != 769 || !readScalar(e.payload, scalar) || scalar > 1) return false;
            out.data[0] = scalar == 1 ? 0 : source.info.maxRange;
            break;
        case 17:
            if (e.id != 772) return false;
            out.data[0] = 1;
            break;
        case 19: {
            if (source.streaming || source.datatype != "step_counter" || e.id != ssc::kSensorEvent ||
                e.ticks <= seq.stepTicks || timeNs == seq.lastNs || !readHardwareSteps(e.payload, scalar))
                return false;
            // A new subscription reports the cumulative count immediately. A raw
            // reset only rebases the hardware counter; never infer a wrap.
            const bool first = seq.stepTicks == 0;
            const uint32_t previous = seq.previousSteps;
            seq.stepTicks = e.ticks;
            seq.previousSteps = scalar;
            if (!first) {
                if (scalar <= previous) return false;
                seq.totalSteps += scalar - previous;
            }
            out.steps = seq.totalSteps;
            break;
        }
        case 27:
            // 0804 occurs with a stationary, flat phone. It is not a fifth Android
            // rotation. Wait for a valid quadrant without advancing the sample clock.
            if (e.id != 776 || !readScalar(e.payload, scalar) || scalar > 3) return false;
            out.data[0] = scalar;
            break;
        case 1: case 2: case 4: case 5: case 9: case 10: case 11: case 15: case 20: {
            // This SEE generation can combine gravity[0..2] and linear acceleration[3..5].
            const bool combined = out.type == 10 && source.datatype == "gravity";
            const size_t needed = combined ? 6 : out.type == 5 ? 1 : out.type >= 11 ? 4 : 3;
            if (e.id != ssc::kSensorEvent || !readFloats(e.payload, out, needed)) return false;
            if (combined) std::copy_n(out.data.begin() + 3, 3, out.data.begin());
            if (out.type == 4 && seq.gyroWarmup < 7) {
                // At 52 Hz the LSM6DSM marks seven settling samples unreliable,
                // including a ~5 rad/s pulse at rest. Bound by both events and
                // sensor time; never wait for the independent gyro_cal stream.
                constexpr ssc::Uid kGyro{0xbe4bfe881113e717ULL, 0x011ea006282d7f9cULL};
                if (!seq.gyroStartNs) seq.gyroStartNs = timeNs;
                if (!out.accuracy && timeNs - seq.gyroStartNs < 140000000 &&
                    source.needsBias && source.uid == kGyro && source.datatype == "gyro" &&
                    source.info.name == "lsm6dsm" && source.info.vendor == "STMicro") {
                    ++seq.gyroWarmup;
                    return false;
                }
                seq.gyroWarmup = 7;
            }
            if ((out.type == 11 || out.type == 15) && !seq.sawRotation) {
                // The FMQ rotation payload has no status field. On this board rotv's
                // unreliable first frame can be ~171 degrees from the next sample,
                // while game_rv starts with a HIGH identity. Skip at most one frame:
                // during magnetic calibration the entire stream can be unreliable.
                constexpr ssc::Uid kRotv{0xe7117d667c45d44cULL, 0xa0dbd36a00a67b90ULL};
                constexpr ssc::Uid kGameRv{0x89b04b98e3e994f1ULL, 0x985c55d035de43daULL};
                seq.sawRotation = true;
                if (source.info.vendor == "qualcomm") {
                    if (out.type == 11 && source.uid == kRotv && source.datatype == "rotv" &&
                        out.accuracy == 0) return false;
                    if (out.type == 15 && source.uid == kGameRv && source.datatype == "game_rv" &&
                        out.data[0] == 0 && out.data[1] == 0 && out.data[2] == 0 && out.data[3] == 1)
                        return false;
                }
            }
            // The MMC3530KJ can start with a finite but impossible vector. Check
            // per axis, not the norm. A bias must neither hide nor create overflow.
            const auto magInRange = [&] {
                return std::abs(out.data[0]) <= source.info.maxRange &&
                       std::abs(out.data[1]) <= source.info.maxRange &&
                       std::abs(out.data[2]) <= source.info.maxRange;
            };
            if (out.type == 2 && !magInRange()) return false;
            if (source.needsBias) {
                seq.bias.correct(e.ticks, out);
                if (out.type == 2 && !magInRange()) return false;
            }
            if (out.type == 5) {
                if (out.data[0] < 0) return false;
                // The TSL2540's computed lux can exceed its advertised 16-bit range.
                // Saturate only the Android value, never the SSC trace or calibration.
                constexpr ssc::Uid kTsl2540{0x35324c5354736d61ULL, 0x5f5f5f534c413438ULL};
                if (source.uid == kTsl2540 && source.datatype == "ambient_light" &&
                    source.info.name == "tsl2540" && source.info.vendor == "ams AG" &&
                    source.info.maxRange == 65535) {
                    out.data[0] = std::min(out.data[0], source.info.maxRange);
                    // ON_CHANGE compares the delivered lux, not the second DSP field.
                    if (!source.streaming && source.info.flags == kChange) {
                        if (out.data[0] == seq.lastLux) return false;
                        seq.lastLux = out.data[0];
                    }
                }
            }
            break;
        }
        default: return false;
    }
    seq.lastNs = timeNs;
    return true;
}

int64_t bootNs() {
    timespec ts{};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

uint64_t counterTicks() {
#if defined(__aarch64__)
    uint64_t count;
    asm volatile("isb; mrs %0, cntvct_el0" : "=r"(count) :: "memory");
    return count;
#else
    return 0;  // The host can replay frames, but does not share the DSP timebase.
#endif
}

int64_t ticksToNs(uint64_t ticks) {
    // SDM670 QTimer: 19.2 MHz, including deep sleep. Split before multiplying.
    if (ticks / 12 > uint64_t(INT64_MAX / 625 - 1)) return -1;
    return int64_t(ticks / 12 * 625 + ticks % 12 * 625 / 12);
}
}  // namespace pbem00::sensors
