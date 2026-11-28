// Reads a real WitMotion IMU through the BLE link for a while and prints what arrives.
//
//   ./witmotion_live [device] [seconds] [rate]
//
// device is the advertised name's start or the address (default WT901), seconds how long
// to read (default 20), rate the readings a second to ask for (default 50).

#include "BleLink.hpp"
#include "WitMotion.hpp"

#include "MayaFlux/Core/Input/SerialDevice.hpp"
#include "MayaFlux/Journal/Archivist.hpp"

#include <array>
#include <atomic>
#include <string>
#include <thread>

using namespace mf_blelink;
using MayaFlux::Core::EndpointState;

int main(int argc, char** argv)
{
    const std::string device_name = argc > 1 ? argv[1] : "WT901";
    const int seconds = argc > 2 ? std::stoi(argv[2]) : 20;
    const int rate = argc > 3 ? std::stoi(argv[3]) : 50;

    auto link = make_link(witmotion::channels());
    if (!link) {
        MF_PRINT("No Bluetooth LE backend on this system.");
        return 1;
    }

    MayaFlux::Core::SerialDevice imu(1000, witmotion::spec(), std::move(link));
    std::atomic<uint64_t> readings { 0 };
    bool rate_sent = false;

    imu.set_value_callback([&readings](const MayaFlux::Core::InputValue& value) {
        const auto& r = value.as_vector();
        if (readings.fetch_add(1) % 10 == 0) {
            MF_PRINT("acc {:+.3f} {:+.3f} {:+.3f} g | gyro {:+7.1f} {:+7.1f} {:+7.1f} deg/s | roll {:+6.1f} pitch {:+6.1f} yaw {:+6.1f}",
                r[witmotion::ACC_X], r[witmotion::ACC_Y], r[witmotion::ACC_Z],
                r[witmotion::GYRO_X], r[witmotion::GYRO_Y], r[witmotion::GYRO_Z],
                r[witmotion::ROLL], r[witmotion::PITCH], r[witmotion::YAW]);
        }
    });
    imu.set_state_callback([](EndpointState, EndpointState now) {
        constexpr std::array<const char*, 5> names { "closed", "opening", "open", "error", "reconnecting" };
        MF_PRINT("link: {}", names.at(static_cast<size_t>(now)));
    });

    if (!imu.open(device_name)) {
        MF_PRINT("Could not start the link.");
        return 1;
    }
    MF_PRINT("Looking for {} for {} s...", device_name, seconds);

    const auto start = std::chrono::steady_clock::now();
    uint64_t last = 0;
    for (int s = 1; s <= seconds; ++s) {
        std::this_thread::sleep_until(start + std::chrono::seconds(s));
        if (!rate_sent && imu.state() == EndpointState::OPEN) {
            for (const auto& command : witmotion::rate_commands(rate)) {
                imu.send(command);
            }
            rate_sent = true;
        }
        const uint64_t now = readings.load();
        MF_PRINT("{} s: {} readings a second", s, now - last);
        last = now;
    }

    const auto stats = imu.stats();
    imu.close();
    MF_PRINT("{} readings, {} frames, {} dropped, {} not parsed", readings.load(), stats.frames, stats.dropped, stats.unparsed);
    return 0;
}
