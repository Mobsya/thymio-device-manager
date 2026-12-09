#include "firmware_https.h"
#include "log.h"
#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http.hpp>
#include <openssl/err.h>
#include <openssl/ssl.h>

namespace mobsya {
namespace {
namespace asio = boost::asio;
namespace http = boost::beast::http;
using tcp = asio::ip::tcp;
using boost::system::error_code;

class https_get : public std::enable_shared_from_this<https_get> {
public:
    https_get(asio::io_context& io, asio::ssl::context& tls, const firmware_server& server,
              const std::string& target, size_t limit, http_completion cb)
        : server_(server), resolver_(io), stream_(io, tls), deadline_(io),
          request_(http::verb::get, target, 11), complete_(std::move(cb)) {
        request_.set(http::field::host, server.host + (server.port == "443" ? "" : ":" + server.port));
        request_.keep_alive(false);
        parser_.body_limit(limit);
    }

    void start() {
        if(!complete_) return;
        auto self = shared_from_this();
        if(!SSL_set_min_proto_version(stream_.native_handle(), TLS1_2_VERSION) ||
           !SSL_set_tlsext_host_name(stream_.native_handle(), server_.host.c_str()) ||
           !SSL_set1_host(stream_.native_handle(), server_.host.c_str())) {
            return finish({static_cast<int>(ERR_get_error()), asio::error::get_ssl_category()});
        }
        deadline_.expires_after(server_.timeout);
        deadline_.async_wait([self](error_code ec) {
            if(!ec) self->finish(asio::error::timed_out);
        });
        resolver_.async_resolve(server_.host, server_.port, [self](error_code ec, tcp::resolver::results_type addresses) {
            if(ec || !self->complete_) return self->finish(ec);
            asio::async_connect(self->stream_.next_layer(), addresses, [self](error_code ec, const tcp::endpoint&) {
                if(ec || !self->complete_) return self->finish(ec);
                self->handshake();
            });
        });
    }

    void cancel() { finish(asio::error::operation_aborted); }

private:
    void handshake() {
        auto self = shared_from_this();
        stream_.async_handshake(asio::ssl::stream_base::client, [self](error_code ec) {
            if(ec || !self->complete_) {
                auto reason = SSL_get_verify_result(self->stream_.native_handle());
                if(reason != X509_V_OK)
                    mLogWarn("Firmware server certificate: {}", X509_verify_cert_error_string(reason));
                return self->finish(ec);
            }
            http::async_write(self->stream_, self->request_, [self](error_code ec, size_t) {
                if(ec || !self->complete_) return self->finish(ec);
                self->read();
            });
        });
    }

    void read() {
        http::async_read(stream_, buffer_, parser_, [self = shared_from_this()](error_code ec, size_t) {
            if(ec || !self->complete_) return self->finish(ec);
            if(self->parser_.get().result() != http::status::ok) {
                mLogWarn("Firmware server returned HTTP {}", self->parser_.get().result_int());
                return self->finish(make_error_code(boost::system::errc::protocol_error));
            }
            self->finish({}, std::move(self->parser_.get().body()));
        });
    }

    void finish(error_code ec, std::string body = {}) {
        if(!complete_) return;
        auto cb = std::move(complete_);
        complete_ = {};
        deadline_.cancel();
        resolver_.cancel();
        error_code ignored;
        stream_.next_layer().close(ignored);
        cb(ec, std::move(body));
    }

    firmware_server server_;
    tcp::resolver resolver_;
    asio::ssl::stream<tcp::socket> stream_;
    asio::steady_timer deadline_;
    http::request<http::empty_body> request_;
    boost::beast::flat_buffer buffer_;
    http::response_parser<http::string_body> parser_;
    http_completion complete_;
};
}  // namespace

std::function<void()> async_firmware_get(boost::asio::io_context& io, boost::asio::ssl::context& tls,
                                         const firmware_server& server, std::string target, size_t max_body,
                                         http_completion complete) {
    auto request = std::make_shared<https_get>(io, tls, server, target, max_body, std::move(complete));
    boost::asio::post(io, [request] { request->start(); });
    return [request] { request->cancel(); };
}
}  // namespace mobsya
