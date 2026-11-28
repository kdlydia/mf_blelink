#pragma once

#include "BleLink.hpp"

#include "MayaFlux/Core/Input/SerialSpec.hpp"

#include <array>
#include <optional>
#include <span>
#include <vector>

/**
 * WitMotion's Bluetooth LE IMUs (WT901BLE and the BWT901BLE family).
 *
 * The IMU sends a 20-byte packet per reading: 0x55 0x61, then nine little-endian 16-bit
 * values for acceleration, rotation speed and angle. Each packet is one notification.
 */
namespace mf_blelink::witmotion {

/** @brief The IMU's notify and write characteristics, on WitMotion's own UUID base. */
[[nodiscard]] BleChannels channels();

/** @brief Where each number sits in a reading. */
enum Reading : size_t {
    ACC_X, ///< g
    ACC_Y,
    ACC_Z,
    GYRO_X, ///< degrees per second
    GYRO_Y,
    GYRO_Z,
    ROLL, ///< degrees
    PITCH,
    YAW,
    READING_SIZE
};

/** @brief One packet as nine numbers, or nothing for any other packet. */
[[nodiscard]] std::optional<std::array<double, READING_SIZE>> decode(std::span<const uint8_t> packet);

/** @brief Each notification parsed into a vector of the nine numbers, in Reading order. */
[[nodiscard]] MayaFlux::Core::SerialSpec spec();

/**
 * @brief The commands that set the output rate until the IMU is switched off.
 * @param hz 10, 20, 50, 100 or 200 readings a second. The IMU starts at 10.
 * @return An unlock command, then the rate, to send one after the other once the link is
 *         open. Empty for a rate the IMU does not offer.
 *
 * Bluetooth LE delivers about 25 readings a second at most, whatever is asked for.
 */
[[nodiscard]] std::vector<std::vector<uint8_t>> rate_commands(int hz);

} // namespace mf_blelink::witmotion
