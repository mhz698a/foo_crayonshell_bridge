#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace craybridge::tools {

enum class ToolId {
    Metaflac,
    MkvExtract,
    MkvPropEdit,
    Mp4Box
};

[[nodiscard]] bool parse_tool_id(
    std::string_view value,
    ToolId& output) noexcept;

[[nodiscard]] std::string_view tool_id_name(ToolId value) noexcept;

struct ToolVerificationResult {
    bool success = false;
    std::string error_code;
    std::string version;
    std::string architecture;
    std::wstring normalized_executable_path;
    std::string diagnostic;
    std::uint32_t exit_code = 0;
    std::uint32_t win32_error = 0;
    bool has_exit_code = false;
    bool output_truncated = false;
};

// Performs a read-only version probe. The executable and its arguments are
// selected internally from ToolId; callers cannot provide a command line.
[[nodiscard]] ToolVerificationResult verify_tool_executable(
    ToolId tool,
    std::wstring_view executable_path) noexcept;

} // namespace craybridge::tools
