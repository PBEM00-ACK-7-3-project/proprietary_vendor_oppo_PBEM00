// SPDX-License-Identifier: Apache-2.0
#include "Sensors.h"

#include <android/binder_ibinder.h>
#include <fmq/AidlMessageQueue.h>
#include <fmq/EventFlag.h>
#include <hardware_legacy/power.h>
#include <log/log.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

#include "Backend.h"

namespace pbem00::sensors {
namespace {

using Status = ndk::ScopedAStatus;
using hal::Event;
using hal::ISensors;
using hal::SensorInfo;
using hal::SensorType;
using Payload = Event::EventPayload;
using Tag = Payload::Tag;
using ::android::hardware::EventFlag;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

template <typename T>
using Queue = ::android::AidlMessageQueue<T, fmq::SynchronizedReadWrite>;

constexpr auto kReadAndProcess = ISensors::EVENT_QUEUE_FLAG_BITS_READ_AND_PROCESS;
constexpr auto kEventsRead = ISensors::EVENT_QUEUE_FLAG_BITS_EVENTS_READ;
constexpr auto kAckWritten = ISensors::WAKE_LOCK_QUEUE_FLAG_BITS_DATA_WRITTEN;
constexpr uint32_t kWakeStateChanged = 1u << 24;  // HAL-local bit on the ACK FMQ.
constexpr auto kWakeTimeout = std::chrono::seconds(ISensors::WAKE_LOCK_TIMEOUT_SECONDS);
constexpr char kWakeLockName[] = "SensorsHAL_WAKEUP_PBEM00";
constexpr size_t kPendingLimit = 4096;
constexpr size_t kFlushLimit = 256;

const char* typeString(SensorType type) {
    switch (type) {
        case SensorType::ACCELEROMETER: return "android.sensor.accelerometer";
        case SensorType::MAGNETIC_FIELD: return "android.sensor.magnetic_field";
        case SensorType::GYROSCOPE: return "android.sensor.gyroscope";
        case SensorType::LIGHT: return "android.sensor.light";
        case SensorType::PROXIMITY: return "android.sensor.proximity";
        case SensorType::GRAVITY: return "android.sensor.gravity";
        case SensorType::LINEAR_ACCELERATION: return "android.sensor.linear_acceleration";
        case SensorType::ROTATION_VECTOR: return "android.sensor.rotation_vector";
        case SensorType::GAME_ROTATION_VECTOR: return "android.sensor.game_rotation_vector";
        case SensorType::SIGNIFICANT_MOTION: return "android.sensor.significant_motion";
        case SensorType::STEP_COUNTER: return "android.sensor.step_counter";
        case SensorType::GEOMAGNETIC_ROTATION_VECTOR:
            return "android.sensor.geomagnetic_rotation_vector";
        case SensorType::DEVICE_ORIENTATION: return "android.sensor.device_orientation";
        default: return nullptr;
    }
}

void makeEvent(const Sample& sample, SensorType type, Event* event) {
    event->timestamp = sample.timestampNs;
    event->sensorHandle = sample.handle;
    if (sample.flush) {
        event->sensorType = SensorType::META_DATA;
        event->payload.set<Tag::meta>(
                Payload::MetaData{Payload::MetaData::MetaDataEventType::META_DATA_FLUSH_COMPLETE});
        return;
    }
    event->sensorType = type;
    const auto& d = sample.data;
    switch (type) {
        case SensorType::ACCELEROMETER:
        case SensorType::MAGNETIC_FIELD:
        case SensorType::GYROSCOPE:
        case SensorType::GRAVITY:
        case SensorType::LINEAR_ACCELERATION:
            event->payload.set<Tag::vec3>(Payload::Vec3{
                    d[0], d[1], d[2], static_cast<hal::SensorStatus>(sample.accuracy)});
            break;
        case SensorType::GAME_ROTATION_VECTOR:
            event->payload.set<Tag::vec4>(Payload::Vec4{d[0], d[1], d[2], d[3]});
            break;
        case SensorType::ROTATION_VECTOR:
        case SensorType::GEOMAGNETIC_ROTATION_VECTOR:
            event->payload.set<Tag::data>(Payload::Data{d});
            break;
        case SensorType::STEP_COUNTER:
            event->payload.set<Tag::stepCount>(static_cast<int64_t>(sample.steps));
            break;
        case SensorType::LIGHT:
        case SensorType::PROXIMITY:
        case SensorType::SIGNIFICANT_MOTION:
        case SensorType::DEVICE_ORIENTATION: event->payload.set<Tag::scalar>(d[0]); break;
        default: break;  // Discovery excludes all other types.
    }
}

bool oneShot(int32_t flags) {
    return (flags & SensorInfo::SENSOR_FLAG_BITS_MASK_REPORTING_MODE) ==
           SensorInfo::SENSOR_FLAG_BITS_ONE_SHOT_MODE;
}

Status backendStatus(int result) {
    switch (result) {
        case 0: return Status::ok();
        case -EINVAL:
        case -ENOENT:
        case -ERANGE: return Status::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        case -EOPNOTSUPP:
        case -ENOSYS: return Status::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
        case -EACCES:
        case -EPERM: return Status::fromExceptionCode(EX_SECURITY);
        default: return Status::fromServiceSpecificError(result);
    }
}

struct DeleteFlag {
    void operator()(EventFlag* flag) const { EventFlag::deleteEventFlag(&flag); }
};
using Flag = std::unique_ptr<EventFlag, DeleteFlag>;

template <typename T>
Flag makeFlag(Queue<T>& queue) {
    EventFlag* flag = nullptr;
    if (queue.isValid() && queue.getEventFlagWord() != nullptr &&
        EventFlag::createEventFlag(queue.getEventFlagWord(), &flag) == ::android::OK) {
        queue.getEventFlagWord()->store(0, std::memory_order_release);
    }
    return Flag(flag);
}

struct Session {
    struct Stream {
        SensorType type;
        int32_t flags;
        bool enabled = false;
        bool changing = false;
        size_t awaitingFlush = 0;
    };

