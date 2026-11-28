#include "BluezLink.hpp"

#ifdef MAYAFLUX_PLATFORM_LINUX

#include "MayaFlux/Journal/Archivist.hpp"

#include <dbus/dbus.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <optional>

namespace mf_blelink {

using MayaFlux::Core::EndpointState;
namespace Journal = MayaFlux::Journal;

namespace {

    constexpr const char* BLUEZ = "org.bluez";
    constexpr const char* ADAPTER_IFACE = "org.bluez.Adapter1";
    constexpr const char* DEVICE_IFACE = "org.bluez.Device1";
    constexpr const char* CHARACTERISTIC_IFACE = "org.bluez.GattCharacteristic1";
    constexpr int CALL_MS = 5000;
    constexpr int CONNECT_MS = 15000;
    constexpr auto RESOLVE_WAIT = std::chrono::seconds(10);
    constexpr auto POLL_STEP = std::chrono::milliseconds(250);

    std::string lower(std::string text)
    {
        std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    }

    bool is_address(const std::string& text)
    {
        if (text.size() != 17) {
            return false;
        }
        for (size_t i = 0; i < text.size(); ++i) {
            const bool colon = i % 3 == 2;
            if (colon ? text[i] != ':' : !std::isxdigit(static_cast<unsigned char>(text[i]))) {
                return false;
            }
        }
        return true;
    }

    using Reply = std::unique_ptr<DBusMessage, void (*)(DBusMessage*)>;

    Reply no_reply() { return { nullptr, dbus_message_unref }; }

    /// What the link needs of everything BlueZ exports.
    struct Objects {
        struct Device {
            std::string path;
            std::string name;
            std::string address;
            bool connected {};
            bool resolved {};
        };
        struct Characteristic {
            std::string path;
            std::string uuid;
        };
        std::vector<std::string> adapters;
        std::vector<Device> devices;
        std::vector<Characteristic> characteristics;
    };

    std::string text_of(DBusMessageIter* value)
    {
        const int type = dbus_message_iter_get_arg_type(value);
        if (type != DBUS_TYPE_STRING && type != DBUS_TYPE_OBJECT_PATH) {
            return {};
        }
        const char* text = nullptr;
        dbus_message_iter_get_basic(value, &text);
        return text ? text : "";
    }

    bool flag_of(DBusMessageIter* value)
    {
        if (dbus_message_iter_get_arg_type(value) != DBUS_TYPE_BOOLEAN) {
            return false;
        }
        dbus_bool_t flag = FALSE;
        dbus_message_iter_get_basic(value, &flag);
        return flag != FALSE;
    }

    /// Walk an a{sv} of properties.
    template <typename Visit>
    void each_property(DBusMessageIter* properties, Visit&& visit)
    {
        while (dbus_message_iter_get_arg_type(properties) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter entry;
            DBusMessageIter value;
            dbus_message_iter_recurse(properties, &entry);
            const char* key = nullptr;
            dbus_message_iter_get_basic(&entry, &key);
            dbus_message_iter_next(&entry);
            dbus_message_iter_recurse(&entry, &value);
            visit(std::string_view(key ? key : ""), &value);
            dbus_message_iter_next(properties);
        }
    }

    /// Read a GetManagedObjects reply, a{oa{sa{sv}}}.
    Objects read_objects(DBusMessage* reply)
    {
        Objects found;
        DBusMessageIter root;
        DBusMessageIter objects;
        if (!dbus_message_iter_init(reply, &root) || dbus_message_iter_get_arg_type(&root) != DBUS_TYPE_ARRAY) {
            return found;
        }
        dbus_message_iter_recurse(&root, &objects);
        while (dbus_message_iter_get_arg_type(&objects) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter object;
            DBusMessageIter interfaces;
            dbus_message_iter_recurse(&objects, &object);
            const std::string path = text_of(&object);
            dbus_message_iter_next(&object);
            dbus_message_iter_recurse(&object, &interfaces);

            while (dbus_message_iter_get_arg_type(&interfaces) == DBUS_TYPE_DICT_ENTRY) {
                DBusMessageIter interface;
                DBusMessageIter properties;
                dbus_message_iter_recurse(&interfaces, &interface);
                const std::string name = text_of(&interface);
                dbus_message_iter_next(&interface);
                dbus_message_iter_recurse(&interface, &properties);

                if (name == ADAPTER_IFACE) {
                    found.adapters.push_back(path);
                } else if (name == DEVICE_IFACE) {
                    Objects::Device device { .path = path };
                    each_property(&properties, [&device](std::string_view key, DBusMessageIter* value) {
                        if (key == "Name") {
                            device.name = text_of(value);
                        } else if (key == "Address") {
                            device.address = text_of(value);
                        } else if (key == "Connected") {
                            device.connected = flag_of(value);
                        } else if (key == "ServicesResolved") {
                            device.resolved = flag_of(value);
                        }
                    });
                    found.devices.push_back(std::move(device));
                } else if (name == CHARACTERISTIC_IFACE) {
                    Objects::Characteristic characteristic { .path = path };
                    each_property(&properties, [&characteristic](std::string_view key, DBusMessageIter* value) {
                        if (key == "UUID") {
                            characteristic.uuid = lower(text_of(value));
                        }
                    });
                    found.characteristics.push_back(std::move(characteristic));
                }
                dbus_message_iter_next(&interfaces);
            }
            dbus_message_iter_next(&objects);
        }
        return found;
    }

