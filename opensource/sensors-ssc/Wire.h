// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace pbem00::sensors::wire {

using View = std::string_view;
using Bytes = std::string;

// Both QRTR/QMI and protobuf fixed-width fields are little endian.
inline uint64_t load(View s) {
    uint64_t v = 0;
    for (size_t i = 0; i < s.size() && i < 8; ++i) v |= uint64_t(uint8_t(s[i])) << (i * 8);
    return v;
}
inline void put(Bytes& b, uint64_t v, size_t n) {
    for (size_t i = 0; i < n; ++i) { b.push_back(char(v & 255)); v >>= 8; }
}
inline void varint(Bytes& b, uint64_t v) {
    while (v >= 128) { b.push_back(char((v & 127) | 128)); v >>= 7; }
    b.push_back(char(v));
}
inline float asFloat(uint32_t bits) {
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}
inline uint32_t asBits(float f) {
    uint32_t bits;
    memcpy(&bits, &f, sizeof(f));
    return bits;
}

struct Message {
    Bytes bytes;
    Message& number(unsigned field, uint64_t v) {
        varint(bytes, field * 8); varint(bytes, v); return *this;
    }
    Message& fixed32(unsigned field, uint32_t v) {
        varint(bytes, field * 8 + 5); put(bytes, v, 4); return *this;
    }
    Message& fixed64(unsigned field, uint64_t v) {
        varint(bytes, field * 8 + 1); put(bytes, v, 8); return *this;
    }
    Message& blob(unsigned field, View v) {
        varint(bytes, field * 8 + 2); varint(bytes, v.size()); bytes.append(v); return *this;
    }
};

struct Field {
    unsigned id{}, kind{};
    uint64_t value{};
    View bytes;
};

// Only wire types used by the SSC proto2 schema. Views borrow the input packet.
class Reader {
  public:
    explicit Reader(View in) : in_(in) {}
    bool done() const { return !bad_ && in_.empty(); }
    bool next(Field& f) {
        if (bad_ || in_.empty()) return false;
        f = {};
        uint64_t key, n;
        if (!readVarint(key) || key < 8 || key > UINT32_MAX) return fail();
        f.id = key >> 3;
        f.kind = key & 7;
        switch (f.kind) {
            case 0: return readVarint(f.value) || fail();
            case 1: n = 8; break;
            case 2: if (!readVarint(n)) return fail(); break;
            case 5: n = 4; break;
            default: return fail();
        }
        if (n > in_.size()) return fail();
        f.bytes = in_.substr(0, n);
        in_.remove_prefix(n);
        if (f.kind != 2) f.value = load(f.bytes);
        return true;
    }
  private:
    bool fail() { bad_ = true; return false; }
    bool readVarint(uint64_t& v) {
        v = 0;
        for (unsigned shift = 0; shift <= 63 && !in_.empty(); shift += 7) {
            const uint8_t octet = in_.front();
            in_.remove_prefix(1);
            if (shift == 63 && octet > 1) return false;
            v |= uint64_t(octet & 127) << shift;
            if (!(octet & 128)) return true;
        }
        return false;
    }
    View in_;
    bool bad_{};
};

}  // namespace pbem00::sensors::wire
