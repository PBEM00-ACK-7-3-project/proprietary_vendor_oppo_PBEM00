// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "Backend.h"
#include "Ssc.h"

namespace pbem00::sensors {

struct Attributes {
    std::string name, vendor, type, api;
    bool available{}, physical{};
    int streamType{-1};
    std::vector<float> rates;
    float range{}, resolution{}, power{};

    bool isHardwareStepCounter() const {
        return available && physical && streamType == 1 && type == "step_counter" &&
               name == "lsm6dsm" && vendor == "STMicro" && api == "sns_step_counter.proto";
    }
};

struct Source {
    Info info;
    ssc::Uid uid;
    std::string datatype;
    bool streaming;
    bool needsBias{};
    ssc::Uid calibration{};

    // This on-change source acknowledges request 2 but never emits event 129.
    // Use no remote batching and drain the single local reader instead.
    bool localFlush() const {
        return !streaming && info.type == 8 && datatype == "proximity_fake" &&
               info.name == "stk_stk3x3x" && info.vendor == "sensortek";
    }
};

namespace detail {
using AcceptAttributes = std::function<bool(wire::View)>;
std::vector<Source> mapSources(
        const std::function<int(wire::View, std::vector<ssc::Uid>&, bool)>& find,
        const std::function<int(ssc::Uid, const AcceptAttributes&)>& fetch);
}  // namespace detail

struct Bias {
    uint64_t ticks{};
    int accuracy{};
    std::array<float, 3> value{};
};

// Sensor and bias packets share a QTimer but may be batched independently.
struct Calibration {
    std::array<Bias, 16> history{};
    unsigned next{};
    uint64_t latest{};
    Bias applied{};
    void update(const ssc::Event& event, float range);
    void correct(uint64_t ticks, Sample& sample);
};

struct Sequence {
    int64_t lastNs{};
    uint64_t totalSteps{}, stepTicks{};
    uint32_t previousSteps{};
    bool sawRotation{};
    uint8_t gyroWarmup{};
    int64_t gyroStartNs{};
    float lastLux{-1};
    Calibration bias{};
};

bool readAttributes(wire::View payload, Attributes& attrs);
int lookup(ssc::Endpoint endpoint, wire::View name, std::vector<ssc::Uid>& ids, bool defaultOnly);
int attributes(ssc::Endpoint endpoint, ssc::Uid uid, Attributes& attrs);
std::vector<Source> enumerate(ssc::Endpoint endpoint);
bool translate(const Source& source, const ssc::Event& event, int64_t timeNs,
               Sequence& seq, Sample& out);
int64_t bootNs();
uint64_t counterTicks();
int64_t ticksToNs(uint64_t ticks);

}  // namespace pbem00::sensors
