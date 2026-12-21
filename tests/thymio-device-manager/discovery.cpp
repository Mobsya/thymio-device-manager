#include <catch2/catch.hpp>
#include <aseba/thymio-device-manager/aseba_node_registery.h>

TEST_CASE("Manager advertisements fit in one DNS-SD instance label") {
    boost::asio::io_context io;
    auto& registry = boost::asio::use_service<mobsya::aseba_node_registery>(io);
    const auto name = [&](const std::string& hostname) {
        return registry.advertisement({}, hostname).name;
    };

    const std::string prefix = "Thymio Device Manager on ";
    const std::string exact_fit(63 - prefix.size(), 'a');
    REQUIRE(name("robot.local") == prefix + "robot.local");
    REQUIRE(name(exact_fit) == prefix + exact_fit);

    const std::string runner = "sat12-jr307-b0475fc3-2342-46ba-917f-b979c74a6ec0-2A52B8DF22AD.local";
    REQUIRE(name(runner) == prefix + "sat12-jr307-b0475fc3-2342-46b-cb8dbbd5");
    REQUIRE(name(runner + "2") != name(runner));

    const std::string stem(28, 'a');
    REQUIRE(name(stem + u8"\u00e9" + std::string(12, 'b')) == prefix + stem + "-eacb6bea");
}
