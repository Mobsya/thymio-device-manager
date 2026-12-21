#include "aseba_node_registery.h"
#include "aseba_endpoint.h"
#include "app_token_manager.h"
#include "log.h"
#include "uuid_provider.h"
#include <functional>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <boost/crc.hpp>

namespace mobsya {

aseba_node_registery::aseba_node_registery(boost::asio::execution_context& io_context)
    : boost::asio::detail::service_base<aseba_node_registery>(static_cast<boost::asio::io_context&>(io_context))
    , m_service_uid(boost::asio::use_service<uuid_generator>(io_context).generate()) {
}

void aseba_node_registery::add_node(std::shared_ptr<aseba_node> node) {
    remove_duplicated_node(node);
    auto it = find(node);
    if(it == std::end(m_aseba_nodes)) {
        node_id id = node->uuid();
        if(id.is_nil())
            id = boost::asio::use_service<uuid_generator>(get_io_context()).generate();
        it = m_aseba_nodes.insert({id, node}).first;

        restore_group_affiliation(*node);
        save_group_affiliation(*node);

        m_node_status_changed_signal(node, id, aseba_node::status::connected);
        mLogInfo("Adding node id: {} - Real id: {}", id, node->native_id());
    }
}

void aseba_node_registery::handle_node_uuid_change(const std::shared_ptr<aseba_node>& node) {
    auto it = find(node);
    if(it != std::end(m_aseba_nodes)) {
        m_node_status_changed_signal(node, it->first, aseba_node::status::disconnected);
        m_aseba_nodes.erase(it);
    }
    remove_duplicated_node(node);
    m_aseba_nodes.insert({node->uuid(), node});
    restore_group_affiliation(*node);
    save_group_affiliation(*node);
}

void aseba_node_registery::remove_node(const std::shared_ptr<aseba_node>& node) {
    mLogTrace("Removing node {}", node->friendly_name());
    auto it = find(node);
    if(it == std::end(m_aseba_nodes)) {
        return;
    }
    node_id id = it->first;
    m_aseba_nodes.erase(it);
    m_node_status_changed_signal(node, id, aseba_node::status::disconnected);
}

void aseba_node_registery::remove_duplicated_node(const std::shared_ptr<aseba_node>& node) {
    auto it = m_aseba_nodes.find(node->uuid());
    if(it == m_aseba_nodes.end())
        return;
    auto old = it->second.lock();
    if(old == node)
        return;
    mLogWarn("Removing duplicated node for {}", node->uuid());
    m_aseba_nodes.erase(it);
    if(old) {
        if(auto ep = old->endpoint()) {
            ep->remove_node(node->uuid());
        }
    }
}
void aseba_node_registery::save_group_affiliation(const aseba_node& node) {
    auto group = node.group();
    if(group) {
        m_ghost_groups.insert_or_assign(node.uuid(), last_known_node_group{group});
    }
}

void aseba_node_registery::restore_group_affiliation(const aseba_node& node) {
    auto it = m_ghost_groups.find(node.uuid());
    if(it == std::end(m_ghost_groups))
        return;
    auto ep = node.endpoint();
    if(ep && (ep->group() != it->second.group) && (!ep->group() || !ep->group()->has_state())) {
        it->second.group->attach_to_endpoint(node.endpoint());
    }
    m_ghost_groups.erase(it);
}

void aseba_node_registery::set_node_status(const std::shared_ptr<aseba_node>& node, aseba_node::status status) {
    auto it = find(node);
    if(it != std::end(m_aseba_nodes)) {
        node_id id = it->first;
        mLogInfo("Changing node {} status to {} ", id, aseba_node::status_to_string(status));
        m_node_status_changed_signal(node, id, status);
    }
}

aseba_node_registery::node_map aseba_node_registery::nodes() const {
    return m_aseba_nodes;
}

void aseba_node_registery::set_ws_endpoint(const boost::asio::ip::tcp::endpoint& endpoint) {
    m_ws_endpoint = endpoint;
}

discovery_contact aseba_node_registery::advertisement(boost::asio::ip::tcp::endpoint endpoint, const std::string& hostname) const {
    auto name = fmt::format("Thymio Device Manager on {}", hostname);
    constexpr std::size_t max_label_bytes = 63; // DNS-SD instance label (RFC 6763, section 4.1.1).
    if(name.size() > max_label_bytes) {
        // Distinguish long hostnames that share the same visible prefix.
        boost::crc_32_type crc;
        crc.process_bytes(hostname.data(), hostname.size());
        const auto suffix = fmt::format("-{:08x}", crc.checksum());
        auto end = max_label_bytes - suffix.size();
        // Drop the entire UTF-8 character if the cut falls inside it.
        while((static_cast<unsigned char>(name[end]) & 0xc0) == 0x80)
            --end;
        name.resize(end);
        name += suffix;
    }
    return {std::move(name), "mobsya", "local", 0, endpoint,
            {{"uuid", boost::uuids::to_string(m_service_uid)}, {"ws-port", std::to_string(ws_port())}}};
}

auto aseba_node_registery::find(const std::shared_ptr<aseba_node>& node) const -> node_map::const_iterator {
    for(auto it = std::begin(m_aseba_nodes); it != std::end(m_aseba_nodes); ++it) {
        if(it->second.lock() == node)
            return it;
    }
    return std::end(m_aseba_nodes);
}

auto aseba_node_registery::find_from_native_id(aseba_node::node_id_t id) const -> node_map::const_iterator {
    for(auto it = std::begin(m_aseba_nodes); it != std::end(m_aseba_nodes); ++it) {
        const auto n = it->second.lock();
        if(n && n->native_id() == id)
            return it;
    }
    return std::end(m_aseba_nodes);
}

std::shared_ptr<aseba_node> aseba_node_registery::node_from_id(const aseba_node_registery::node_id& id) const {
    const auto it = m_aseba_nodes.find(id);
    if(it == std::end(m_aseba_nodes))
        return {};
    return it->second.lock();
}

std::shared_ptr<mobsya::group> aseba_node_registery::group_from_id(const node_id& id) const {
    for(auto it = std::begin(m_aseba_nodes); it != std::end(m_aseba_nodes); ++it) {
        const auto n = it->second.lock();
        if(n && (n->uuid() == id || (n->group() && n->group()->uuid() == id)))
            return n->group();
    }
    return {};
}

void aseba_node_registery::register_endpoint(std::shared_ptr<aseba_endpoint> p) {
    auto it = std::find_if(m_endpoints.begin(), m_endpoints.end(),
                           [p](std::weak_ptr<aseba_endpoint> o) { return o.lock() == p; });
    if(it == m_endpoints.end()) {
        m_endpoints.push_back(p);
    }
}

void aseba_node_registery::unregister_expired_endpoints() {
    m_endpoints.erase(std::remove_if(m_endpoints.begin(), m_endpoints.end(), [](auto&& ep) { return ep.expired(); }),
                      m_endpoints.end());
}

void aseba_node_registery::disconnect_all_wireless_endpoints() {
    for(auto w : m_endpoints) {
        const auto ep = w.lock();
        if(ep && ep->is_wireless()) {
            ep->destroy();
        }
    }
}

node_status_monitor::~node_status_monitor() {
    m_connection.disconnect();
}


}  // namespace mobsya
