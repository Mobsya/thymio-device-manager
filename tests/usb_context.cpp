#include <aseba/thymio-device-manager/usbserver.h>
#include <aseba/thymio-device-manager/wireless_discovery_sync.h>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <utility>

namespace {
int init_error = LIBUSB_ERROR_OTHER;
int init_calls = 0;
int exit_calls = 0;
int enumerations = 0;
int lists_freed = 0;
int input_clears = 0;
int line_coding_bytes = 7;
int line_coding_calls = 0;
int handle_closes = 0;
std::array<unsigned char, 7> last_line_coding{};
libusb_device* empty_list[] = {nullptr};
int device_storage;
libusb_device* dongle_list[] = {reinterpret_cast<libusb_device*>(&device_storage), nullptr};
bool delayed_access = false;
int open_attempts = 0;
std::atomic<int> event_calls{0};
int context_storage;
libusb_transfer* submitted_transfer = nullptr;
int submit_result = LIBUSB_SUCCESS;

libusb_context* expected_context() {
    return reinterpret_cast<libusb_context*>(&context_storage);
}

class test_usb_device : public mobsya::usb_device {
public:
    using usb_device::usb_device;
    std::size_t read_buffer_count() const { return get_implementation().buffers_pool.size(); }
    void prepare_packet_read() {
        get_implementation().read_size = 64;
        get_implementation().in_address = 0x82;
        get_implementation().handle = reinterpret_cast<libusb_device_handle*>(&context_storage);
    }
    ~test_usb_device() { get_implementation().handle = nullptr; }
    void buffer_partial_reply() {
        auto& buffer = get_implementation().read_buffer;
        buffer.reserve(2, 64);
        buffer.commit(2);
    }
    std::size_t buffered_bytes() const { return get_implementation().read_buffer.size(); }
};

enum class sync_result { complete, unplug, recurring_overflow };

bool check_discovery_sync(sync_result scenario) {
    input_clears = 0;
    boost::asio::io_context io;
    test_usb_device device(io);
    device.prepare_packet_read();
    device.buffer_partial_reply();
    int requests = 0;
    int completions = 0;
    boost::system::error_code error;
    Aseba::NodePresent marker;
    marker.source = 0x7a1f;
    marker.version = 9;
    mobsya::wireless_discovery_sync::start(device, marker, [&] { ++requests; },
        [&](auto ec) { error = ec; ++completions; });
    auto deliver = [&](libusb_transfer_status status, std::initializer_list<unsigned char> bytes) {
        auto* transfer = std::exchange(submitted_transfer, nullptr);
        if(!transfer || transfer->length < static_cast<int>(bytes.size()))
            return false;
        std::copy(bytes.begin(), bytes.end(), transfer->buffer);
        transfer->actual_length = static_cast<int>(bytes.size());
        transfer->status = status;
        transfer->callback(transfer);
        io.restart();
        io.run();
        return true;
    };
    if(device.buffered_bytes() || input_clears != 1 || !deliver(LIBUSB_TRANSFER_COMPLETED, {'u', 'e'}) ||
       !deliver(LIBUSB_TRANSFER_OVERFLOW, {1, 2, 3}) || input_clears != 2 || requests || completions)
        return false;
    if(!deliver(LIBUSB_TRANSFER_TIMED_OUT, {}) || requests != 1)
        return false;
    if(scenario == sync_result::recurring_overflow) {
        for(unsigned i = 0; submitted_transfer && i < 20; ++i)
            if(!deliver(LIBUSB_TRANSFER_OVERFLOW, {}))
                return false;
        return !submitted_transfer && completions == 1 && error == boost::asio::error::timed_out;
    }
    if(scenario == sync_result::unplug)
        return deliver(LIBUSB_TRANSFER_COMPLETED, {2, 0, 31}) && deliver(LIBUSB_TRANSFER_NO_DEVICE, {}) && !submitted_transfer && completions == 1 &&
               error == mobsya::usb::make_error_code(LIBUSB_ERROR_NO_DEVICE);
    // An otherwise valid marker from another node cannot establish the boundary.
    return deliver(LIBUSB_TRANSFER_COMPLETED, {2, 0, 7, 0, 12, 144, 9, 0}) && completions == 0 &&
           deliver(LIBUSB_TRANSFER_TIMED_OUT, {}) && requests == 2 &&
           deliver(LIBUSB_TRANSFER_COMPLETED, {2, 0, 31}) && completions == 0 &&
           deliver(LIBUSB_TRANSFER_TIMED_OUT, {122, 12, 144, 9, 0}) && completions == 1 &&
           !error && !submitted_transfer;
}

bool check_line_coding() {
    boost::asio::io_context io;
    const std::array<unsigned char, 7> expected{0, 194, 1, 0, 0, 0, 8};
    for(int result : {7, 6, static_cast<int>(LIBUSB_ERROR_PIPE)}) {
        mobsya::usb_device device(io);
        line_coding_bytes = result;
        line_coding_calls = 0;
        handle_closes = 0;
        auto opened = device.open();
        if(line_coding_calls != 1 || last_line_coding != expected)
            return false;
        if(result == 7) {
            if(!opened || !device.is_open())
                return false;
            device.close();
        } else if(opened || device.is_open() ||
                  opened.error() != mobsya::usb::make_error_code(result < 0 ? result : LIBUSB_ERROR_IO)) {
            return false;
        }
        if(handle_closes != 1)
            return false;
    }
    return true;
}

enum class partial_read { timeout, valid_tail, unplug };
bool check_partial_discovery_read(partial_read outcome) {
    boost::asio::io_context io;
    test_usb_device device(io);
    device.prepare_packet_read();
    device.set_discovery_read_timeout(true);
    std::array<uint8_t, 4> bytes{};
    boost::system::error_code error;
    size_t received = 0;
    unsigned calls = 0;
    device.async_read_some(boost::asio::buffer(bytes), [&](boost::system::error_code ec, size_t count) {
        ++calls;
        error = ec;
        received = count;
    });
    auto* first = std::exchange(submitted_transfer, nullptr);
    if(!first || !first->timeout || first->length != 64)
        return false;
    first->buffer[0] = 1;
    first->buffer[1] = 2;
    first->actual_length = 2;
    first->status = LIBUSB_TRANSFER_COMPLETED;
    if(outcome == partial_read::unplug) submit_result = LIBUSB_ERROR_NO_DEVICE;
    first->callback(first);
    io.run();
    submit_result = LIBUSB_SUCCESS;
    if(outcome != partial_read::unplug) {
        auto* second = std::exchange(submitted_transfer, nullptr);
        if(calls || !second || !second->timeout)
            return false;
        if(outcome == partial_read::valid_tail) {
            second->buffer[0] = 3;
            second->buffer[1] = 4;
        }
        second->actual_length = outcome == partial_read::valid_tail ? 2 : 0;
        second->status = LIBUSB_TRANSFER_TIMED_OUT;
        second->callback(second);
        io.restart();
        io.run();
    }
    if(outcome == partial_read::valid_tail)
        return calls == 1 && !error && received == 4 && bytes == std::array<uint8_t, 4>{1, 2, 3, 4} &&
               device.read_buffer_count() == 0 && !submitted_transfer;
    const int expected = outcome == partial_read::unplug ? LIBUSB_ERROR_NO_DEVICE : LIBUSB_ERROR_TIMEOUT;
    return calls == 1 && received == 0 && error == mobsya::usb::make_error_code(expected) &&
           device.read_buffer_count() == 0 && !submitted_transfer;
}

bool check_transfer_failure(libusb_transfer_status status, libusb_error expected_error) {
    boost::asio::io_context io;
    test_usb_device device(io);
    const std::array<unsigned char, 4> original{1, 2, 3, 4};
    for(bool read : {true, false}) {
        auto bytes = original;
        int calls = 0;
        boost::system::error_code error;
        std::size_t transferred = bytes.size();
        auto handler = [&](boost::system::error_code ec, std::size_t size) {
            ++calls;
            error = ec;
            transferred = size;
        };
        if(read)
            device.async_read_some(boost::asio::buffer(bytes), std::move(handler));
        else
            device.async_write_some(boost::asio::buffer(std::as_const(bytes)), std::move(handler));

        auto* transfer = std::exchange(submitted_transfer, nullptr);
        if(!transfer) {
            std::cerr << "USB transfer was not submitted\n";
            return false;
        }
        const auto buffers_in_flight = device.read_buffer_count();
        transfer->status = status;
        transfer->callback(transfer);
        const bool completed_inline = calls != 0;
        io.restart();
        io.run();
        if(completed_inline || calls != 1 || error != mobsya::usb::make_error_code(expected_error) ||
           transferred != 0 || bytes != original || buffers_in_flight != (read ? 1u : 0u) ||
           device.read_buffer_count() != 0) {
            std::cerr << "Incorrect USB " << (read ? "read" : "write") << " completion for status " << status << '\n';
            return false;
        }
    }
    return true;
}
}

