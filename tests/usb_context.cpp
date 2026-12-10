#include <aseba/thymio-device-manager/usbacceptor.h>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {
int init_error = LIBUSB_ERROR_OTHER;
int init_calls = 0;
int exit_calls = 0;
int enumerations = 0;
int lists_freed = 0;
libusb_device* empty_list[] = {nullptr};
std::atomic<int> event_calls{0};
int context_storage;

libusb_context* expected_context() {
    return reinterpret_cast<libusb_context*>(&context_storage);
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
    if(++enumerations == 1)
        return LIBUSB_ERROR_IO;
    *list = empty_list;
    return 0;
}

extern "C" void __wrap_libusb_free_device_list(libusb_device** list, int) {
    if(enumerations < 2 || list != empty_list)
        std::abort();
    ++lists_freed;
}

int main(int argc, char** argv) {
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
