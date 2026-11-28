#include "WitMotion.hpp"

#include "MayaFlux/Core/Input/InputBinding.hpp"

namespace mf_blelink::witmotion {

BleChannels channels()
{
    return {
        .notify_uuid = "0000ffe4-0000-1000-8000-00805f9a34fb",
        .write_uuid = "0000ffe9-0000-1000-8000-00805f9a34fb",
        .write_type = "command",
    };
}

std::optional<std::array<double, READING_SIZE>> decode(std::span<const uint8_t> packet)
{
    if (packet.size() < 20 || packet[0] != 0x55 || packet[1] != 0x61) {
        return std::nullopt;
    }
    constexpr std::array<double, 3> scale { 16.0, 2000.0, 180.0 };
    std::array<double, READING_SIZE> reading {};
    for (size_t i = 0; i < READING_SIZE; ++i) {
        const auto raw = static_cast<int16_t>(packet[2 + 2 * i] | (packet[3 + 2 * i] << 8));
        reading[i] = static_cast<double>(raw) / 32768.0 * scale[i / 3];
    }
    return reading;
}

MayaFlux::Core::SerialSpec spec()
{
    return MayaFlux::Core::SerialSpec::raw().max_message(64).parse_with(
        [](MayaFlux::Transitive::Protocol::Message message) -> std::optional<MayaFlux::Core::InputValue> {
            const auto reading = decode(message);
            if (!reading) {
                return std::nullopt;
            }
            return MayaFlux::Core::InputValue::make_vector(
                std::vector<double>(reading->begin(), reading->end()), 0, MayaFlux::Core::InputType::SERIAL);
        });
}

std::vector<std::vector<uint8_t>> rate_commands(int hz)
{
    uint8_t code {};
    switch (hz) {
    case 10:
        code = 0x06;
        break;
    case 20:
        code = 0x07;
        break;
    case 50:
        code = 0x08;
        break;
    case 100:
        code = 0x09;
        break;
    case 200:
        code = 0x0B;
        break;
    default:
        return {};
    }
    return {
        { 0xFF, 0xAA, 0x69, 0x88, 0xB5 },
        { 0xFF, 0xAA, 0x03, code, 0x00 },
    };
}

} // namespace mf_blelink::witmotion
