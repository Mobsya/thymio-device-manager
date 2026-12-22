#include <aseba/flatbuffers/fb_message_ptr.h>
#include <aseba/thymio-device-manager/tdm.h>
#include <boost/asio.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/websocket.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace fb = mobsya::fb;
namespace asio = boost::asio;
namespace websocket = boost::beast::websocket;
using tcp = asio::ip::tcp;
using ws_stream = websocket::stream<tcp::socket>;
using bytes = std::vector<uint8_t>;
using boost::system::error_code;
using mobsya::fb_message_ptr;
constexpr auto limit = mobsya::tdm::maxAppEndPointMessageSize;

void connect(tcp::socket& socket, unsigned short port, const std::string& host) {
    socket.connect({asio::ip::make_address(host), port});
}

void connect(ws_stream& socket, unsigned short port, const std::string& host) {
    connect(socket.next_layer(), port, host);
    socket.handshake((host.find(':') == std::string::npos ? host : "[" + host + "]") + ":" + std::to_string(port), "/");
    socket.binary(true);
}

void send_frame(tcp::socket& socket, const bytes& frame) {
    uint32_t size = flatbuffers::EndianScalar(static_cast<uint32_t>(frame.size()));
    asio::write(socket, asio::buffer(&size, sizeof(size)));
    // An oversized length alone must be rejected without waiting for the body.
    if(frame.size() <= limit)
        asio::write(socket, asio::buffer(frame));
}

void send_frame(ws_stream& socket, const bytes& frame) {
    if(frame.size() >= limit) {
        socket.write_some(false, asio::buffer(frame.data(), limit / 2));
        socket.write_some(true, asio::buffer(frame.data() + limit / 2, frame.size() - limit / 2));
    } else {
        socket.write(asio::buffer(frame));
    }
}

bytes receive(tcp::socket& socket, error_code& ec) {
    uint32_t size;
    asio::read(socket, asio::buffer(&size, sizeof(size)), ec);
    if(ec) return {};
    size = flatbuffers::EndianScalar(size);
    if(size > limit) throw std::runtime_error("Oversized response");
    bytes data(size);
    asio::read(socket, asio::buffer(data), ec);
    return data;
}

bytes receive(ws_stream& socket, error_code& ec) {
    boost::beast::flat_buffer buffer;
    socket.read(buffer, ec);
    return {asio::buffers_begin(buffer.data()), asio::buffers_end(buffer.data())};
}

template<class Stream>
fb_message_ptr receive_reply(Stream& socket, error_code& ec) {
    // A robot can appear or disconnect while the probe is waiting for a reply or EOF.
    for(;;) {
        auto frame = receive(socket, ec);
        if(ec) return {};
        auto message = fb_message_ptr::verify(std::move(frame));
        if(!message) throw std::runtime_error("Invalid response");
        if(message.message_type() != fb::AnyMessage::NodesChanged && message.message_type() != fb::AnyMessage::Ping)
            return message;
    }
}

