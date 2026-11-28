#pragma once

#ifdef MAYAFLUX_PLATFORM_LINUX

#include "BleLink.hpp"

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mf_blelink {

/**
 * @class BluezLink
 * @brief An ISerialLink over a Bluetooth LE device, through BlueZ (Linux) over D-Bus.
 *
 * It lets a SerialDevice read a Bluetooth LE device as if it were a serial port: each
 * notification on the notify characteristic arrives as one chunk, and write() sends to the
 * write characteristic. Each chunk is one notification, so SerialSpec::raw() frames a
 * device that sends one message per notification.
 *
 * The path given to open() names the device: its address ("D5:D8:6C:F8:18:42") or the
 * start of its advertised name ("WT901"). open() returns true straight away and the link
 * looks for the device, connects and subscribes on its own thread, reporting OPENING until
 * the first notification can arrive and OPEN from then on. A device that is not there,
 * drops out or refuses is retried every retry interval, reported as RECONNECTING. close()
 * disconnects a device the link connected itself, so it advertises again.
 *
 * Callbacks and timers run on the link's own thread, one at a time, as ISerialLink asks.
 * Finding and connecting a device can take seconds, and timers that fall due meanwhile run
 * once it is done. The SerialLineSettings are not used, and there are no control lines or
 * break.
 *
 * D-Bus is reached through libdbus-1, which MayaFlux itself uses on Linux.
 */
class BluezLink final : public MayaFlux::Core::ISerialLink {
public:
    explicit BluezLink(BleChannels channels, std::chrono::milliseconds retry = std::chrono::milliseconds(2000));
    ~BluezLink() override;

    BluezLink(const BluezLink&) = delete;
    BluezLink& operator=(const BluezLink&) = delete;
    BluezLink(BluezLink&&) = delete;
    BluezLink& operator=(BluezLink&&) = delete;

    bool open(const std::string& path, const MayaFlux::Core::SerialLineSettings& line) override;
    void close() override;
    [[nodiscard]] MayaFlux::Core::EndpointState state() const override;
    bool write(std::span<const uint8_t> bytes) override;
    [[nodiscard]] size_t backlog() const override;
    bool set_control_lines(std::optional<bool> dtr, std::optional<bool> rts) override;
    bool send_break() override;
    TimerToken post_after(std::chrono::milliseconds delay, std::function<void()> callback) override;
    void cancel_post(TimerToken token) override;
    void set_chunk_callback(ChunkCallback callback) override;
    void set_state_callback(StateCallback callback) override;

    /** @brief The device's object path in the host stack once found, for logging. */
    [[nodiscard]] std::string device_path() const;

private:
    struct Bus;
    using Clock = std::chrono::steady_clock;

    struct Timer {
        TimerToken token;
        std::function<void()> callback;
    };

    void run();
    bool connect(Bus& bus);
    void stream(Bus& bus);
    void release(Bus& bus);
    void set_state(MayaFlux::Core::EndpointState next);
    void wait_until(Clock::time_point when);
    void run_due_timers();
    void send_pending(Bus& bus);
    void wake() const;
    [[nodiscard]] Clock::time_point next_timer() const;

    BleChannels m_channels;
    std::chrono::milliseconds m_retry;
    std::string m_target;

    ChunkCallback m_on_chunk;
    StateCallback m_on_state;

    std::atomic<MayaFlux::Core::EndpointState> m_state { MayaFlux::Core::EndpointState::CLOSED };
    std::atomic<bool> m_stop { false };
    std::thread m_thread;
    int m_wake_fd { -1 };

    mutable std::mutex m_timers_lock;
    std::multimap<Clock::time_point, Timer> m_timers;
    TimerToken m_next_token { 1 };

    mutable std::mutex m_out_lock;
    std::deque<std::vector<uint8_t>> m_out;
    std::atomic<size_t> m_backlog { 0 };

    mutable std::mutex m_path_lock;
    std::string m_device_path;
    std::string m_notify_path;
    std::string m_write_path;
    int m_notify_fd { -1 };
    bool m_connected_by_us { false };
};

} // namespace mf_blelink

#endif // MAYAFLUX_PLATFORM_LINUX
