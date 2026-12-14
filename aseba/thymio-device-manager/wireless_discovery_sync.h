#pragma once

#include "usbdevice.h"
#include "aseba_message_writer.h"

namespace mobsya {

// Aseba frames have no delimiter. After a lost USB packet, drain the damaged
// reply and match a fresh identity reply before resuming the stream.
class wireless_discovery_sync : public std::enable_shared_from_this<wireless_discovery_sync> {
public:
    using completion = std::function<void(boost::system::error_code)>;

    static void start(usb_device& usb, const Aseba::Message& expected, std::function<void()> probe,
                      completion done) {
        auto op = std::shared_ptr<wireless_discovery_sync>(
            new wireless_discovery_sync(usb, expected, std::move(probe), std::move(done)));
        // The dongle can keep returning the same overflow until the host
        // clears the bulk IN endpoint, even for subsequent eight-byte replies.
        if(auto error = usb.clear_input_endpoint()) {
            op->m_done(error);
            return;
        }
        op->read();
    }

private:
    wireless_discovery_sync(usb_device& usb, const Aseba::Message& expected, std::function<void()> probe,
                            completion done)
        : m_usb(usb)
        , m_probe(std::move(probe))
        , m_done(std::move(done))
        , m_marker(serialize_aseba_frame(expected).rawData) {}

    void read() {
        if(++m_reads > 12 || std::chrono::steady_clock::now() >= m_deadline) {
            m_done(boost::asio::error::timed_out);
            return;
        }
        m_usb.async_read_packet(m_waiting_for_marker ? 350 : 80,
            [self = shared_from_this()](boost::system::error_code ec, std::vector<unsigned char> data) {
                self->received(ec, data);
            });
    }

    void received(boost::system::error_code ec, const std::vector<unsigned char>& data) {
        const bool timeout = ec == usb::make_error_code(LIBUSB_ERROR_TIMEOUT);
        const bool overflow = ec == usb::make_error_code(LIBUSB_ERROR_OVERFLOW);
        if(overflow) {
            if(auto error = m_usb.clear_input_endpoint()) {
                m_done(error);
                return;
            }
        } else if(ec && !timeout) {
            m_done(ec);
            return;
        }
        if(!m_waiting_for_marker) {
            if(timeout && data.empty()) {
                m_waiting_for_marker = true;
                m_probe();
            }
        } else if(!overflow && !data.empty() && data.size() <= m_marker.size() - m_matched &&
                  std::equal(data.begin(), data.end(), m_marker.begin() + m_matched)) {
            m_matched += data.size();
            if(m_matched == m_marker.size()) {
                m_done({});
                return;
            }
        } else {
            // A delayed tail or another overflow invalidates this probe.
            m_matched = 0;
            m_waiting_for_marker = false;
        }
        read();
    }

    usb_device& m_usb;
    std::function<void()> m_probe;
    completion m_done;
    const std::chrono::steady_clock::time_point m_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    std::vector<unsigned char> m_marker;
    size_t m_matched = 0;
    unsigned m_reads = 0;
    bool m_waiting_for_marker = false;
};
}  // namespace mobsya
