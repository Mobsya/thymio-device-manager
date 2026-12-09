#pragma once

#include <boost/asio/io_context.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/system/error_code.hpp>
#include <chrono>
#include <functional>
#include <string>

namespace mobsya {

struct firmware_server {
    std::string host = "www.thymio.org";
    std::string port = "443";
    std::chrono::milliseconds timeout = std::chrono::seconds(60);
};

// Configure trust for the current OS. Called lazily when a download is needed.
void configure_firmware_trust(boost::asio::ssl::context& tls);

// Completion and cancellation run on the daemon's io_context.
using http_completion = std::function<void(boost::system::error_code, std::string)>;
std::function<void()> async_firmware_get(boost::asio::io_context& io, boost::asio::ssl::context& tls,
                                         const firmware_server& server, std::string target, size_t max_body,
                                         http_completion complete);

}  // namespace mobsya
