#include "aseba_tcpacceptor.h"
#include <fmt/ostream.h>
#include <regex>
#include "aseba_endpoint.h"
#include "log.h"
#include "interfaces.h"

namespace mobsya {

static const std::map<std::string, aseba_endpoint::endpoint_type> endpoint_type_mapping = {
    {"Thymio II", aseba_endpoint::endpoint_type::simulated_thymio},
    {"Dummy Node", aseba_endpoint::endpoint_type::simulated_dummy_node}};

aseba_tcp_acceptor::aseba_tcp_acceptor(boost::asio::execution_context& ctx)
    : service_base(static_cast<boost::asio::io_context&>(ctx)), io(static_cast<boost::asio::io_context&>(ctx)) {}

void aseba_tcp_acceptor::prune_expired() {
    for (auto it = endpoints.begin(); it != endpoints.end();) {
        if (it->second.expired()) it = endpoints.erase(it);
        else ++it;
    }
}

void aseba_tcp_acceptor::accept(discovery_contact contact) {
    if (contact.type != "aseba" || contact.endpoint.address().is_unspecified()) return;
    const bool local = endpoint_is_local(contact.endpoint);
    if (!local && contact.name.find("Not A Thymio 3") != 0) return;

    // A local simulator may advertise the same listening socket on several interfaces.
    auto key = std::make_pair(local ? std::string{} : contact.name, contact.endpoint.port());
    auto& existing = endpoints[key];
    if (!existing.expired()) return;

    auto session = aseba_endpoint::create_for_tcp(io);
    existing = session; // Coalesce sightings while the connect is pending too.
    auto endpoint = contact.endpoint;
    session->tcp().async_connect(endpoint, [session, contact = std::move(contact)](auto ec) {
        if (ec) {
            mLogWarn("[tcp] Failed to connect to {} at {}: {}", contact.name, fmt::streamed(contact.endpoint),
                     ec.message());
            return;
        }
        auto type = aseba_endpoint::endpoint_type::unknown;
        auto property = contact.properties.find("type");
        if (property != contact.properties.end()) {
            auto mapping = endpoint_type_mapping.find(property->second);
            if (mapping != endpoint_type_mapping.end()) type = mapping->second;
        }
        auto version = contact.properties.find("protovers");
        mLogInfo("[tcp] Connected to {} at {} (protocol {})", contact.name, fmt::streamed(contact.endpoint),
                 version == contact.properties.end() ? "5" : version->second);
        session->set_endpoint_name(std::regex_replace(contact.name, std::regex(" on [^ ]+$"), std::string{}));
        session->set_endpoint_type(type);
        session->start();
    });
}
} // namespace mobsya