    void append_empty_options(DBusMessage* message)
    {
        DBusMessageIter args;
        DBusMessageIter options;
        dbus_message_iter_init_append(message, &args);
        dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &options);
        dbus_message_iter_close_container(&args, &options);
    }

} // namespace

/// The link's private connection to the system bus, used only on the link's thread.
struct BluezLink::Bus {
    DBusConnection* connection { nullptr };
    std::string problem;

    Bus()
    {
        DBusError error;
        dbus_error_init(&error);
        connection = dbus_bus_get_private(DBUS_BUS_SYSTEM, &error);
        if (connection) {
            dbus_connection_set_exit_on_disconnect(connection, FALSE);
        } else {
            problem = error.message ? error.message : "cannot reach the system bus";
        }
        dbus_error_free(&error);
    }

    ~Bus()
    {
        if (connection) {
            dbus_connection_close(connection);
            dbus_connection_unref(connection);
        }
    }

    Bus(const Bus&) = delete;
    Bus& operator=(const Bus&) = delete;
    Bus(Bus&&) = delete;
    Bus& operator=(Bus&&) = delete;
};

BluezLink::BluezLink(BleChannels channels, std::chrono::milliseconds retry)
    : m_channels(std::move(channels))
    , m_retry(retry)
{
    m_channels.notify_uuid = lower(m_channels.notify_uuid);
    m_channels.write_uuid = lower(m_channels.write_uuid);
    dbus_threads_init_default();
}

BluezLink::~BluezLink()
{
    close();
}

bool BluezLink::open(const std::string& path, const MayaFlux::Core::SerialLineSettings& /*line*/)
{
    if (m_thread.joinable() || path.empty()) {
        return false;
    }
    m_wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (m_wake_fd < 0) {
        return false;
    }
    m_target = path;
    m_stop = false;
    m_thread = std::thread([this] { run(); });
    return true;
}

void BluezLink::close()
{
    if (!m_thread.joinable()) {
        return;
    }
    m_stop = true;
    wake();
    m_thread.join();
    ::close(m_wake_fd);
    m_wake_fd = -1;
    {
        std::scoped_lock lock(m_timers_lock);
        m_timers.clear();
    }
    {
        std::scoped_lock lock(m_out_lock);
        m_out.clear();
    }
    m_backlog = 0;
}

EndpointState BluezLink::state() const
{
    return m_state.load();
}

bool BluezLink::write(std::span<const uint8_t> bytes)
{
    if (bytes.empty() || m_channels.write_uuid.empty() || m_state.load() != EndpointState::OPEN) {
        return false;
    }
    {
        std::scoped_lock lock(m_out_lock);
        m_out.emplace_back(bytes.begin(), bytes.end());
    }
    m_backlog += bytes.size();
    wake();
    return true;
}

size_t BluezLink::backlog() const
{
    return m_backlog.load();
}

bool BluezLink::set_control_lines(std::optional<bool> /*dtr*/, std::optional<bool> /*rts*/)
{
    return false;
}

bool BluezLink::send_break()
{
    return false;
}

BluezLink::TimerToken BluezLink::post_after(std::chrono::milliseconds delay, std::function<void()> callback)
{
    TimerToken token {};
    {
        std::scoped_lock lock(m_timers_lock);
        token = m_next_token++;
        m_timers.emplace(Clock::now() + delay, Timer { .token = token, .callback = std::move(callback) });
    }
    wake();
    return token;
}

