#include "hubbo/remote/pairing.h"

#include <algorithm>

#include "hubbo/remote/packet.h"

namespace hubbo::remote {
namespace {

uint8_t checksum(const uint8_t *p, size_t length) {
    uint8_t sum = 0;
    for (size_t i = 0; i < length; ++i) sum += p[i];
    return static_cast<uint8_t>(0u - sum);
}

bool isHarmonyRemote(const uint8_t *p) {
    // Harmony Smart Control and Companion product IDs, remote device type.
    return p[9] == 0x40 && (p[10] == 0x1E || p[10] == 0x26 || p[10] == 0x27) && p[13] == 7;
}

}  // namespace

Pairing::Action Pairing::receive(uint8_t pipe, const uint8_t *p, size_t length, PairReply &reply) {
    reply = {};
    if (length != 22 && length != kButtonPacketLength) return Action::Ignore;
    if (checksum(p, length) != 0) return Action::Ignore;

    if (length == kButtonPacketLength) {
        if (phase_ != 3 || pipe != 1) return Action::Ignore;
        if ((p[1] & 0x1F) == 0x0F && p[2] == 6 && p[3] == 1) return Action::Complete;
        DecodedPacket button;
        return decodePacket(p, length, &button) == DecodeResult::Buttons ? Action::Button : Action::Ignore;
    }
    if (p[1] != 0x5F) return Action::Ignore;

    auto &b = reply.bytes;
    if (pipe == 0 && p[2] == 1 && phase_ <= 1 && isHarmonyRemote(p)) {
        if (phase_ == 1 && tag_ != p[0]) return Action::Ignore;
        tag_ = p[0];
        b[0] = tag_;
        b[1] = 0x1F;
        b[2] = 1;
        for (int i = 0; i < 5; ++i) b[3 + i] = static_cast<uint8_t>(address_ >> (8 * (4 - i)));
        b[8] = p[8];
        b[9] = 0x88;  // Harmony receiver product ID 880B
        b[10] = 0x0B;
        b[11] = 4;
        b[12] = 1;
        b[13] = p[13];
        b[14] = p[14] & 0x2F;
        reply.length = 22;
    } else if (pipe == 1 && p[2] == 2 && (phase_ == 1 || phase_ == 2)) {
        b[0] = p[0];
        b[1] = 0x1F;
        b[2] = 2;
        for (int i = 0; i < 4; ++i) b[3 + i] = static_cast<uint8_t>(nonce_ >> (8 * (3 - i)));
        std::copy_n(p + 7, 9, b + 7);
        serialPrefix_[0] = p[7];
        serialPrefix_[1] = p[8];
        reply.length = 22;
    } else if (pipe == 1 && p[2] == 3 && phase_ >= 2) {
        b[0] = p[0];
        b[1] = 0x0F;
        b[2] = 6;
        b[3] = 2;
        b[4] = 3;
        b[5] = static_cast<uint8_t>(nonce_ >> 8);
        b[6] = static_cast<uint8_t>(nonce_);
        std::copy_n(serialPrefix_, 2, b + 7);
        reply.length = 10;
    } else {
        return Action::Ignore;
    }
    phase_ = p[2];
    b[reply.length - 1] = checksum(b, reply.length - 1);
    return Action::Reply;
}

}  // namespace hubbo::remote
