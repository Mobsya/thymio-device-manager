#include <catch2/catch.hpp>
#include <aseba/thymio-device-manager/log.h>
#include <aseba/thymio-device-manager/node_id.h>
#include <aseba/thymio-device-manager/property.h>
#include <boost/asio/ip/tcp.hpp>
#include <boost/scope/scope_exit.hpp>
#include <fmt/ostream.h>
#include <spdlog/sinks/ostream_sink.h>
#include <sstream>

TEST_CASE("Logging preserves severity, source location, and formatted values", "[logging]") {
    std::ostringstream output;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(output);
    boost::scope::scope_exit restore_logger([previous = mobsya::logger] { mobsya::logger = previous; });
    mobsya::logger = std::make_shared<spdlog::logger>("test", sink);
    mobsya::logger->set_pattern("[%l]|%v");
    mobsya::setLogLevel(spdlog::level::info);

    mLogDebug("filtered");
    CHECK(output.str().empty());

    const mobsya::node_id id = boost::uuids::string_generator{}("7d7fe12a-01cd-4d0a-9d70-7c6ec0b97094");
    const boost::asio::ip::tcp::endpoint endpoint(boost::asio::ip::address_v6::loopback(), 8596);
    const mobsya::property values = mobsya::property::array_t{2, -3};
    mobsya::log(spdlog::level::info, "path/to/sensor.cpp", 42, "{} {} {} {}", id, fmt::streamed(endpoint),
                fmt::streamed(values), "unexpected {");

    const std::string expected = "[info]|          sensor.cpp@L42:\t7d7fe12a-01cd-4d0a-9d70-7c6ec0b97094 "
                                 "[::1]:8596 [2, -3] unexpected {";
    CHECK(output.str().find(expected) == 0);
}
