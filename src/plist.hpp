#pragma once

#include "json.hpp"
#include <string>
#include <string_view>

namespace pb::plist {

// Serialize a json::Value (Object/Array/String/Int/Double/Bool) to an Apple XML plist v1.0 document.
std::string dump_xml(const json::Value& root);

// Parse an Apple XML plist v1.0 document into a json::Value.
bool parse_xml(std::string_view xml, json::Value& out, std::string* error = nullptr);

} // namespace pb::plist
