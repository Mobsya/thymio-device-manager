#pragma once
#include "aseba_node_registery.h"
#include "firmware_https.h"
#include "thymio2_fwupgrade.h"
#include <boost/asio/thread_pool.hpp>

namespace mobsya {

// Thymio II and Thymio II Wireless share the same image and manifest.
class firmware_update_service : public boost::asio::detail::service_base<firmware_update_service>,
                                public node_status_monitor {
public:
    using image = std::shared_ptr<const thymio2_firmware_data>;
    using completion = std::function<void(boost::system::error_code, image)>;

    explicit firmware_update_service(boost::asio::execution_context& ctx, firmware_server server = {},
                                     std::unique_ptr<boost::asio::ssl::context> tls = {});
    void async_firmware_data(completion handler);
    void stop();

private:
    void node_changed(std::shared_ptr<aseba_node>, const node_id&, aseba_node::status) override;
    void fetch();
    void manifest_received(std::string body);
    void parse_image(std::string body);
    void notify_versions();
    void complete(boost::system::error_code ec);
    void shutdown() override;

    boost::asio::io_context& m_io;
    firmware_server m_server;
    std::unique_ptr<boost::asio::ssl::context> m_tls;
    std::function<void()> m_cancel;
    std::unique_ptr<boost::asio::thread_pool> m_parser;
    bool m_parsing = false;
    bool m_stopped = false;
    int m_version = 0;
    std::string m_image_target;
    image m_image;
    std::vector<completion> m_waiting;
};

}  // namespace mobsya
