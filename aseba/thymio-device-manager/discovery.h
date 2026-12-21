#pragma once

#include <boost/asio/ip/tcp.hpp>
#include <functional>
#include <map>
#include <memory>
#include <string>

namespace mobsya {

struct discovery_contact {
    std::string name;
    std::string type;
    std::string domain;
    unsigned interface_index = 0;
    boost::asio::ip::tcp::endpoint endpoint;
    std::map<std::string, std::string> properties;
};

// Start once on the daemon's io_context. Resolved contacts are delivered there.
// Withdrawing an advertisement does not terminate an established TCP session.
class service_discovery {
public:
    using contact_handler = std::function<void(discovery_contact)>;
    virtual ~service_discovery() = default;
    virtual void publish(discovery_contact manager) = 0;
    virtual void browse(contact_handler on_contact) = 0;
    virtual void stop() = 0;
};

std::unique_ptr<service_discovery> make_discovery(boost::asio::io_context& io);

} // namespace mobsya
