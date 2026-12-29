// SPDX-License-Identifier: Apache-2.0
#include "Mapping.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>

namespace pbem00::sensors {
namespace {
using namespace std::chrono_literals;

// A QRTR client has one request per SUID. Gravity and linear acceleration
// may share a SUID but still need independent activation, batching and flush.
class Stream {
  public:
    Stream(ssc::Endpoint endpoint, Source source) : source_(std::move(source)), endpoint_(endpoint) {
        periodNs_ = int64_t(source_.info.minDelayUs) * 1000;
    }
    ~Stream() { stop(); }
    const Info& info() const { return source_.info; }

    int configure(int64_t period, int64_t latency) {
        if (period < 0 || latency < 0) return -EINVAL;
        if (source_.streaming) {
            period = std::clamp(period, int64_t(info().minDelayUs) * 1000,
                                int64_t(info().maxDelayUs) * 1000);
        }
        const uint32_t batch = batchBudgetUs(period, latency);
        if (running_) {
            int rc = configureDsp(period, batch);
            if (rc) return rc;
        }
        periodNs_ = period;
        batchUs_ = batch;
        return 0;
    }

    int start(const Backend::Sink& sink) {
        if (running_) return 0;
        if (!sink) return -ENODEV;
        stop();
        client_ = std::make_unique<ssc::Client>(endpoint_);
        if (client_->fd() < 0) return -ENOTCONN;
        control_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (control_ < 0) return -errno;
        sink_ = sink;
        running_ = true;
        worker_ = std::thread([this] { readLoop(); });
        int rc = configureDsp(periodNs_, batchUs_, true);
        if (rc) stop();
        return rc;
    }

    void stop() {
        running_ = false;
        if (worker_.joinable()) {
            notifyReader();
            worker_.join();
        }
        if (control_ >= 0) close(control_);
        control_ = -1;
        client_.reset();
        sink_ = {};
        flushes_ = 0;
        // Preserve the cumulative Android count, not the previous subscription's
        // raw baseline or its calibration cache.
        sequence_ = {.lastNs = sequence_.lastNs, .totalSteps = sequence_.totalSteps};
    }

    int flush() {
        if (!running_ || (info().flags & 14) == 4) return -EINVAL;
        if (source_.localFlush()) return notifyReader();
        return issue(ssc::kFlushRequest, {}, 0);
    }

  private:
    int notifyReader() const {
        while (eventfd_write(control_, 1) < 0) {
            if (errno != EINTR) return -errno;
        }
        return 0;
    }

    uint32_t batchBudgetUs(int64_t period, int64_t latency) const {
        if (source_.localFlush()) return 0;
        if (source_.streaming && (info().type == 1 || info().type == 4)) {
            // SEE's timer doesn't include sample age or delivery to the FMQ. At
            // 20/200 ms the oldest accel/gyro samples reached 216/226 ms. Allow
            // one period (capped at the measured 20 ms) plus 15 ms for jitter.
            const int64_t reserve = std::min<int64_t>(period, 20'000'000) + 15'000'000;
            if (latency <= reserve) return 0;
            latency -= reserve;
        }
        return static_cast<uint32_t>(std::min<int64_t>(latency / 1000, UINT32_MAX));
    }

    int configureDsp(int64_t period, uint32_t batch, bool initial = false) {
        wire::Message payload;
        if (source_.streaming) {
            if (period <= 0) return -EINVAL;
            payload.fixed32(1, wire::asBits(float(1e9 / period)));
        }
        // One extra non-wakeup SUID on this same client, only while active.
        // A period-only change can also change the effective batch window.
        const bool updateBias = source_.calibration != ssc::Uid{} && (initial || batchUs_ != batch);
        if (updateBias) issue(ssc::kOnChange, {}, batch, true);
        const int rc = issue(source_.streaming ? ssc::kConfig : ssc::kOnChange, payload.bytes, batch);
        // A rejected live change leaves the old data subscription in place.
        if (rc && updateBias && !initial && running_) issue(ssc::kOnChange, {}, batchUs_, true);
        return rc;
    }

    // Only the reader receives datagrams: an indication may precede the command ACK.
    int issue(uint32_t id, wire::View payload, uint32_t batch, bool bias = false) {
        std::unique_lock lock(ackMutex_);
        if (!running_) return -ENODEV;
        int tx = client_->send(bias ? source_.calibration : source_.uid, id, payload,
                               !bias && (info().flags & 1) != 0, batch);
        if (tx < 0) return tx;
        waiting_ = tx;
        if (id == ssc::kFlushRequest) ++flushes_;
        if (!ack_.wait_for(lock, 500ms, [this] { return !waiting_ || !running_; })) {
            waiting_ = 0;
            if (bias) return -ETIMEDOUT;
            running_ = false;  // The remote subscription state is no longer known.
            notifyReader();
            return -ETIMEDOUT;
        }
        int rc = waiting_ ? -EIO : status_;
        if (rc && id == ssc::kFlushRequest && flushes_) --flushes_;
        return rc;
    }

