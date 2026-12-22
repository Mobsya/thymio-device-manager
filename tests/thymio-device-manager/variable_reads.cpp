#include <catch2/catch.hpp>
#include <aseba/thymio-device-manager/aseba_endpoint.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <numeric>
#include <utility>

namespace {
using namespace std::chrono_literals;
using tcp = boost::asio::ip::tcp;

// Exchange Aseba messages with the real TDM endpoint over loopback. The peer only stores data.
struct variable_read_peer {
    boost::asio::io_context io;
    tcp::socket socket{io};
    mobsya::aseba_endpoint::pointer endpoint = mobsya::aseba_endpoint::create_for_tcp(io);
    std::vector<Aseba::GetVariables> reads;

    variable_read_peer() {
        tcp::acceptor listener(io, {boost::asio::ip::address_v4::loopback(), 0});
        socket.connect(listener.local_endpoint());
        listener.accept(endpoint->tcp());
        endpoint->read_aseba_message();
        receive();
    }

    ~variable_read_peer() {
        boost::system::error_code ignored;
        socket.close(ignored);
        endpoint->tcp().close(ignored);
        io.poll();
    }

    void receive() {
        mobsya::async_read_aseba_message(socket, [this](auto ec, auto message) {
            if(ec)
                return;
            if(auto read = std::dynamic_pointer_cast<Aseba::GetVariables>(message))
                reads.push_back(*read);
            receive();
        });
    }

    template<typename Predicate>
    void wait_for(Predicate ready) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while(!ready()) {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            REQUIRE(io.run_one_until(deadline) > 0);
        }
    }

    void send(const Aseba::Message& message) {
        Aseba::Message::SerializationBuffer payload;
        message.serializeSpecific(payload);
        const boost::endian::little_uint16_t header[] = {
            static_cast<uint16_t>(payload.rawData.size()), 1, message.type};
        boost::asio::write(socket, std::array<boost::asio::const_buffer, 2>{
            boost::asio::buffer(header), boost::asio::buffer(payload.rawData)});
    }

    std::vector<Aseba::GetVariables> expect_reads(unsigned start, unsigned length) {
        wait_for([&] {
            unsigned total = 0;
            for(const auto& read : reads)
                total += read.length;
            return total >= length;
        });
        auto ordered = reads;
        std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.start < b.start; });
        unsigned next = start;
        for(const auto& read : ordered) {
            REQUIRE(read.dest == 1);
            REQUIRE(read.start == next);
            REQUIRE(read.length > 0);
            REQUIRE(read.length <= 256);
            next += read.length;
        }
        REQUIRE(next == start + length);
        return std::exchange(reads, {});
    }
};

TEST_CASE("Scratchpads match a node by ID before using the first free slot") {
    variable_read_peer peer;
    Aseba::Description description;
    description.name = L"test node";
    description.protocolVersion = 5;
    peer.send(description);
    peer.wait_for([&] { return !peer.endpoint->nodes().empty(); });

    const auto node = peer.endpoint->nodes().front();
    const auto group = peer.endpoint->group();
    const auto language = mobsya::fb::ProgrammingLanguage::Aesl;
    REQUIRE_FALSE(group->load_code(R"(<network><node name="other">a</node>
                                      <node name="target" nodeId="1">b</node></network>)", language));
    REQUIRE(group->scratchpads().size() == 2);
    CHECK(group->scratchpads()[0].nodeid.is_nil());
    CHECK(group->scratchpads()[1].nodeid == node->uuid());

    REQUIRE_FALSE(group->load_code(R"(<network><node name="other">a</node></network>)", language));
    REQUIRE(group->scratchpads().size() == 1);
    CHECK(group->scratchpads()[0].nodeid == node->uuid());
}

TEST_CASE("Firmware and polling reads cover large arrays within the declared variable memory") {
    variable_read_peer peer;
    Aseba::Description description;
    description.name = L"test node";
    description.protocolVersion = 5;
    description.variablesSize = 773;
    description.namedVariables = {{L"prefix", 1}, {L"_fwversion", 257}, {L"samples", 513},
                                  {L"tail", 4}, {L"outside", 1}};
    peer.send(description);
    for(const auto& variable : description.namedVariables) {
        Aseba::NamedVariableDescription field;
        field.name = variable.name;
        field.size = variable.size;
        peer.send(field);
    }

    peer.expect_reads(1, 257);  // Initial firmware lookup starts after the prefix.
    const auto node = peer.endpoint->nodes().at(0);
    unsigned replies_received = 0;
    boost::signals2::scoped_connection watcher = node->connect_to_variables_changes(
        [&](const auto&, const auto&, auto) { ++replies_received; });
    const auto reads = peer.expect_reads(0, description.variablesSize);
    for(const auto& read : reads) {
        Aseba::Variables reply;
        reply.start = read.start;
        reply.variables.resize(read.length);
        std::iota(reply.variables.begin(), reply.variables.end(), read.start);
        peer.send(reply);
    }

    peer.wait_for([&] { return replies_received == reads.size(); });
    const auto variables = node->variables();
    const auto& tail = variables.at("tail");
    REQUIRE(tail.size() == 2);
    REQUIRE(tail[1] == 772);
    const auto& samples = variables.at("samples");
    REQUIRE(samples.size() == 513);
    for(unsigned i = 0; i < samples.size(); ++i)
        REQUIRE(samples[i] == static_cast<int>(258 + i));
}
}  // namespace
