#include "usbserver.h"
#include "log.h"
#include "aseba_endpoint.h"
#include "wireless_configurator_service.h"

namespace mobsya {
usb_server::usb_server(boost::asio::io_context& io_service, std::initializer_list<usb_device_identifier> devices)
    : m_io_ctx(io_service), m_acceptor(io_service, devices) {}


bool usb_server::should_open_for_configuration(const usb_device& d) const {
    auto& service = boost::asio::use_service<wireless_configurator_service>(m_io_ctx);
    return service.is_enabled() && d.usb_device_id().product_id == THYMIO_WIRELESS_DEVICE_ID.product_id;
}

void usb_server::register_configurable_dongle(aseba_device&& d) const {
    auto& service = boost::asio::use_service<wireless_configurator_service>(m_io_ctx);
    service.register_configurable_dongle(std::move(d));
}

void usb_server::open_endpoint(std::shared_ptr<aseba_endpoint> session, unsigned retries) {
    usb_device& device = session->usb();
    auto result = device.open();
    if(!result) {
        // Enumeration can precede udev applying the desktop user's access rule.
        if(retries && result.error() == usb::make_error_code(LIBUSB_ERROR_ACCESS)) {
            auto timer = std::make_shared<boost::asio::steady_timer>(m_io_ctx, std::chrono::milliseconds(250));
            timer->async_wait([this, timer, session, retries](boost::system::error_code ec) {
                if(!ec) open_endpoint(session, retries - 1);
            });
        } else {
            mLogError("Can not open usb device {}", result.error().message());
        }
        return;
    }
    if(should_open_for_configuration(device)) {
        register_configurable_dongle(std::move(*session->device()));
    } else {
        device.set_data_terminal_ready(true);
        session->set_endpoint_type(aseba_endpoint::endpoint_type::thymio);
        session->set_endpoint_name(device.usb_device_name());
        session->start();
    }
}

void usb_server::accept() {
    auto session = aseba_endpoint::create_for_usb(m_io_ctx);
    m_acceptor.accept_async(session->usb(), [session, this](boost::system::error_code ec) {
        if(ec) {
            mLogError("system_error: {}", ec.message());
        } else {
            mLogInfo("New Aseba endpoint over USB device connected");
            open_endpoint(session, 12);
        }
        accept();
    });
}

}  // namespace mobsya