// A failed initialization does not provide a usable context. Neither the event
// thread nor cleanup may call libusb with it, regardless of the failure code.
extern "C" int __wrap_libusb_init_context(libusb_context** context, const libusb_init_option*, int) {
    ++init_calls;
    if(init_error == LIBUSB_SUCCESS)
        *context = expected_context();
    return init_error;
}

extern "C" int __wrap_libusb_handle_events_timeout(libusb_context* context, timeval*) {
    if(init_error != LIBUSB_SUCCESS || context != expected_context()) {
        std::cerr << "USB event processing used an uninitialized context\n";
        std::abort();
    }
    ++event_calls;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return LIBUSB_SUCCESS;
}

extern "C" void __wrap_libusb_exit(libusb_context* context) {
    if(init_error != LIBUSB_SUCCESS || context != expected_context()) {
        std::cerr << "USB cleanup used an uninitialized context\n";
        std::abort();
    }
    ++exit_calls;
}

extern "C" ssize_t __wrap_libusb_get_device_list(libusb_context*, libusb_device*** list) {
    if(delayed_access) {
        *list = dongle_list;
        return 1;
    }
    if(++enumerations == 1)
        return LIBUSB_ERROR_IO;
    *list = empty_list;
    return 0;
}

extern "C" void __wrap_libusb_free_device_list(libusb_device** list, int) {
    if(!delayed_access && (enumerations < 2 || list != empty_list))
        std::abort();
    ++lists_freed;
}

