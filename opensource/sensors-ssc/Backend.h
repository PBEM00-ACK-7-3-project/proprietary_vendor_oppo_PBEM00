// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace pbem00::sensors {

// Static PBEM00 inventory. Handles are stable Android type numbers, not indices.
inline constexpr std::array kSensorHandles{1, 2, 4, 5, 8, 9, 10, 11, 15, 17, 19, 20, 27};

struct Info {
    int32_t handle, type;
    std::string name, vendor;
    float maxRange, resolution, power;
    int32_t minDelayUs, maxDelayUs;
    uint32_t flags;
};

struct Sample {
    int32_t handle{}, type{};
    int64_t timestampNs{};
    std::array<float, 16> data{};
    int32_t accuracy{};
    uint64_t steps{};
    bool flush{};
};

class Backend {
  public:
    using Sink = std::function<void(const Sample&)>;
    Backend();
    ~Backend();
    bool discover();
    std::vector<Info> list() const;
    void setSink(Sink sink);
    int configure(int32_t handle, int64_t periodNs, int64_t latencyNs);
    int activate(int32_t handle, bool enable);
    int flush(int32_t handle);
    void reset();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pbem00::sensors