void BluezLink::cancel_post(TimerToken token)
{
    std::scoped_lock lock(m_timers_lock);
    const auto found = std::ranges::find_if(m_timers, [token](const auto& entry) { return entry.second.token == token; });
    if (found != m_timers.end()) {
        m_timers.erase(found);
    }
}

void BluezLink::set_chunk_callback(ChunkCallback callback)
{
    m_on_chunk = std::move(callback);
}

void BluezLink::set_state_callback(StateCallback callback)
{
    m_on_state = std::move(callback);
}

std::string BluezLink::device_path() const
{
    std::scoped_lock lock(m_path_lock);
    return m_device_path;
}

void BluezLink::wake() const
{
    if (m_wake_fd >= 0) {
        const uint64_t one = 1;
        (void)::write(m_wake_fd, &one, sizeof(one));
    }
}

BluezLink::Clock::time_point BluezLink::next_timer() const
{
    std::scoped_lock lock(m_timers_lock);
    return m_timers.empty() ? Clock::time_point::max() : m_timers.begin()->first;
}

void BluezLink::run_due_timers()
{
    while (true) {
        std::function<void()> due;
        {
            std::scoped_lock lock(m_timers_lock);
            if (m_timers.empty() || m_timers.begin()->first > Clock::now()) {
                return;
            }
            due = std::move(m_timers.begin()->second.callback);
            m_timers.erase(m_timers.begin());
        }
        if (due) {
            due();
        }
    }
}

void BluezLink::wait_until(Clock::time_point when)
{
    while (!m_stop && Clock::now() < when) {
        const auto until = std::min(when, next_timer());
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count();
        pollfd wake_poll { .fd = m_wake_fd, .events = POLLIN, .revents = 0 };
        (void)poll(&wake_poll, 1, static_cast<int>(std::clamp<long long>(left, 0, 250)));
        uint64_t count {};
        (void)::read(m_wake_fd, &count, sizeof(count));
        run_due_timers();
    }
}

void BluezLink::set_state(EndpointState next)
{
    const EndpointState previous = m_state.exchange(next);
    if (previous != next && m_on_state) {
        m_on_state(previous, next);
    }
}

namespace {

    /// A method call that gives up after timeout_ms, or when the link stops unless told to
    /// finish regardless. Timers keep running while it waits. libdbus only enforces a
    /// pending call's own timeout from a main loop, so the deadline is kept here.
    template <typename Idle>
    Reply call(DBusConnection* connection, DBusMessage* message, int timeout_ms, std::string& problem,
        const std::atomic<bool>* stop, Idle&& idle)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        DBusPendingCall* pending = nullptr;
        const bool sent = message && dbus_connection_send_with_reply(connection, message, &pending, timeout_ms) && pending;
        if (message) {
            dbus_message_unref(message);
        }
        if (!sent) {
            problem = "cannot send to BlueZ";
            return no_reply();
        }
        while (!dbus_pending_call_get_completed(pending)) {
            const bool stopped = stop && stop->load();
            if (stopped || std::chrono::steady_clock::now() > deadline) {
                dbus_pending_call_cancel(pending);
                dbus_pending_call_unref(pending);
                problem = stopped ? "stopped" : "BlueZ did not answer in time";
                return no_reply();
            }
            if (!dbus_connection_read_write_dispatch(connection, 50)) {
                dbus_pending_call_unref(pending);
                problem = "lost the system bus";
                return no_reply();
            }
            idle();
        }
        Reply reply { dbus_pending_call_steal_reply(pending), dbus_message_unref };
        dbus_pending_call_unref(pending);
        if (!reply) {
            problem = "no reply from BlueZ";
            return no_reply();
        }
        if (dbus_message_get_type(reply.get()) == DBUS_MESSAGE_TYPE_ERROR) {
            DBusError error;
            dbus_error_init(&error);
            dbus_set_error_from_message(&error, reply.get());
            problem = error.message ? error.message : (error.name ? error.name : "BlueZ refused");
            dbus_error_free(&error);
            return no_reply();
        }
        return reply;
    }

} // namespace

void BluezLink::run()
{
    set_state(EndpointState::OPENING);
    Bus bus;
    std::string last_problem;

    while (!m_stop) {
        if (bus.connection && connect(bus)) {
            last_problem.clear();
            stream(bus);
        }
        release(bus);
        if (m_stop) {
            break;
        }
        if (bus.problem != last_problem) {
            MF_WARN(Journal::Component::Core, Journal::Context::InputBackend,
                "BLE link to {}: {}, trying again", m_target, bus.problem.empty() ? "lost" : bus.problem);
            last_problem = bus.problem;
        }
        set_state(EndpointState::RECONNECTING);
        wait_until(Clock::now() + m_retry);
    }

    release(bus);
    if (bus.connection && m_connected_by_us) {
        std::string ignored;
        auto* message = dbus_message_new_method_call(BLUEZ, device_path().c_str(), DEVICE_IFACE, "Disconnect");
        (void)call(bus.connection, message, 2000, ignored, nullptr, [] { });
        m_connected_by_us = false;
    }
    set_state(EndpointState::CLOSED);
}

