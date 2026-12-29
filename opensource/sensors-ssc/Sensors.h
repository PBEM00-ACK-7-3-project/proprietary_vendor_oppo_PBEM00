// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <aidl/android/hardware/sensors/BnSensors.h>

#include <memory>
#include <vector>

namespace pbem00::sensors {

namespace hal = ::aidl::android::hardware::sensors;
namespace fmq = ::aidl::android::hardware::common::fmq;

template <typename T>
using QueueDescriptor = fmq::MQDescriptor<T, fmq::SynchronizedReadWrite>;

class Sensors final : public hal::BnSensors {
  public:
    Sensors();
    ~Sensors() override;

    bool ready() const;
    bool readyForFramework() const;

    ndk::ScopedAStatus activate(int32_t handle, bool enabled) override;
    ndk::ScopedAStatus batch(int32_t handle, int64_t periodNs, int64_t latencyNs) override;
    ndk::ScopedAStatus configDirectReport(int32_t, int32_t, RateLevel, int32_t*) override;
    ndk::ScopedAStatus flush(int32_t handle) override;
    ndk::ScopedAStatus getSensorsList(std::vector<hal::SensorInfo>* sensors) override;
    ndk::ScopedAStatus initialize(const QueueDescriptor<hal::Event>& events,
                                  const QueueDescriptor<int32_t>& wakeLocks,
                                  const std::shared_ptr<hal::ISensorsCallback>& callback) override;
    ndk::ScopedAStatus injectSensorData(const hal::Event&) override;
    ndk::ScopedAStatus registerDirectChannel(const SharedMemInfo&, int32_t*) override;
    ndk::ScopedAStatus setOperationMode(OperationMode mode) override;
    ndk::ScopedAStatus unregisterDirectChannel(int32_t) override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pbem00::sensors
