#pragma once
#include "property.h"
#include <expected>
#include <flatbuffers/flexbuffers.h>
#include "error.h"

namespace mobsya {
void property_to_flexbuffer(const property& p, flexbuffers::Builder& b);
std::expected<property, error_code> flexbuffer_to_property(const flexbuffers::Reference& r);

}  // namespace mobsya