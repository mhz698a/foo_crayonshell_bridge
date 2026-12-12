#pragma once

#include <string>
#include <string_view>

namespace craybridge::api {

enum class ToolVerificationJsonError {
    None,
    InvalidJson,
    MissingExecutablePath,
    InvalidExecutablePath,
    UnsupportedField
};

[[nodiscard]] bool parse_tool_verification_json(
    std::string_view json,
    std::wstring& executable_path,
    ToolVerificationJsonError& error) noexcept;

} // namespace craybridge::api