    Session(const QueueDescriptor<Event>& eventDesc, const QueueDescriptor<int32_t>& ackDesc,
            const std::shared_ptr<hal::ISensorsCallback>& client,
            const std::vector<SensorInfo>& sensors)
        : events(eventDesc, true),
          acks(ackDesc, true),
          eventFlag(makeFlag(events)),
          ackFlag(makeFlag(acks)),
          callback(client) {
        for (const auto& sensor : sensors) {
            streams.emplace(sensor.sensorHandle, Stream{sensor.type, sensor.flags});
        }
    }

    ~Session() { stop(); }

    bool valid() const { return eventFlag && ackFlag; }

    void start() {
        writer = std::thread([this] { writeEvents(); });
        acknowledger = std::thread([this] { readAcks(); });
    }

    void signalStop() {
        std::lock_guard lock(mutex);
        if (stopping) return;
        stopping = true;
        pendingChanged.notify_all();
        if (eventFlag) eventFlag->wake(kEventsRead);
        if (ackFlag) ackFlag->wake(kWakeStateChanged);
    }

    void stop() {
        signalStop();
        if (writer.joinable()) writer.join();
        if (acknowledger.joinable()) acknowledger.join();
    }

    void push(const Sample& sample) {
        std::lock_guard lock(mutex);
        if (stopping) return;
        const auto it = streams.find(sample.handle);
        if (it == streams.end()) return;
        auto& stream = it->second;
        if (!stream.enabled || sample.type != static_cast<int32_t>(stream.type)) return;
        if (sample.flush) {
            if (stream.awaitingFlush == 0) return;
        } else if (pending.size() >= kPendingLimit) {
            // Do not block a backend callback, even when it runs inside a control request.
            // Accepted flushes have separately reserved space and are never dropped on overflow.
            if (!overflowLogged) ALOGW("Sensors event backlog full; dropping new samples");
            overflowLogged = true;
            return;
        }
        Event event{};
        makeEvent(sample, stream.type, &event);
        if (sample.flush) --stream.awaitingFlush;
        if (oneShot(stream.flags)) stream.enabled = false;
        pending.push_back(event);
        pendingChanged.notify_one();
    }