bytes fixture(const std::filesystem::path& dir, const char* filename) {
    std::ifstream stream(dir / filename, std::ios::binary);
    if(!stream) throw std::runtime_error(std::string("Missing fixture: ") + filename);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

bytes event_frame(const bytes& value) {
    flatbuffers::FlatBufferBuilder builder;
    const bytes unknown_id(16, 0);
    auto node = fb::CreateNodeIdDirect(builder, &unknown_id);
    std::vector<flatbuffers::Offset<fb::NamedValue>> events{
        fb::CreateNamedValueDirect(builder, "tick", &value)};
    auto send = fb::CreateSendEventsDirect(builder, 42, node, &events);
    fb::FinishMessageBuffer(builder, fb::CreateMessage(builder, fb::AnyMessage::SendEvents, send.Union()));
    return {builder.GetBufferPointer(), builder.GetBufferPointer() + builder.GetSize()};
}

void check_legacy_values(const std::filesystem::path& dir) {
    auto variables = fb_message_ptr::verify(fixture(dir, "variables.bin"));
    auto req = variables ? variables.as<fb::SetVariables>() : nullptr;
    if(!req || req->request_id() != 41 || !req->vars() || req->vars()->size() != 1)
        throw std::runtime_error("Invalid legacy SetVariables");
    auto var = req->vars()->Get(0);
    auto values = var->value_flexbuffer_root().AsVector();
    if(var->name()->str() != "motor" || values.size() != 2 || values[0].AsInt64() != -12 || values[1].AsInt64() != 34)
        throw std::runtime_error("Legacy variable changed");

    auto events = fb_message_ptr::verify(fixture(dir, "events.bin"));
    auto event_req = events ? events.as<fb::SendEvents>() : nullptr;
    if(!event_req || event_req->request_id() != 42 || !event_req->events() || event_req->events()->size() != 1)
        throw std::runtime_error("Invalid legacy SendEvents");
    auto event = event_req->events()->Get(0);
    if(event->name()->str() != "tick" || event->value_flexbuffer_root().AsInt64() != 7)
        throw std::runtime_error("Legacy event changed");
}

template<class Stream>
void handshake(Stream& socket, const bytes& request, bool discovery = false) {
    send_frame(socket, request);
    for(auto type : {fb::AnyMessage::ConnectionHandshake, fb::AnyMessage::NodesChanged}) {
        error_code ec;
        fb_message_ptr message = fb_message_ptr::verify(receive(socket, ec));
        if(ec) throw boost::system::system_error(ec);
        if(!message || message.message_type() != type) throw std::runtime_error("Unexpected handshake response");
        if(type == fb::AnyMessage::ConnectionHandshake) {
            auto hs = message.as<fb::ConnectionHandshake>();
            if(hs->protocolVersion() != 1 || (!discovery && !hs->localhostPeer()) || hs->maxMessageSize() != limit)
                throw std::runtime_error("Incompatible handshake");
            if (discovery) {
                boost::uuids::uuid uuid{};
                const auto* id = hs->uuid() ? hs->uuid()->id() : nullptr;
                if (!id || id->size() != uuid.size()) throw std::runtime_error("Missing manager UUID");
                std::copy(id->begin(), id->end(), uuid.begin());
                std::cout << uuid << ' ' << hs->ws_port() << '\n';
            }
        }
    }
}

template<class Stream>
void probe(unsigned short port, const std::filesystem::path& dir, const std::string& host, bool discovery) {
    asio::io_context ctx;
    flatbuffers::FlatBufferBuilder builder;
    fb::FinishMessageBuffer(builder, fb::CreateMessage(builder, fb::AnyMessage::ConnectionHandshake,
                                                       fb::CreateConnectionHandshake(builder).Union()));
    bytes request(builder.GetBufferPointer(), builder.GetBufferPointer() + builder.GetSize());
    if(!dir.empty()) {
        check_legacy_values(dir);
        request = fixture(dir, "handshake.bin");
    }
    auto check_session = [&](const bytes& frame) {
        Stream socket(ctx);
        connect(socket, port, host);
        handshake(socket, frame, discovery);
        if constexpr(std::is_same_v<Stream, ws_stream>)
            socket.close(websocket::close_code::normal);
    };
    check_session(request);
    if(dir.empty()) return;

    auto at_limit = request;
    at_limit.resize(limit);
    check_session(at_limit);

    auto expect_disconnect = [&](const bytes& frame, const char* description) {
        Stream socket(ctx);
        connect(socket, port, host);
        handshake(socket, request);
        send_frame(socket, frame);
        error_code ec;
        if(receive_reply(socket, ec))
            throw std::runtime_error(std::string("Unexpected reply for ") + description);
        // Winsock can report WSAECONNABORTED when the peer rejects an oversized WebSocket message.
        if(ec != asio::error::eof && ec != asio::error::connection_reset &&
           ec != asio::error::connection_aborted && ec != asio::error::not_connected &&
           ec != websocket::error::closed)
            throw std::runtime_error(std::string("Expected disconnect for ") + description + ": " + ec.message());
        check_session(request);
    };
    expect_disconnect({}, "empty message");
    expect_disconnect(bytes(request.begin(), request.begin() + 3), "truncated message");
    expect_disconnect(bytes(limit + 1), "oversized message");

    builder.Clear();
    fb::FinishMessageBuffer(builder, fb::CreateMessage(builder, fb::AnyMessage::Ping));
    expect_disconnect(bytes(builder.GetBufferPointer(), builder.GetBufferPointer() + builder.GetSize()), "missing union payload");

    expect_disconnect(event_frame({0}), "truncated FlexBuffer");

    flexbuffers::Builder flex;
    const auto map = flex.StartMap();
    const auto key = flex.Key("x");
    flex.Int(7);
    flex.EndMap(map);
    flex.Finish();

    Stream peer(ctx);
    connect(peer, port, host);
    handshake(peer, request);
    auto malformed = flex.GetBuffer();
    malformed.at(key + 1) = 'y';  // Replace the key terminator, the only zero in this FlexBuffer.
    expect_disconnect(event_frame(malformed), "unterminated FlexBuffer key");

    // The other session should still reach event dispatch with the valid map.
    send_frame(peer, event_frame(flex.GetBuffer()));
    error_code ec;
    fb_message_ptr reply = receive_reply(peer, ec);
    if(ec) throw boost::system::system_error(ec);
    auto error = reply ? reply.as<fb::Error>() : nullptr;
    if(!error || error->request_id() != 42 || error->error() != fb::ErrorType::unknown_node)
        throw std::runtime_error("Expected unknown node response for valid FlexBuffer key");
    if constexpr(std::is_same_v<Stream, ws_stream>)
        peer.close(websocket::close_code::normal);
}

int main(int argc, char** argv) {
    try {
        bool discovery = argc == 5 && std::string(argv[3]) == "--discover";
        if(argc < 2 || (argc > 4 && !discovery))
            throw std::runtime_error("Usage: protocol-probe tcp|websocket [port [fixture-dir | --discover address]]");
        bool ws = std::string(argv[1]) == "websocket";
        auto port = static_cast<unsigned short>(argc >= 3 ? std::stoi(argv[2]) : (ws ? 8597 : 8596));
        std::filesystem::path dir = argc == 4 ? argv[3] : "";
        std::string host = discovery ? argv[4] : "127.0.0.1";
        if(ws) probe<ws_stream>(port, dir, host, discovery);
        else probe<tcp::socket>(port, dir, host, discovery);
        return 0;
    } catch(const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
