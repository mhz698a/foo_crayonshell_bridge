#pragma once

#include <string>
#include <string_view>

namespace craybridge::api {

enum class FlacCuesheetUpdateJsonError {
    None,
    InvalidJson,
    MissingCuesheetText,
    InvalidCuesheetText,
    UnsupportedField
};

[[nodiscard]] bool parse_flac_cuesheet_update_json(
    std::string_view json,
    std::string& cuesheet_text,
    FlacCuesheetUpdateJsonError& error) noexcept;

} // namespace craybridge::api
