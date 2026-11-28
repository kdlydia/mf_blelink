#include "BleLink.hpp"
#include "BluezLink.hpp"
#include "WitMotion.hpp"

#include "MayaFlux/Core/Input/SerialReader.hpp"

#include <gtest/gtest.h>

#include <condition_variable>
#include <mutex>
#include <thread>

using namespace mf_blelink;
using MayaFlux::Core::EndpointState;
using MayaFlux::Core::InputType;
using MayaFlux::Core::InputValue;

namespace {

/// A WitMotion packet carrying nine raw 16-bit values.
std::vector<uint8_t> packet(const std::array<int16_t, 9>& raw)
{
    std::vector<uint8_t> bytes { 0x55, 0x61 };
    for (const int16_t value : raw) {
        const auto word = static_cast<uint16_t>(value);
        bytes.push_back(static_cast<uint8_t>(word & 0xFF));
        bytes.push_back(static_cast<uint8_t>(word >> 8));
    }
    return bytes;
}

} // namespace

TEST(WitMotion, DecodesAReading)
{
    // 1 g down z, -250 deg/s about x, roll 90, pitch -45, yaw 180 (the raw limit wraps to -180).
    const auto reading = witmotion::decode(packet({ 0, 0, 2048, -4096, 0, 0, 16384, -8192, -32768 }));
    ASSERT_TRUE(reading.has_value());
    EXPECT_DOUBLE_EQ((*reading)[witmotion::ACC_Z], 1.0);
    EXPECT_DOUBLE_EQ((*reading)[witmotion::GYRO_X], -250.0);
    EXPECT_DOUBLE_EQ((*reading)[witmotion::ROLL], 90.0);
    EXPECT_DOUBLE_EQ((*reading)[witmotion::PITCH], -45.0);
    EXPECT_DOUBLE_EQ((*reading)[witmotion::YAW], -180.0);
}

TEST(WitMotion, IgnoresOtherPackets)
{
    auto other = packet({});
    other[1] = 0x71;
    EXPECT_FALSE(witmotion::decode(other).has_value());
    const auto whole = packet({});
    EXPECT_FALSE(witmotion::decode(std::span<const uint8_t>(whole.data(), 12)).has_value());
}

TEST(WitMotion, SpecTurnsEachNotificationIntoAVector)
{
    BluezLink link(witmotion::channels());
    MayaFlux::Core::SerialReader reader(1000, witmotion::spec(), link);
    std::vector<InputValue> values;
    reader.set_value_callback([&values](const InputValue& value) { values.push_back(value); });

    reader.push(packet({ 0, 0, 2048, 0, 0, 0, 0, 0, 0 }));
    reader.push(packet({ 0, 0, 0, 0, 0, 0, 16384, 0, 0 }));
    auto other = packet({});
    other[1] = 0x53;
    reader.push(other);

    ASSERT_EQ(values.size(), 2U);
    EXPECT_EQ(values[0].device_id, 1000U);
    EXPECT_EQ(values[0].source_type, InputType::SERIAL);
    ASSERT_EQ(values[0].as_vector().size(), 9U);
    EXPECT_DOUBLE_EQ(values[0].as_vector()[witmotion::ACC_Z], 1.0);
    EXPECT_DOUBLE_EQ(values[1].as_vector()[witmotion::ROLL], 90.0);
    EXPECT_EQ(reader.stats().unparsed, 1U);
}

TEST(WitMotion, RateCommands)
{
    const auto fifty = witmotion::rate_commands(50);
    ASSERT_EQ(fifty.size(), 2U);
    EXPECT_EQ(fifty[0], (std::vector<uint8_t> { 0xFF, 0xAA, 0x69, 0x88, 0xB5 }));
    EXPECT_EQ(fifty[1], (std::vector<uint8_t> { 0xFF, 0xAA, 0x03, 0x08, 0x00 }));
    EXPECT_EQ(witmotion::rate_commands(200)[1][3], 0x0B);
    EXPECT_TRUE(witmotion::rate_commands(33).empty());
}

TEST(BleLink, MakeLinkGivesTheHostBackend)
{
    EXPECT_NE(make_link(witmotion::channels()), nullptr);
}

// The link looks for a device that does not exist, so it never opens. Its thread still
// runs timers, in time order, and honours cancels. With no system bus it behaves the same.
TEST(BleLink, TimersRunOnTheLinkThreadWhileItLooks)
{
    BluezLink link(witmotion::channels(), std::chrono::milliseconds(100));
    std::vector<EndpointState> states;
    std::mutex lock;
    std::condition_variable done;
    std::vector<char> order;
    std::thread::id timer_thread;

    link.set_state_callback([&](EndpointState, EndpointState now) {
        std::scoped_lock guard(lock);
        states.push_back(now);
    });
    link.set_chunk_callback([](std::span<const uint8_t>) { });
    ASSERT_TRUE(link.open("00:00:00:00:00:00", {}));
    EXPECT_FALSE(link.open("00:00:00:00:00:00", {}));
    EXPECT_FALSE(link.write(std::vector<uint8_t> { 1, 2, 3 }));

    const auto record = [&](char name) {
        return [&, name] {
            std::scoped_lock guard(lock);
            order.push_back(name);
            timer_thread = std::this_thread::get_id();
            done.notify_all();
        };
    };
    (void)link.post_after(std::chrono::milliseconds(60), record('c'));
    const auto cancelled = link.post_after(std::chrono::milliseconds(30), record('b'));
    (void)link.post_after(std::chrono::milliseconds(10), record('a'));
    link.cancel_post(cancelled);

    {
        std::unique_lock guard(lock);
        ASSERT_TRUE(done.wait_for(guard, std::chrono::seconds(3), [&] { return order.size() == 2; }));
    }
    link.close();

    EXPECT_EQ(order, (std::vector<char> { 'a', 'c' }));
    EXPECT_NE(timer_thread, std::this_thread::get_id());
    EXPECT_EQ(link.state(), EndpointState::CLOSED);
    ASSERT_FALSE(states.empty());
    EXPECT_EQ(states.front(), EndpointState::OPENING);
    EXPECT_EQ(states.back(), EndpointState::CLOSED);
}

int main(int argc, char** argv)
{
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
