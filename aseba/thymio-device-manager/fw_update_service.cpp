#include "fw_update_service.h"
#include "log.h"
#include <boost/asio/post.hpp>
#include <boost/beast/core/string.hpp>
#include <charconv>
#include <pugixml.hpp>
#include <string_view>

namespace mobsya {
namespace {
namespace asio = boost::asio;
constexpr auto manifest = "/update/Thymio2-firmware-meta.xml";

bool uses_thymio2_firmware(const aseba_node& node) {
    return node.type() == aseba_node::node_type::Thymio2 || node.type() == aseba_node::node_type::Thymio2Wireless;
}

std::string image_target(std::string_view url, const firmware_server& server) {
    // Only send origin-form request targets to our configured HTTPS server.
    if(url.substr(0, 8) == "https://") {
        url.remove_prefix(8);
        auto slash = url.find('/');
        if(slash == url.npos) return {};
        auto authority = url.substr(0, slash);
        auto with_port = server.host + ":" + server.port;
        if(!boost::beast::iequals(authority, with_port) &&
           !(server.port == "443" && boost::beast::iequals(authority, server.host))) return {};
        url.remove_prefix(slash);
    }
    if(url.empty() || url.front() != '/' || url.substr(0, 2) == "//") return {};
    for(unsigned char c : url)
        if(c <= 0x20 || c >= 0x7f || c == '#' || c == '\\') return {};
    return std::string(url);
}
}  // namespace

firmware_update_service::firmware_update_service(asio::execution_context& ctx, firmware_server server,
                                                 std::unique_ptr<asio::ssl::context> tls)
    : service_base(static_cast<asio::io_context&>(ctx)), m_io(get_io_context()),
      m_server(std::move(server)), m_tls(std::move(tls)) {
    start_node_monitoring(asio::use_service<aseba_node_registery>(ctx));
}

void firmware_update_service::node_changed(std::shared_ptr<aseba_node> node, const node_id&, aseba_node::status status) {
    if(!node || status != aseba_node::status::available || !uses_thymio2_firmware(*node)) return;
    if(m_version) notify_versions();
    else fetch();
}

void firmware_update_service::notify_versions() {
    for(const auto& entry : asio::use_service<aseba_node_registery>(m_io).nodes()) {
        auto node = entry.second.lock();
        if(node && uses_thymio2_firmware(*node) && node->firwmware_version() != m_version)
            asio::post(m_io, [node, version = m_version] { node->set_available_firmware_version(version); });
    }
}

void firmware_update_service::async_firmware_data(completion handler) {
    if(m_image || m_stopped) {
        asio::post(m_io, [this, cb = std::move(handler)] {
            if(m_stopped) cb(asio::error::operation_aborted, {});
            else cb({}, m_image);
        });
        return;
    }
    m_waiting.push_back(std::move(handler));
    fetch();
}

void firmware_update_service::fetch() {
    if(m_cancel || m_parsing || m_stopped) return;
    const bool metadata = m_image_target.empty();
    const std::string target = metadata ? manifest : m_image_target;
    try {
        if(!m_tls) {
            auto tls = std::make_unique<asio::ssl::context>(asio::ssl::context::tls_client);
            configure_firmware_trust(*tls);
            m_tls = std::move(tls);
        }
        m_cancel = async_firmware_get(m_io, *m_tls, m_server, target, metadata ? 64 * 1024 : 4 * 1024 * 1024,
            [this, metadata, target](boost::system::error_code ec, std::string body) {
                m_cancel = {};
                if(ec) {
                    mLogWarn("Firmware download {} failed: {}", target, ec.message());
                    complete(ec);
                } else if(metadata) {
                    manifest_received(std::move(body));
                } else {
                    parse_image(std::move(body));
                }
            });
    } catch(const boost::system::system_error& e) {
        mLogWarn("Firmware HTTPS setup failed: {}", e.what());
        complete(e.code());
    }
}

void firmware_update_service::manifest_received(std::string body) {
    pugi::xml_document doc;
    auto result = doc.load_buffer(body.data(), body.size());
    auto node = doc.document_element();
    std::string_view version = node.attribute("version").as_string();
    int number = 0;
    auto parsed = std::from_chars(version.data(), version.data() + version.size(), number);
    auto target = image_target(node.attribute("url").as_string(), m_server);
    if(!result || std::string_view(node.name()) != "firmware" || parsed.ec != std::errc{} ||
       parsed.ptr != version.data() + version.size() || number <= 0 || target.empty()) {
        mLogWarn("Invalid firmware manifest from {}", m_server.host);
        complete(make_error_code(boost::system::errc::invalid_argument));
        return;
    }
    m_image_target = std::move(target);
    m_version = number;
    notify_versions();
    if(!m_waiting.empty()) fetch();
}

void firmware_update_service::parse_image(std::string body) {
    if(!m_parser) m_parser = std::make_unique<asio::thread_pool>(1);
    m_parsing = true;
    // Parse before handing the robot to the flasher. Keep the daemon responsive.
    asio::post(*m_parser, [this, body = std::move(body), work = asio::make_work_guard(m_io)]() mutable {
        auto pages = details::extract_pages_from_hex(std::move(body));
        image data;
        if(pages && !pages->empty())
            data = std::make_shared<thymio2_firmware_data>(std::make_move_iterator(pages->begin()),
                                                           std::make_move_iterator(pages->end()));
        asio::post(m_io, [this, data = std::move(data)] {
            m_parsing = false;
            if(m_stopped) return;
            if(!data) {
                mLogWarn("Invalid firmware image from {}", m_server.host);
                complete(make_error_code(boost::system::errc::invalid_argument));
                return;
            }
            m_image = data;
            complete({});
        });
    });
}

void firmware_update_service::complete(boost::system::error_code ec) {
    auto waiting = std::exchange(m_waiting, {});
    for(auto& cb : waiting) cb(ec, m_image);
}

void firmware_update_service::stop() {
    m_stopped = true;
    disconnect();
    if(auto cancel = std::exchange(m_cancel, {})) cancel();
    complete(asio::error::operation_aborted);
}

void firmware_update_service::shutdown() {
    // The execution context is destroying queued handlers. Do not start endpoint work here.
    m_stopped = true;
    disconnect();
    m_waiting.clear();
    m_cancel = {};
    if(m_parser) m_parser->join();
}
}  // namespace mobsya