bool BluezLink::connect(Bus& bus)
{
    const auto idle = [this] { run_due_timers(); };
    const auto objects = [&]() -> std::optional<Objects> {
        auto* message = dbus_message_new_method_call(BLUEZ, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
        const auto reply = call(bus.connection, message, CALL_MS, bus.problem, &m_stop, idle);
        if (!reply) {
            return std::nullopt;
        }
        return read_objects(reply.get());
    };
    const bool by_address = is_address(m_target);
    const std::string wanted = by_address ? lower(m_target) : m_target;
    const auto pick = [&](const Objects& found) -> std::optional<Objects::Device> {
        for (const auto& device : found.devices) {
            if (by_address ? lower(device.address) == wanted : device.name.starts_with(wanted)) {
                return device;
            }
        }
        return std::nullopt;
    };
    const auto simple = [&](const std::string& path, const char* interface, const char* method, int timeout_ms) {
        auto* message = dbus_message_new_method_call(BLUEZ, path.c_str(), interface, method);
        return static_cast<bool>(call(bus.connection, message, timeout_ms, bus.problem, &m_stop, idle));
    };

    auto found = objects();
    if (!found) {
        return false;
    }
    auto device = pick(*found);

    // Not known to BlueZ yet: scan for one retry interval.
    if (!device) {
        if (found->adapters.empty()) {
            bus.problem = "no Bluetooth adapter";
            return false;
        }
        const std::string adapter = found->adapters.front();
        const bool scanning = simple(adapter, ADAPTER_IFACE, "StartDiscovery", CALL_MS);
        const auto give_up = Clock::now() + std::max(m_retry, std::chrono::milliseconds(5000));
        while (!m_stop && !device && Clock::now() < give_up) {
            wait_until(Clock::now() + POLL_STEP);
            if (auto again = objects()) {
                device = pick(*again);
            }
        }
        if (scanning) {
            std::string ignored;
            auto* message = dbus_message_new_method_call(BLUEZ, adapter.c_str(), ADAPTER_IFACE, "StopDiscovery");
            (void)call(bus.connection, message, CALL_MS, ignored, nullptr, idle);
        }
        if (!device) {
            bus.problem = "not found";
            return false;
        }
    }
    {
        std::scoped_lock lock(m_path_lock);
        m_device_path = device->path;
    }

    if (!device->connected) {
        // Ours from the moment it is asked for: BlueZ may finish connecting after the call
        // gave up, and close() must still disconnect it.
        m_connected_by_us = true;
        if (!simple(device->path, DEVICE_IFACE, "Connect", CONNECT_MS)) {
            return false;
        }
    }

    // Wait for the device's services, then find the two characteristics under it.
    const auto resolve_by = Clock::now() + RESOLVE_WAIT;
    std::optional<Objects> resolved;
    while (!m_stop && Clock::now() < resolve_by) {
        resolved = objects();
        if (!resolved) {
            return false;
        }
        const auto now = std::ranges::find(resolved->devices, device->path, &Objects::Device::path);
        if (now == resolved->devices.end() || !now->connected) {
            bus.problem = "disconnected while resolving services";
            return false;
        }
        if (now->resolved) {
            break;
        }
        resolved.reset();
        wait_until(Clock::now() + POLL_STEP);
    }
    if (!resolved) {
        bus.problem = "services did not resolve";
        return false;
    }

    std::string notify_path;
    std::string write_path;
    const std::string under = device->path + "/";
    for (const auto& characteristic : resolved->characteristics) {
        if (!characteristic.path.starts_with(under)) {
            continue;
        }
        if (characteristic.uuid == m_channels.notify_uuid) {
            notify_path = characteristic.path;
        }
        if (!m_channels.write_uuid.empty() && characteristic.uuid == m_channels.write_uuid) {
            write_path = characteristic.path;
        }
    }
    if (notify_path.empty()) {
        bus.problem = "no characteristic " + m_channels.notify_uuid;
        return false;
    }

    auto* message = dbus_message_new_method_call(BLUEZ, notify_path.c_str(), CHARACTERISTIC_IFACE, "AcquireNotify");
    append_empty_options(message);
    const auto reply = call(bus.connection, message, CALL_MS, bus.problem, &m_stop, idle);
    if (!reply) {
        return false;
    }
    int fd = -1;
    dbus_uint16_t mtu = 0;
    DBusError error;
    dbus_error_init(&error);
    if (!dbus_message_get_args(reply.get(), &error, DBUS_TYPE_UNIX_FD, &fd, DBUS_TYPE_UINT16, &mtu, DBUS_TYPE_INVALID)) {
        bus.problem = error.message ? error.message : "AcquireNotify gave no descriptor";
        dbus_error_free(&error);
        return false;
    }
    dbus_error_free(&error);
    (void)fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);

    m_notify_fd = fd;
    m_notify_path = notify_path;
    m_write_path = write_path;
    MF_INFO(Journal::Component::Core, Journal::Context::InputBackend,
        "BLE link open: {} {} (MTU {})", device->name, device->address, mtu);
    set_state(EndpointState::OPEN);
    return true;
}

