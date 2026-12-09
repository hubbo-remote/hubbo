#include "hubbo/remote/pairing.h"

#include <algorithm>
#include <array>
#include <numeric>

#include <gtest/gtest.h>

namespace hubbo::remote {
namespace {

template <size_t N>
std::array<uint8_t, N> seal(std::array<uint8_t, N> frame) {
    frame.back() = static_cast<uint8_t>(-std::accumulate(frame.begin(), frame.end() - 1, 0));
    return frame;
}

using Action = Pairing::Action;
using Long = std::array<uint8_t, 22>;
using Short = std::array<uint8_t, 10>;

const auto first = seal(Long{0xF7, 0x5F, 1, 1, 2, 3, 4, 5, 0x28, 0x40, 0x1E, 4, 2, 7, 12});
const auto second = seal(Long{0, 0x5F, 2, 0x21, 0x22, 0x23, 0x24, 7, 8, 9, 10, 11, 12, 13, 14, 15});
const auto third = seal(Long{0, 0x5F, 3});
const auto finish = seal(Short{0, 0x4F, 6, 1});

class PairingTest : public ::testing::Test {
protected:
    Pairing session{0xD3C46A9B31ULL, 0x11223344};
    PairReply reply;

    template <size_t N>
    Action receive(uint8_t pipe, const std::array<uint8_t, N> &frame) {
        return session.receive(pipe, frame.data(), N, reply);
    }

    template <size_t N>
    void expectReply(const std::array<uint8_t, N> &expected) {
        ASSERT_EQ(reply.length, N);
        EXPECT_TRUE(std::equal(expected.begin(), expected.end(), reply.bytes));
    }
};

TEST_F(PairingTest, SmartControlExchangeAndRetries) {
    for (int i = 0; i < 2; ++i) {
        ASSERT_EQ(receive(0, first), Action::Reply);
        expectReply(seal(Long{0xF7, 0x1F, 1, 0xD3, 0xC4, 0x6A, 0x9B, 0x31, 0x28, 0x88, 0x0B, 4, 1, 7, 12}));
    }
    ASSERT_EQ(receive(1, second), Action::Reply);
    expectReply(seal(Long{0, 0x1F, 2, 0x11, 0x22, 0x33, 0x44, 7, 8, 9, 10, 11, 12, 13, 14, 15}));
    EXPECT_EQ(receive(0, first), Action::Ignore);
    ASSERT_EQ(receive(1, third), Action::Reply);
    expectReply(seal(Short{0, 0x0F, 6, 2, 3, 0x33, 0x44, 7, 8}));
    EXPECT_EQ(receive(1, second), Action::Ignore);
    EXPECT_EQ(receive(1, third), Action::Reply);
    EXPECT_EQ(receive(0, finish), Action::Ignore);
    EXPECT_EQ(receive(1, finish), Action::Complete);
}

TEST_F(PairingTest, RejectsUnrelatedTrafficAndIncompleteExchanges) {
    auto other = first;
    other[10] = 0;
    EXPECT_EQ(receive(0, seal(other)), Action::Ignore);
    other = first;
    other[13] = 1;
    EXPECT_EQ(receive(0, seal(other)), Action::Ignore);
    EXPECT_EQ(receive(1, first), Action::Ignore);
    EXPECT_EQ(receive(1, second), Action::Ignore);
    EXPECT_EQ(receive(1, finish), Action::Ignore);
    EXPECT_FALSE(session.active());
    ASSERT_EQ(receive(0, first), Action::Reply);
    other = first;
    other[0]++;
    EXPECT_EQ(receive(0, seal(other)), Action::Ignore);
    EXPECT_EQ(receive(1, third), Action::Ignore);
    EXPECT_EQ(receive(0, second), Action::Ignore);
    ASSERT_EQ(receive(1, second), Action::Reply);
    EXPECT_EQ(receive(1, finish), Action::Ignore);
    auto corrupt = third;
    corrupt.back()++;
    EXPECT_EQ(receive(1, corrupt), Action::Ignore);
    EXPECT_EQ(session.receive(1, third.data(), 5, reply), Action::Ignore);
    ASSERT_EQ(receive(1, third), Action::Reply);
    EXPECT_EQ(receive(1, seal(Short{0, 0x4F, 6, 2})), Action::Ignore);
    auto button = seal(Short{0x31, 0xC1, 0, 1});
    EXPECT_EQ(receive(2, button), Action::Ignore);
    EXPECT_EQ(receive(1, button), Action::Button);
    button.back()++;
    EXPECT_EQ(receive(1, button), Action::Ignore);
}

}  // namespace
}  // namespace hubbo::remote
