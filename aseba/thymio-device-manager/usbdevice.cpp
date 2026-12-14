#include "usbdevice.h"
#include <boost/asio/error.hpp>

namespace mobsya {

usb_device_service::usb_device_service(boost::asio::io_context& io_context)
    : boost::asio::detail::service_base<usb_device_service>(io_context)
    , m_context(details::usb_context::acquire_context()) {}

void usb_device_service::shutdown() {
    m_context = nullptr;
}

void usb_device_service::construct(implementation_type& impl) {
    impl.device = nullptr;
}

void usb_device_service::move_construct(implementation_type& impl, implementation_type& other_impl) {
    impl = std::move(other_impl);
}

void usb_device_service::destroy(implementation_type& impl) {
    m_context->mark_not_open(impl.device);
    close(impl);
    libusb_unref_device(impl.device);
}

void usb_device_service::assign(implementation_type& impl, libusb_device* d) {
    close(impl);
    impl.device = d;
    libusb_ref_device(d);
    m_context->mark_open(impl.device);
}


void usb_device_service::cancel(implementation_type& impl) {
    if(impl.packet_read)
        libusb_cancel_transfer(impl.packet_read);
    for(auto&& t : impl.transfers)
        libusb_cancel_transfer(t);
    impl.transfers.clear();
}

void usb_device_service::close(implementation_type& impl) {
    cancel(impl);
    if(impl.handle) {
        libusb_close(impl.handle);
        impl.handle = nullptr;
    }
    impl.in_address = impl.out_address = impl.read_size = impl.write_size = 0;
    impl.read_buffer = {};
    impl.rts = false;
    impl.dtr = false;
}

bool usb_device_service::is_open(implementation_type& impl) {
    return impl.handle != nullptr;
}

usb_device_service::native_handle_type usb_device_service::native_handle(const implementation_type& impl) const {
    return impl.handle;
}

std::size_t usb_device_service::write_channel_chunk_size(const implementation_type& impl) const {
    return impl.write_size;
}

std::size_t usb_device_service::read_channel_chunk_size(const implementation_type& impl) const {
    return impl.read_size;
}

tl::expected<void, boost::system::error_code> usb_device_service::open(implementation_type& impl) {
    if(impl.handle)
        return tl::make_unexpected(boost::asio::error::already_open);

    impl.in_address = impl.out_address = impl.read_size = impl.write_size = 0;
    auto res = libusb_open(impl.device, &impl.handle);
    if(res != LIBUSB_SUCCESS) {
        return usb::make_unexpected(res);
    }
    m_context->mark_open(impl.device);

    libusb_reset_device(impl.handle);

    for(int if_num = 0; if_num < 2; if_num++) {
        if(libusb_kernel_driver_active(impl.handle, if_num) > 0) {
            auto r = libusb_detach_kernel_driver(impl.handle, if_num);
            if(r < 0 && r != LIBUSB_ERROR_NOT_SUPPORTED) {
                close(impl);
                return usb::make_unexpected(r);
            }
        }
        if((res = libusb_claim_interface(impl.handle, if_num))) {
            close(impl);
            return usb::make_unexpected(res);
        }
    }

    libusb_config_descriptor* desc_ = nullptr;
    if(auto r = libusb_get_active_config_descriptor(impl.device, &desc_)) {
        close(impl);
        return usb::make_unexpected(r);
    }
    auto desc = std::unique_ptr<libusb_config_descriptor, decltype(&libusb_free_config_descriptor)>(
        desc_, &libusb_free_config_descriptor);
    for(int i = 0; i < desc->bNumInterfaces; i++) {
        const auto interface = desc->interface[i];
        for(int s = 0; s < interface.num_altsetting; s++) {
            if(interface.altsetting[s].bInterfaceClass != LIBUSB_CLASS_DATA)
                continue;
            libusb_claim_interface(impl.handle, i);
            for(int e = 0; e < interface.altsetting[s].bNumEndpoints; e++) {
                const auto endpoint = interface.altsetting[s].endpoint[e];
                if(endpoint.bmAttributes & LIBUSB_TRANSFER_TYPE_BULK) {
                    if((endpoint.bEndpointAddress & LIBUSB_ENDPOINT_IN) == LIBUSB_ENDPOINT_IN) {
                        impl.in_address = endpoint.bEndpointAddress;
                        impl.read_size = endpoint.wMaxPacketSize;
                    } else if((endpoint.bEndpointAddress & LIBUSB_ENDPOINT_OUT) == LIBUSB_ENDPOINT_OUT) {
                        impl.out_address = endpoint.bEndpointAddress;
                        impl.write_size = endpoint.wMaxPacketSize;
                    }
                }
            }
        }
    }
    if(impl.in_address == 0 || impl.out_address == 0 || impl.read_size == 0 || impl.write_size == 0) {
        close(impl);
        return usb::make_unexpected(usb::error_code::not_found);
    }

    libusb_control_transfer(impl.handle, 0x21, 0x22, 0, 0, nullptr, 0, 0);
    libusb_control_transfer(impl.handle, 0x21, 0x22, 3, 0, nullptr, 0, 0);
    libusb_control_transfer(impl.handle, 0x21, 0x22, 0, 0, nullptr, 0, 0);
    libusb_clear_halt(impl.handle, impl.in_address);
    libusb_clear_halt(impl.handle, impl.out_address);


    if(auto error = send_control_transfer(impl)) {
        close(impl);
        return usb::make_unexpected(error);
    }
    impl.control_line = implementation_type::default_line_coding;
    if(auto error = send_encoding(impl)) {
        close(impl);
        return usb::make_unexpected(error);
    }
    return {};
}

void usb_device_service::set_baud_rate(implementation_type& impl, baud_rate b) {
    auto br = static_cast<unsigned>(b);
    impl.control_line[0] = uint8_t(br & 0xff);
    impl.control_line[1] = uint8_t((br >> 8) & 0xff);
    impl.control_line[2] = uint8_t((br >> 16) & 0xff);
    impl.control_line[3] = uint8_t((br >> 24) & 0xff);
    send_encoding(impl);
}

void usb_device_service::set_parity(implementation_type& impl, parity p) {
    impl.control_line[5] = static_cast<unsigned char>(p);
    send_encoding(impl);
}

void usb_device_service::set_data_bits(implementation_type& impl, data_bits b) {
    impl.control_line[6] = static_cast<unsigned char>(b);
    send_encoding(impl);
}

void usb_device_service::set_stop_bits(implementation_type& impl, stop_bits b) {
    impl.control_line[4] = static_cast<unsigned char>(b);
    send_encoding(impl);
}

void usb_device_service::set_data_terminal_ready(implementation_type& impl, bool dtr) {
    impl.dtr = dtr;
    send_control_transfer(impl);
}

void usb_device_service::set_rts(implementation_type& impl, bool rts) {
    impl.rts = rts;
    send_control_transfer(impl);
}

int usb_device_service::send_control_transfer(implementation_type& impl) {
    if(!is_open(impl))
        return LIBUSB_ERROR_NO_DEVICE;
    uint16_t v = 0;
    if(impl.dtr)
        v |= 0x01;
    if(impl.rts)
        v |= 0x02;
    return libusb_control_transfer(impl.handle, 0x21, 0x22, v, 0, nullptr, 0, 0);
}

int usb_device_service::send_encoding(implementation_type& impl) {
    if(!is_open(impl))
        return LIBUSB_ERROR_NO_DEVICE;
    const auto length = static_cast<int>(impl.control_line.size());
    const int result = libusb_control_transfer(impl.handle, 0x21, 0x20, 0, 0, impl.control_line.data(), length, 0);
    if(result < 0)
        return result;
    return result == length ? LIBUSB_SUCCESS : LIBUSB_ERROR_IO;
}

usb_device::usb_device(boost::asio::io_context& io_context)
    : boost::asio::basic_io_object<usb_device_service>(io_context) {}

boost::system::error_code usb_device::clear_input_endpoint() {
    auto& impl = get_implementation();
    impl.read_buffer = {};
    const int result = impl.handle ? libusb_clear_halt(impl.handle, impl.in_address) : LIBUSB_ERROR_NO_DEVICE;
    return result == LIBUSB_SUCCESS ? boost::system::error_code{} : usb::make_error_code(result);
}

void usb_device::async_read_packet(unsigned timeout_ms, packet_handler handler) {
    struct packet_read {
        usb_device& device;
        std::vector<unsigned char> bytes;
        packet_handler handler;
        std::unique_ptr<libusb_transfer, decltype(&libusb_free_transfer)> transfer;
    };
    auto& impl = get_implementation();
    if(!impl.handle || impl.read_size == 0 || impl.packet_read) {
        const int error = impl.packet_read ? LIBUSB_ERROR_BUSY : LIBUSB_ERROR_NO_DEVICE;
        boost::asio::post(get_executor(), [handler = std::move(handler), error]() {
            handler(usb::make_error_code(error), {});
        });
        return;
    }
    auto op = std::make_unique<packet_read>(packet_read{
        *this, std::vector<unsigned char>(50 * impl.read_size), std::move(handler),
        {libusb_alloc_transfer(0), &libusb_free_transfer}});
    auto* transfer = op->transfer.get();
    int result = LIBUSB_ERROR_NO_MEM;
    if(transfer) {
        libusb_fill_bulk_transfer(transfer, impl.handle, impl.in_address, op->bytes.data(), op->bytes.size(),
            [](libusb_transfer* completed) LIBUSB_CALL {
                std::unique_ptr<packet_read> op(static_cast<packet_read*>(completed->user_data));
                auto executor = op->device.get_executor();
                boost::asio::post(executor, [op = std::move(op)]() mutable {
                    auto* t = op->transfer.get();
                    op->device.get_implementation().packet_read = nullptr;
                    const bool complete = t->status == LIBUSB_TRANSFER_COMPLETED;
                    auto ec = complete ? boost::system::error_code{} : usb::make_error_code_from_transfer(t->status);
                    // libusb permits partial data on timeout. Overflow payloads are unusable.
                    op->bytes.resize(complete || t->status == LIBUSB_TRANSFER_TIMED_OUT ? t->actual_length : 0);
                    op->handler(ec, std::move(op->bytes));
                });
            }, op.get(), timeout_ms);
        impl.packet_read = transfer;
        auto* pending = op.release();
        result = libusb_submit_transfer(transfer);
        if(result == LIBUSB_SUCCESS)
            return;
        impl.packet_read = nullptr;
        op.reset(pending);
    }
    boost::asio::post(get_executor(), [op = std::move(op), result]() { op->handler(usb::make_error_code(result), {}); });
}


usb_device::~usb_device() {
    close();
}

usb_device::usb_device(usb_device&& o) = default;

void usb_device::assign(libusb_device* d) {
    this->get_service().assign(this->get_implementation(), d);
}

void swap(usb_device& a, usb_device& b) {
    std::swap(a.get_implementation(), b.get_implementation());
    std::swap(a.m_transfer_pool, b.m_transfer_pool);
}

tl::expected<void, boost::system::error_code> usb_device::open() {
    return this->get_service().open(this->get_implementation());
}

void usb_device::cancel() {
    this->get_service().cancel(this->get_implementation());
}

void usb_device::close() {
    this->get_service().close(this->get_implementation());
}

bool usb_device::is_open() {
    return this->get_service().is_open(this->get_implementation());
}

usb_device::native_handle_type usb_device::native_handle() const {
    return this->get_service().native_handle(this->get_implementation());
}

usb_device_identifier usb_device::usb_device_id() const {
    if(!this->native_handle())
        return {0, 0};
    libusb_device_descriptor desc;
    libusb_get_device_descriptor(libusb_get_device(this->native_handle()), &desc);
    return {desc.idVendor, desc.idProduct};
}

std::string usb_device::usb_device_name() const {
    std::string s;
    s.resize(256);
    if(!this->native_handle())
        return {};
    libusb_device_descriptor desc;
    libusb_get_device_descriptor(libusb_get_device(this->native_handle()), &desc);
    auto l = libusb_get_string_descriptor_ascii(this->get_implementation().handle, desc.iProduct,
                                                reinterpret_cast<unsigned char*>(&s[0]), int(s.size()));
    if(l <= 0) {
        return {};
    }
    s.resize(std::size_t(l));
    s.erase(std::find_if(s.rbegin(), s.rend(), [](int ch) { return !std::isspace(ch); }).base(), s.end());
    return s;
}

int usb_device::usb_device_address() const {
    if(!this->native_handle())
        return -1;
    return libusb_get_device_address(libusb_get_device(this->native_handle()));
}

std::size_t usb_device::write_channel_chunk_size() const {
    return this->get_service().write_channel_chunk_size(this->get_implementation());
}

std::size_t usb_device::read_channel_chunk_size() const {
    return this->get_service().read_channel_chunk_size(this->get_implementation());
}


void usb_device::set_baud_rate(baud_rate v) {
    this->get_service().set_baud_rate(this->get_implementation(), v);
}
void usb_device::set_data_bits(data_bits v) {
    this->get_service().set_data_bits(this->get_implementation(), v);
}

void usb_device::set_stop_bits(stop_bits v) {
    this->get_service().set_stop_bits(this->get_implementation(), v);
}

void usb_device::set_parity(parity v) {
    this->get_service().set_parity(this->get_implementation(), v);
}

void usb_device::set_data_terminal_ready(bool v) {
    this->get_service().set_data_terminal_ready(this->get_implementation(), v);
}

void usb_device::set_rts(bool rts) {
    this->get_service().set_rts(this->get_implementation(), rts);
}


}  // namespace mobsya