extern "C" int __wrap_libusb_submit_transfer(libusb_transfer* transfer) {
    if(submit_result == LIBUSB_SUCCESS)
        submitted_transfer = transfer;
    return submit_result;
}

// Exercise usb_device::open, including the control transfer and partial-open cleanup.
extern "C" int __wrap_libusb_get_device_descriptor(libusb_device*, libusb_device_descriptor* desc) {
    *desc = {};
    desc->idVendor = 0x0617;
    desc->idProduct = 0x000c;
    return LIBUSB_SUCCESS;
}
extern "C" libusb_device* __wrap_libusb_ref_device(libusb_device* device) { return device; }
extern "C" void __wrap_libusb_unref_device(libusb_device*) {}
extern "C" int __wrap_libusb_open(libusb_device*, libusb_device_handle** handle) {
    if(delayed_access) {
        ++open_attempts;
        // After one access failure, removal during the retry must end it.
        return open_attempts == 1 ? LIBUSB_ERROR_ACCESS : LIBUSB_ERROR_NO_DEVICE;
    }
    *handle = reinterpret_cast<libusb_device_handle*>(&context_storage);
    return LIBUSB_SUCCESS;
}
extern "C" void __wrap_libusb_close(libusb_device_handle*) { ++handle_closes; }
extern "C" int __wrap_libusb_reset_device(libusb_device_handle*) { return LIBUSB_SUCCESS; }
extern "C" int __wrap_libusb_kernel_driver_active(libusb_device_handle*, int) { return 0; }
extern "C" int __wrap_libusb_claim_interface(libusb_device_handle*, int) { return LIBUSB_SUCCESS; }
extern "C" int __wrap_libusb_get_active_config_descriptor(libusb_device*, libusb_config_descriptor** config) {
    static libusb_endpoint_descriptor endpoints[2]{};
    endpoints[0].bEndpointAddress = 0x82;
    endpoints[1].bEndpointAddress = 0x03;
    for(auto& endpoint : endpoints) {
        endpoint.wMaxPacketSize = 64;
        endpoint.bmAttributes = LIBUSB_TRANSFER_TYPE_BULK;
    }
    static libusb_interface_descriptor alternate{};
    alternate.bInterfaceClass = LIBUSB_CLASS_DATA;
    alternate.bNumEndpoints = 2;
    alternate.endpoint = endpoints;
    static libusb_interface interface{&alternate, 1};
    static libusb_config_descriptor descriptor{};
    descriptor.bNumInterfaces = 1;
    descriptor.interface = &interface;
    *config = &descriptor;
    return LIBUSB_SUCCESS;
}
extern "C" void __wrap_libusb_free_config_descriptor(libusb_config_descriptor*) {}
extern "C" int __wrap_libusb_control_transfer(libusb_device_handle*, uint8_t type, uint8_t request, uint16_t,
                                              uint16_t index, unsigned char* data, uint16_t size, unsigned) {
    if(type == 0x21 && request == 0x22 && size == 0)
        return LIBUSB_SUCCESS;
    if(type != 0x21 || request != 0x20 || size != 7 || index != 0)
        std::abort();
    std::copy_n(data, size, last_line_coding.begin());
    ++line_coding_calls;
    return line_coding_bytes;
}