    void discardLocked(int32_t handle, Stream& stream) {
        flushes -= stream.awaitingFlush;
        stream.awaitingFlush = 0;
        pending.erase(std::remove_if(pending.begin(), pending.end(),
                                     [&](const Event& event) {
                                         if (event.sensorHandle != handle) return false;
                                         if (event.sensorType == SensorType::META_DATA) --flushes;
                                         return true;
                                     }),
                      pending.end());
    }

    void writeEvents() {
        while (true) {
            std::unique_lock lock(mutex);
            pendingChanged.wait(lock, [&] {
                return stopping || (!pending.empty() &&
                                    !streams.find(pending.front().sensorHandle)->second.changing);
            });
            if (stopping) return;

            std::array<Event, 32> batch;
            const auto capacity = std::min(events.availableToWrite(), batch.size());
            if (capacity == 0) {
                lock.unlock();
                uint32_t bits = 0;
                eventFlag->wait(kEventsRead, &bits);
                continue;
            }
            size_t count = 0;
            size_t wakeCount = 0;
            size_t completedFlushes = 0;
            for (const auto& event : pending) {
                if (count == capacity) break;
                const auto& stream = streams.find(event.sensorHandle)->second;
                if (stream.changing) break;
                batch[count++] = event;
                if (stream.flags & SensorInfo::SENSOR_FLAG_BITS_WAKE_UP) ++wakeCount;
                if (event.sensorType == SensorType::META_DATA) ++completedFlushes;
            }

            // Hold the real partial wake lock and account for these events before making
            // them visible; the reader may ACK as soon as the FMQ write commits.
            const bool hadLock = wakeLockHeld;
            if (wakeCount != 0 && !hadLock) {
                const int result = acquire_wake_lock(PARTIAL_WAKE_LOCK, kWakeLockName);
                if (result != 0) {
                    if (!acquireFailureLogged)
                        ALOGE("Acquiring %s failed: %d", kWakeLockName, result);
                    acquireFailureLogged = true;
                    pendingChanged.wait_for(lock, 100ms, [&] { return stopping; });
                    continue;
                }
                wakeLockHeld = true;
                acquireFailureLogged = false;
            }
            outstandingWakeEvents += wakeCount;
            if (!events.write(batch.data(), count)) {
                outstandingWakeEvents -= wakeCount;
                if (wakeCount != 0 && !hadLock) {
                    releaseWakeLockLocked();
                    if (wakeLockHeld) ackFlag->wake(kWakeStateChanged);
                }
                lock.unlock();
                uint32_t bits = 0;
                eventFlag->wait(kEventsRead, &bits, 100'000'000);
                continue;
            }
            if (wakeCount != 0) {
                wakeDeadline = Clock::now() + kWakeTimeout;
                if (!hadLock) ackFlag->wake(kWakeStateChanged);
            }
            for (size_t i = 0; i < count; ++i) pending.pop_front();
            flushes -= completedFlushes;
            eventFlag->wake(kReadAndProcess);
        }
    }

