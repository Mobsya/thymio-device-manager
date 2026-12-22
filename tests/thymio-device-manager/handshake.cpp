#include <catch2/catch.hpp>
#include <aseba/thymio-device-manager/app_endpoint.h>
#include <chrono>
#include <optional>

namespace asio = boost::asio;
namespace fb = mobsya::fb;
using tcp = asio::ip::tcp;

TEST_CASE("Discovery before the client handshake does not block the first reply") {
    asio::io_context io;
    tcp::acceptor listener(io, {asio::ip::address_v4::loopback(), 0});
    tcp::socket client(io);
    client.connect(listener.local_endpoint());
    auto endpoint = std::make_shared<mobsya::application_endpoint<tcp::socket>>(io);
    listener.accept(endpoint->tcp_socket());
    endpoint->set_is_network_local();
    endpoint->start();

    // A transient node comes and goes before the client sends its first frame.
    auto& registry = asio::use_service<mobsya::aseba_node_registery>(io);
    auto node = std::make_shared<mobsya::aseba_node>(io, 1, 5, std::weak_ptr<mobsya::aseba_endpoint>{});
    registry.add_node(node);
    registry.remove_node(node);
    io.poll();

    auto receive = [&] {
        std::optional<mobsya::fb_message_ptr> result;
        mobsya::async_read_flatbuffers_message(client, [&](auto ec, mobsya::fb_message_ptr msg) {
            REQUIRE_FALSE(ec);
            result.emplace(std::move(msg));
        });
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while(!result && io.run_one_until(deadline)) {}
        REQUIRE(result.has_value());
        return std::move(*result);
    };

    flatbuffers::FlatBufferBuilder builder;
    auto request = mobsya::wrap_fb(builder, fb::CreateConnectionHandshake(builder));
    mobsya::async_write_flatbuffer_message(client, request.buffer, [](auto ec) { REQUIRE_FALSE(ec); });
    REQUIRE(receive().message_type() == fb::AnyMessage::ConnectionHandshake);

    auto snapshot = receive();
    auto initial = snapshot.as<fb::NodesChanged>();
    REQUIRE(initial);
    REQUIRE(initial->nodes());
    REQUIRE(initial->nodes()->size() == 0);

    registry.add_node(node);
    auto notification = receive();
    auto update = notification.as<fb::NodesChanged>();
    REQUIRE(update);
    REQUIRE(update->nodes());
    REQUIRE(update->nodes()->size() == 1);
    REQUIRE(update->nodes()->Get(0)->status() == fb::NodeStatus::connected);
    registry.remove_node(node);
    client.close();
    io.run_for(std::chrono::seconds(1));
}