    void readLoop() {
        eventfd_t localPending = 0;
        while (running_) {
            ssc::Reply reply;
            // No periodic wakeups. After a no-FIFO flush request, drain every datagram
            // already queued on this socket before appending markers to the same sink.
            int rc = client_->receive(reply, localPending ? 0 : -1, control_);
            if (rc == -ECANCELED) {
                if (!running_ || !source_.localFlush()) break;
                eventfd_t count;
                if (eventfd_read(control_, &count) < 0) {
                    if (errno == EINTR || errno == EAGAIN) continue;
                    break;
                }
                localPending += count;
                continue;
            }
            if (rc == -ETIMEDOUT && localPending) {
                Sample marker{};
                marker.handle = info().handle;
                marker.type = info().type;
                marker.flush = true;
                while (localPending && running_) {
                    sink_(marker);
                    --localPending;
                }
                continue;
            }
            if (rc == -EAGAIN || rc == -EINTR) continue;
            if (rc) break;
            if (reply.transaction) {
                std::lock_guard lock(ackMutex_);
                if (reply.transaction == waiting_) {
                    status_ = reply.error;
                    waiting_ = 0;
                    ack_.notify_one();
                }
            }
            if (reply.events.empty()) continue;
            // Pair the clocks once per datagram, before any sink can block.
            const auto now = counterTicks();
            const auto received = bootNs();
            for (const auto& event : reply.events) {
                if (!running_) break;
                if (event.uid != source_.uid) {
                    if (source_.calibration == ssc::Uid{} || event.uid != source_.calibration) continue;
                    if (event.id == ssc::kErrorEvent) sequence_.bias = {};
                    if (event.id != ssc::kCalEvent) continue;  // Never consume a sensor flush here.
                }
                if (event.id == ssc::kErrorEvent) { running_ = false; break; }
                Sample sample;
                if (event.id == ssc::kFlushEvent) {
                    std::lock_guard lock(ackMutex_);
                    if (!flushes_) continue;
                    --flushes_;
                    sample.handle = info().handle;
                    sample.type = info().type;
                    sample.flush = true;
                } else {
                    const auto age = now && event.ticks && event.ticks <= now ? ticksToNs(now - event.ticks) : -1;
                    const auto timestamp = age < 0 ? 0 : received - age;
                    const bool mapped = age >= 0 && translate(source_, event, timestamp, sequence_, sample);
                    if (!mapped) continue;
                }
                sink_(sample);
                if ((info().flags & 14) == 4 && !sample.flush) running_ = false;
            }
        }
        std::lock_guard lock(ackMutex_);
        running_ = false;
        ack_.notify_one();
    }

    const Source source_;
    const ssc::Endpoint endpoint_;
    int64_t periodNs_{};
    uint32_t batchUs_{};
    Sequence sequence_;
    Backend::Sink sink_;
    std::unique_ptr<ssc::Client> client_;
    std::thread worker_;
    std::atomic<bool> running_{};
    std::mutex ackMutex_;
    std::condition_variable ack_;
    int control_{-1};
    int waiting_{}, status_{};
    unsigned flushes_{};
};
}  // namespace

struct Backend::Impl {
    std::mutex mutex;
    Sink sink;
    std::map<int32_t, std::unique_ptr<Stream>> streams;
};

Backend::Backend() : impl_(std::make_unique<Impl>()) {}
Backend::~Backend() { reset(); }

bool Backend::discover() {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->streams.empty()) return true;
    ssc::Endpoint ep;
    if (ssc::locate(ep, 3000)) return false;
    for (auto& source : enumerate(ep)) {
        int handle = source.info.handle;
        impl_->streams.emplace(handle, std::make_unique<Stream>(ep, std::move(source)));
    }
    return !impl_->streams.empty();
}

std::vector<Info> Backend::list() const {
    std::lock_guard lock(impl_->mutex);
    std::vector<Info> result;
    for (const auto& [_, stream] : impl_->streams) result.push_back(stream->info());
    return result;
}

void Backend::setSink(Sink sink) {
    std::lock_guard lock(impl_->mutex);
    impl_->sink = std::move(sink);
}

int Backend::configure(int32_t handle, int64_t periodNs, int64_t latencyNs) {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->streams.find(handle);
    return it == impl_->streams.end() ? -EINVAL : it->second->configure(periodNs, latencyNs);
}

int Backend::activate(int32_t handle, bool enable) {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->streams.find(handle);
    if (it == impl_->streams.end()) return -EINVAL;
    if (enable) return it->second->start(impl_->sink);
    it->second->stop();
    return 0;
}

int Backend::flush(int32_t handle) {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->streams.find(handle);
    return it == impl_->streams.end() ? -EINVAL : it->second->flush();
}

void Backend::reset() {
    std::lock_guard lock(impl_->mutex);
    for (auto& [_, stream] : impl_->streams) stream->stop();
    impl_->sink = {};
}
}  // namespace pbem00::sensors