    void readAcks() {
        while (true) {
            int64_t timeoutNs = 0;
            {
                std::lock_guard lock(mutex);
                if (stopping) {
                    releaseWakeLockLocked();
                    return;
                }
                std::array<int32_t, 64> counts;
                const auto available = acks.availableToRead();
                const auto count = std::min(available, counts.size());
                const bool read = count != 0 && acks.read(counts.data(), count);
                if (read) {
                    for (size_t i = 0; i < count; ++i) {
                        if (counts[i] > 0) {
                            outstandingWakeEvents -= std::min(outstandingWakeEvents,
                                                              static_cast<uint64_t>(counts[i]));
                        }
                    }
                }

                const auto now = Clock::now();
                if (wakeLockHeld && (outstandingWakeEvents == 0 || now >= wakeDeadline)) {
                    // Retain the ACK debt on timeout. A late ACK must not release a newer
                    // lock early; debt is discarded only at the session boundary.
                    releaseWakeLockLocked();
                }
                if (wakeLockHeld) {
                    const auto delay = outstandingWakeEvents != 0 && wakeDeadline > now
                                               ? wakeDeadline - now
                                               : 100ms;
                    timeoutNs = std::max<int64_t>(
                            1, std::chrono::duration_cast<std::chrono::nanoseconds>(delay).count());
                }
                if (read && available > count) continue;
            }
            uint32_t bits = 0;
            ackFlag->wait(kAckWritten | kWakeStateChanged, &bits, timeoutNs);
        }
    }

    void releaseWakeLockLocked() {
        if (!wakeLockHeld) return;
        const int result = release_wake_lock(kWakeLockName);
        if (result == 0)
            wakeLockHeld = false;
        else
            ALOGE("Releasing %s failed: %d", kWakeLockName, result);
    }

    Queue<Event> events;
    Queue<int32_t> acks;
    const Flag eventFlag;
    const Flag ackFlag;
    const std::shared_ptr<hal::ISensorsCallback> callback;
    ndk::ScopedAIBinder_DeathRecipient deathRecipient;

    // Sink callbacks and FMQ workers take only this mutex, never the HAL control mutex.
    std::mutex mutex;
    std::condition_variable pendingChanged;
    std::map<int32_t, Stream> streams;
    std::deque<Event> pending;
    bool stopping = false;
    bool overflowLogged = false;
    size_t flushes = 0;  // Requested but not yet published, including queued markers.
    uint64_t outstandingWakeEvents = 0;
    bool wakeLockHeld = false;
    bool acquireFailureLogged = false;
    Clock::time_point wakeDeadline{};
    std::thread writer;
    std::thread acknowledger;
};

}  // namespace

struct Sensors::Impl {
    struct DeathCookie {
        std::weak_ptr<Sensors> service;
        std::weak_ptr<Session> session;
    };

    Impl() {
        if (!backend.discover()) return;
        for (const auto& info : backend.list()) {
            const auto type = static_cast<SensorType>(info.type);
            const char* typeName = typeString(type);
            if (typeName == nullptr) continue;
            if (find(info.handle) != nullptr) {
                ALOGW("Ignoring duplicate sensor handle %d", info.handle);
                continue;
            }
            SensorInfo sensor{};
            sensor.sensorHandle = info.handle;
            sensor.type = type;
            sensor.typeAsString = typeName;
            sensor.name = info.name;
            sensor.vendor = info.vendor;
            sensor.version = 1;
            sensor.maxRange = info.maxRange;
            sensor.resolution = info.resolution;
            sensor.power = info.power;
            sensor.minDelayUs = info.minDelayUs;
            sensor.maxDelayUs = info.maxDelayUs;
            // Advertise only the static reporting mode and wake-up support.
            constexpr uint32_t supportedFlags =
                    uint32_t{SensorInfo::SENSOR_FLAG_BITS_WAKE_UP} |
                    uint32_t{SensorInfo::SENSOR_FLAG_BITS_MASK_REPORTING_MODE};
            sensor.flags = static_cast<int32_t>(info.flags & supportedFlags);

            if (type == SensorType::STEP_COUNTER) {
                sensor.requiredPermission = "android.permission.ACTIVITY_RECOGNITION";
            }
            sensors.push_back(std::move(sensor));
        }
    }

    ~Impl() { clearSessionLocked(); }

