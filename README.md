# mf_blelink

Bluetooth LE devices as MayaFlux serial links. A `SerialDevice` reads a device's notifications and sends it commands through the host's Bluetooth stack, so a BLE sensor reads like a serial port. Includes WitMotion's BLE IMUs.

Linux only for now (BlueZ, over D-Bus). Needs a MayaFlux nightly from 28 Nov 2026 or later, whose input queue takes values from any thread.

## Use

```cpp
#include "WitMotion.hpp"

using namespace MayaFlux;
using namespace mf_blelink;

auto imu = std::make_shared<Core::SerialDevice>(1000, witmotion::spec(), make_link(witmotion::channels()));
imu->set_value_callback([](const Core::InputValue& v) { get_input_manager().enqueue(v); });
imu->open("WT901"); // the start of the advertised name, or the address

auto roll = vega.read_serial(Nodes::Input::SerialConfig::at(witmotion::ROLL), bind_serial(1000));
```

- `open()` returns straight away. The link scans for the device, connects and subscribes on its own thread. The state is `OPENING` until readings can arrive, then `OPEN`.
- A device that isn't there or drops out is tried again every 2 s, as `RECONNECTING`.
- `close()` disconnects the device if the link connected it, so it advertises again.
- Each reading is a vector of nine numbers in `witmotion::Reading` order: acceleration in g, rotation speed in degrees per second, then roll, pitch and yaw in degrees.
- The IMU starts at 10 readings a second. Once the state is `OPEN`, send each of `witmotion::rate_commands(50)` with `imu->send()`. BLE delivers about 25 a second at most.
- `make_link()` returns null on Windows and macOS.

## Other devices

Any device that sends one message per notification works the same way. Give it the two characteristics' full UUIDs and a spec that parses one notification:

```cpp
BleChannels channels { .notify_uuid = "...", .write_uuid = "...", .write_type = "request" };
auto device = std::make_shared<Core::SerialDevice>(1001, Core::SerialSpec::raw().parse_with(parse), make_link(channels));
```

Leave `write_uuid` empty for a device that takes no commands. `write_type` is `"command"` (no response, the default) or `"request"`.

## Not covered

- Windows and macOS.
- Pairing. The link connects to devices that don't need it.
- Devices that split one message across several notifications. Use a spec that frames the bytes, not `raw()`.
- More than one notify characteristic per link.

## Tests

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
```

The tests use GoogleTest and need no device. They decode WitMotion packets, run them through a `SerialReader`, and check the link's timers and states while it looks for a device that isn't there.

To read a real IMU for 20 s at 50 readings a second:

```sh
test/build/test/witmotion_live WT901 20 50
```

Not yet run with a real IMU. Scanning has been checked; connecting and reading have not.

## Licence

GPLv3.
