#pragma once

#include <nlohmann/json.hpp>

#include <string_view>

namespace fulcrum::broker {

// Parses JSON with every number kept as its original text, as a JSON
// string. A plain parse turns 451.33 into a double, which can't hold it
// exactly; here it stays "451.33" and goes through decimal::parse_price.
// Integers are kept as their digits too, so every number is handled the
// same way. Throws std::invalid_argument for malformed input.
nlohmann::json parse_json_exact(std::string_view text);

} // namespace fulcrum::broker
