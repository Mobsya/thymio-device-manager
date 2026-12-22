#include <catch2/catch.hpp>
#include <aseba/thymio-device-manager/aseba_property.h>

TEST_CASE("Aseba variable conversion preserves values and reports incompatible properties") {
    const std::vector<int16_t> values{-32768, 0, 32767};
    const auto property = mobsya::property::list_from_range(values);
    const auto converted = mobsya::to_aseba_variable(property, 3);
    REQUIRE(converted);
    CHECK(*converted == values);

    const auto too_large = mobsya::to_aseba_variable(32768, 1);
    REQUIRE_FALSE(too_large);
    CHECK(too_large.error() == mobsya::make_error_code(mobsya::error_code::incompatible_variable_type));
}