void BluezLink::stream(Bus& bus)
{
    std::array<uint8_t, 520> buffer {};
    while (!m_stop) {
        std::array<pollfd, 2> fds { {
            { .fd = m_wake_fd, .events = POLLIN, .revents = 0 },
            { .fd = m_notify_fd, .events = POLLIN, .revents = 0 },
        } };
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(next_timer() - Clock::now()).count();
        (void)poll(fds.data(), fds.size(), static_cast<int>(std::clamp<long long>(left, 0, 250)));

        if ((fds[0].revents & POLLIN) != 0) {
            uint64_t count {};
            (void)::read(m_wake_fd, &count, sizeof(count));
        }
        send_pending(bus);

        if ((fds[1].revents & POLLIN) != 0) {
            const ssize_t got = ::read(m_notify_fd, buffer.data(), buffer.size());
            if (got > 0) {
                if (m_on_chunk) {
                    m_on_chunk(std::span<const uint8_t>(buffer.data(), static_cast<size_t>(got)));
                }
            } else if (got == 0 || (errno != EAGAIN && errno != EINTR)) {
                bus.problem = "device stopped sending";
                return;
            }
        } else if ((fds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
            bus.problem = "device disconnected";
            return;
        }
        run_due_timers();
    }
}

void BluezLink::send_pending(Bus& bus)
{
    while (true) {
        std::vector<uint8_t> bytes;
        {
            std::scoped_lock lock(m_out_lock);
            if (m_out.empty()) {
                return;
            }
            bytes = std::move(m_out.front());
            m_out.pop_front();
        }
        if (!m_write_path.empty()) {
            auto* message = dbus_message_new_method_call(BLUEZ, m_write_path.c_str(), CHARACTERISTIC_IFACE, "WriteValue");
            DBusMessageIter args;
            DBusMessageIter array;
            DBusMessageIter options;
            DBusMessageIter entry;
            DBusMessageIter variant;
            dbus_message_iter_init_append(message, &args);
            dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, DBUS_TYPE_BYTE_AS_STRING, &array);
            const uint8_t* data = bytes.data();
            dbus_message_iter_append_fixed_array(&array, DBUS_TYPE_BYTE, &data, static_cast<int>(bytes.size()));
            dbus_message_iter_close_container(&args, &array);
            dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &options);
            dbus_message_iter_open_container(&options, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
            const char* key = "type";
            dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
            dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, DBUS_TYPE_STRING_AS_STRING, &variant);
            const char* type = m_channels.write_type.c_str();
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &type);
            dbus_message_iter_close_container(&entry, &variant);
            dbus_message_iter_close_container(&options, &entry);
            dbus_message_iter_close_container(&args, &options);

            std::string problem;
            if (!call(bus.connection, message, CALL_MS, problem, &m_stop, [this] { run_due_timers(); })) {
                MF_WARN(Journal::Component::Core, Journal::Context::InputBackend,
                    "BLE link to {}: write failed: {}", m_target, problem);
            }
        }
        m_backlog -= std::min(m_backlog.load(), bytes.size());
    }
}

void BluezLink::release(Bus& /*bus*/)
{
    if (m_notify_fd >= 0) {
        ::close(m_notify_fd);
        m_notify_fd = -1;
    }
    m_notify_path.clear();
    m_write_path.clear();
}

} // namespace mf_blelink

#endif // MAYAFLUX_PLATFORM_LINUX
