#pragma once

#include <cstddef>
#include <cstdint>

namespace hubbo::remote {

constexpr uint64_t kPairingAddress = 0xBB0ADCA575ULL;
constexpr uint8_t kPairingChannels[] = {5, 8, 14, 17, 32, 35, 41, 44, 62, 65, 71, 74};
constexpr uint32_t kPairingDwellMs = 74;

struct PairReply {
    uint8_t bytes[22]{};
    uint8_t length = 0;
};

// The receiver side of a user-initiated Harmony pairing. Pipe 0 is the
// shared address, pipe 1 is the offered address, and pipe 2 is its wake address.
class Pairing {
public:
    Pairing(uint64_t address = 0, uint32_t nonce = 0) : address_(address), nonce_(nonce) {}

    enum class Action { Ignore, Reply, Complete, Button };
    Action receive(uint8_t pipe, const uint8_t *p, size_t length, PairReply &reply);
    bool active() const { return phase_ != 0; }
    uint64_t address() const { return address_; }

private:
    uint64_t address_;
    uint32_t nonce_;
    uint8_t phase_ = 0;  // highest reply queued
    uint8_t tag_ = 0;
    uint8_t serialPrefix_[2]{};
};

}  // namespace hubbo::remote