    const SensorInfo* find(int32_t handle) const {
        const auto it = std::find_if(sensors.begin(), sensors.end(), [&](const SensorInfo& sensor) {
            return sensor.sensorHandle == handle;
        });
        return it == sensors.end() ? nullptr : &*it;
    }

    void clearSessionLocked() {
        if (!session) return;
        auto old = std::move(session);
        old->stop();
        // reset may wait for a sink callback. Never hold Session::mutex here (or
        // across any other Backend call).
        backend.reset();
        old->deathRecipient.set(nullptr);
    }

    static void clientDied(void* opaque) {
        auto* cookie = static_cast<DeathCookie*>(opaque);
        auto session = cookie->session.lock();
        if (!session) return;
        session->signalStop();
        if (auto service = cookie->service.lock()) {
            auto& impl = *service->impl_;
            std::lock_guard lock(impl.control);
            if (impl.session == session) impl.clearSessionLocked();
        }
    }

    static void clientUnlinked(void* opaque) { delete static_cast<DeathCookie*>(opaque); }

    Backend backend;
    std::vector<SensorInfo> sensors;  // Immutable after discovery.
    std::mutex control;  // Serializes Binder control calls, resets and client death handling.
    std::shared_ptr<Session> session;
};

Sensors::Sensors() : impl_(std::make_unique<Impl>()) {}
Sensors::~Sensors() = default;

bool Sensors::ready() const {
    return !impl_->sensors.empty();
}

bool Sensors::readyForFramework() const {
    // The published list is immutable. Never lock in a partial discovery during
    // Registry startup: let init retry rather than advertising missing features.
    if (impl_->sensors.size() != kSensorHandles.size()) return false;
    for (int32_t handle : kSensorHandles) {
        const auto* info = impl_->find(handle);
        if (!info || info->type != static_cast<SensorType>(handle)) return false;
    }
    return true;
}

Status Sensors::getSensorsList(std::vector<SensorInfo>* sensors) {
    *sensors = impl_->sensors;
    return ready() ? Status::ok() : Status::fromExceptionCode(EX_ILLEGAL_STATE);
}

Status Sensors::initialize(const QueueDescriptor<Event>& events,
                           const QueueDescriptor<int32_t>& acks,
                           const std::shared_ptr<hal::ISensorsCallback>& callback) {
    std::lock_guard lock(impl_->control);
    impl_->clearSessionLocked();
    if (!ready()) return Status::fromExceptionCode(EX_ILLEGAL_STATE);
    if (!callback) return Status::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    auto binder = callback->asBinder();
    if (!binder.get()) return Status::fromExceptionCode(EX_ILLEGAL_ARGUMENT);

    auto session = std::make_shared<Session>(events, acks, callback, impl_->sensors);
    if (!session->valid()) return Status::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    if (AIBinder_isRemote(binder.get())) {
        session->deathRecipient.set(AIBinder_DeathRecipient_new(Impl::clientDied));
        if (!session->deathRecipient.get())
            return Status::fromServiceSpecificError(ERROR_NO_MEMORY);
        AIBinder_DeathRecipient_setOnUnlinked(session->deathRecipient.get(), Impl::clientUnlinked);
        // Binder owns the cookie through onUnlinked, even if linkToDeath fails.
        auto* cookie = new Impl::DeathCookie{ref<Sensors>(), session};
        const auto result =
                AIBinder_linkToDeath(binder.get(), session->deathRecipient.get(), cookie);
        if (result != STATUS_OK) return Status::fromStatus(result);
    }
    impl_->session = session;
    session->start();
    impl_->backend.setSink([weak = std::weak_ptr<Session>(session)](const Sample& sample) {
        if (auto current = weak.lock()) current->push(sample);
    });
    {
        std::lock_guard io(session->mutex);
        if (!session->stopping) return Status::ok();
    }
    impl_->clearSessionLocked();
    return Status::fromStatus(STATUS_DEAD_OBJECT);
}

Status Sensors::activate(int32_t handle, bool enabled) {
    if (!impl_->find(handle)) return Status::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    std::lock_guard lock(impl_->control);
    const auto& session = impl_->session;
    if (!session) return Status::fromExceptionCode(EX_ILLEGAL_STATE);
    auto& stream = session->streams.find(handle)->second;
    {
        std::lock_guard io(session->mutex);
        if (session->stopping) return Status::fromStatus(STATUS_DEAD_OBJECT);
        if (stream.enabled == enabled) {
            if (!enabled) {
                session->discardLocked(handle, stream);
                session->pendingChanged.notify_one();
            }
            return Status::ok();
        }
        // Allow an inline sample from activate(true), but don't publish it until success.
        stream.changing = true;
        if (enabled) stream.enabled = true;
    }
    const int result = impl_->backend.activate(handle, enabled);
    {
        std::lock_guard io(session->mutex);
        if ((enabled && result != 0) || (!enabled && result == 0)) {
            stream.enabled = false;
            session->discardLocked(handle, stream);
        }
        stream.changing = false;
        session->pendingChanged.notify_one();
    }
    return backendStatus(result);
}

Status Sensors::batch(int32_t handle, int64_t periodNs, int64_t latencyNs) {
    const auto* sensor = impl_->find(handle);
    if (!sensor || periodNs < 0 || latencyNs < 0) {
        return Status::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    const int64_t minNs = int64_t{sensor->minDelayUs} * 1000;
    const int64_t maxNs = int64_t{sensor->maxDelayUs} * 1000;
    if (minNs > 0) periodNs = std::max(periodNs, minNs);
    if (maxNs > 0 && maxNs >= minNs) periodNs = std::min(periodNs, maxNs);
    std::lock_guard lock(impl_->control);
    if (!impl_->session) return Status::fromExceptionCode(EX_ILLEGAL_STATE);
    {
        std::lock_guard io(impl_->session->mutex);
        if (impl_->session->stopping) return Status::fromStatus(STATUS_DEAD_OBJECT);
    }
    return backendStatus(impl_->backend.configure(handle, periodNs, latencyNs));
}

Status Sensors::flush(int32_t handle) {
    const auto* sensor = impl_->find(handle);
    if (!sensor || oneShot(sensor->flags)) return Status::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    std::lock_guard lock(impl_->control);
    const auto& session = impl_->session;
    if (!session) return Status::fromExceptionCode(EX_ILLEGAL_STATE);
    auto& stream = session->streams.find(handle)->second;
    {
        std::lock_guard io(session->mutex);
        if (session->stopping) return Status::fromStatus(STATUS_DEAD_OBJECT);
        if (!stream.enabled) return Status::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        if (session->flushes >= kFlushLimit) return Status::fromServiceSpecificError(-EAGAIN);
        ++stream.awaitingFlush;
        ++session->flushes;
    }
    const int result = impl_->backend.flush(handle);
    if (result != 0) {
        std::lock_guard io(session->mutex);
        // A backend failure normally produces no marker. If the marker arrived
        // before a control reply timed out, the flush did complete.
        if (stream.awaitingFlush == 0) return Status::ok();
        --stream.awaitingFlush;
        --session->flushes;
    }
    return backendStatus(result);
}

Status Sensors::setOperationMode(OperationMode mode) {
    if (mode == OperationMode::NORMAL) return Status::ok();
    if (mode == OperationMode::DATA_INJECTION)
        return Status::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    return Status::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
}

Status Sensors::injectSensorData(const Event&) {
    return Status::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}
Status Sensors::registerDirectChannel(const SharedMemInfo&, int32_t*) {
    return Status::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}
Status Sensors::unregisterDirectChannel(int32_t) {
    return Status::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}
Status Sensors::configDirectReport(int32_t, int32_t, RateLevel, int32_t*) {
    return Status::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

}  // namespace pbem00::sensors
