#pragma once
#include "discovery.h"
#include <boost/asio/io_context.hpp>

namespace mobsya {
class aseba_endpoint;
class aseba_tcp_acceptor : public boost::asio::detail::service_base<aseba_tcp_acceptor> {
public:
    explicit aseba_tcp_acceptor(boost::asio::execution_context& ctx);
    void accept(discovery_contact contact);
    void prune_expired();

private:
    boost::asio::io_context& io;
    std::map<std::pair<std::string, uint16_t>, std::weak_ptr<aseba_endpoint>> endpoints;
};
} // namespace mobsya