extern "C" int __wrap_libusb_clear_halt(libusb_device_handle*, unsigned char endpoint) {
    if(endpoint != 0x82 && endpoint != 0x03)
        std::abort();
    ++input_clears;
    return LIBUSB_SUCCESS;
}

int main(int argc, char** argv) {
    if(argc == 2 && std::string_view(argv[1]) == "--wireless-discovery") {
        init_error = LIBUSB_SUCCESS;
        return check_line_coding() && check_discovery_sync(sync_result::complete) &&
               check_discovery_sync(sync_result::unplug) && check_discovery_sync(sync_result::recurring_overflow) ? 0 : 1;
    }
    if(argc == 2 && std::string_view(argv[1]) == "--transfer-errors") {
        init_error = LIBUSB_SUCCESS;
        const bool removed = check_transfer_failure(LIBUSB_TRANSFER_NO_DEVICE, LIBUSB_ERROR_NO_DEVICE);
        const bool cancelled = check_transfer_failure(LIBUSB_TRANSFER_CANCELLED, LIBUSB_ERROR_INTERRUPTED);
        const bool overflow = check_transfer_failure(LIBUSB_TRANSFER_OVERFLOW, LIBUSB_ERROR_OVERFLOW);
        return removed && cancelled && overflow && check_partial_discovery_read(partial_read::timeout) &&
               check_partial_discovery_read(partial_read::valid_tail) && check_partial_discovery_read(partial_read::unplug) ? 0 : 1;
    }
    if(argc == 2 && std::string_view(argv[1]) == "--hotplug-access") {
        init_error = LIBUSB_SUCCESS;
        delayed_access = true;
        boost::asio::io_context io;
        mobsya::usb_server server(io, {{0x0617, 0x000c}});
        server.accept();
        io.run_for(std::chrono::seconds(2));
        // Release the next pending accept while its endpoint services are alive.
        boost::asio::use_service<mobsya::usb_acceptor_service>(io).shutdown();
        io.poll();
        return open_attempts == 2 ? 0 : 1;
    }
    if(argc == 2 && std::string_view(argv[1]) == "--enumeration") {
        init_error = LIBUSB_SUCCESS;
        boost::asio::io_context io;
        mobsya::usb_acceptor acceptor(io);
        mobsya::usb_device device(io);
        acceptor.accept_async(device, [](boost::system::error_code) { std::abort(); });
        // Releasing a device replaces the pending poll with an earlier one.
        // A failure on that poll must still schedule the next attempt.
        boost::asio::use_service<mobsya::usb_acceptor_service>(io).free_device(nullptr);
        while(lists_freed == 0) {
            if(io.run_one() == 0)
                break;
        }
        if(enumerations != 2 || lists_freed != 1) {
            std::cerr << "USB enumeration did not recover on the next poll\n";
            return 1;
        }
        return 0;
    }
    for(int error : {LIBUSB_ERROR_OTHER, LIBUSB_ERROR_ACCESS}) {
        init_error = error;
        try {
            auto context = mobsya::details::usb_context::acquire_context();
            std::cerr << "USB initialization failure was ignored\n";
            return 1;
        } catch(const boost::system::system_error& e) {
            if(e.code() != mobsya::usb::make_error_code(error)) {
                std::cerr << "USB initialization reported the wrong error: " << e.what() << '\n';
                return 1;
            }
        }
    }

    // A later successful initialization must still share one context and run
    // its event thread until the last owner releases it.
    init_error = LIBUSB_SUCCESS;
    {
        auto context = mobsya::details::usb_context::acquire_context();
        auto second_owner = mobsya::details::usb_context::acquire_context();
        if(context != second_owner || init_calls != 3) {
            std::cerr << "USB context was not shared after successful initialization\n";
            return 1;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while(event_calls == 0 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if(event_calls == 0) {
            std::cerr << "USB event processing did not start\n";
            return 1;
        }
    }
    if(exit_calls != 1) {
        std::cerr << "USB context was not released exactly once\n";
        return 1;
    }
}
