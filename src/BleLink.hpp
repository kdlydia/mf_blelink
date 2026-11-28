#pragma once

#include "MayaFlux/Core/Input/SerialLink.hpp"

#include <memory>
#include <string>

namespace mf_blelink {

/**
 * @struct BleChannels
 * @brief The two GATT characteristics a Bluetooth LE device streams and takes commands on.
 *
 * UUIDs are the full 128-bit form, compared without regard to case. A device that takes no
 * commands leaves write_uuid empty, and write() then refuses everything.
 */
struct BleChannels {
    std::string notify_uuid;
    std::string write_uuid;
    /// GATT write type: "command" (no response) or "request" (acknowledged).
    std::string write_type { "command" };
};

/**
 * @brief A link to a Bluetooth LE device through the host's Bluetooth stack.
 *
 * BluezLink on Linux. Null on systems without a backend yet (Windows and macOS).
 * Give it to a SerialDevice with a spec for the device's messages.
 */
[[nodiscard]] std::unique_ptr<MayaFlux::Core::ISerialLink> make_link(BleChannels channels);

} // namespace mf_blelink
