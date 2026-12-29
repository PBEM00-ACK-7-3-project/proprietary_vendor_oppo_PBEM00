// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "Wire.h"
#include <vector>

namespace pbem00::sensors::ssc {

struct Uid {
    uint64_t low{}, high{};
    bool operator==(const Uid&) const = default;
};
struct Endpoint { uint32_t node{}, port{}; };
struct Event { Uid uid; uint32_t id{}; uint64_t ticks{}; wire::Bytes payload; };
struct Reply {
    int error{};
    uint16_t transaction{};
    std::vector<Event> events;
};
constexpr Uid kLookup{0xababababababababULL, 0xababababababababULL};
constexpr uint32_t kLookupRequest = 512, kLookupEvent = 768;
constexpr uint32_t kAttrRequest = 1, kAttrEvent = 128, kFlushRequest = 2, kFlushEvent = 129;
constexpr uint32_t kErrorEvent = 130;
constexpr uint32_t kConfig = 513, kOnChange = 514, kCalEvent = 1022, kSensorEvent = 1025;

int64_t nowMs();
int locate(Endpoint& endpoint, int timeoutMs);
bool decode(wire::View frame, Reply& reply);
bool readLookup(wire::View payload, std::string& name, std::vector<Uid>& ids);
wire::Bytes request(Uid uid, uint32_t id, wire::View payload, bool wake, uint32_t batchUs = 0);

// One socket per independent SEE client. Closing it releases all of its requests.
class Client {
  public:
    explicit Client(Endpoint endpoint);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    int fd() const { return fd_; }
    int lookup(wire::View name, bool updates = false, bool defaultOnly = false);
    int send(Uid uid, uint32_t id, wire::View payload, bool wake = true, uint32_t batchUs = 0);
    // An optional control eventfd interrupts an otherwise idle reader with -ECANCELED.
    int receive(Reply& reply, int timeoutMs, int controlFd = -1);
  private:
    Endpoint endpoint_;
    int fd_;
    uint16_t transaction_{};
};

}  // namespace pbem00::sensors::ssc
