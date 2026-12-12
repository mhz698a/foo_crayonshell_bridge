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

struct FlacCuesheetExportResult {
    bool success = false;
    std::string cuesheet;
    std::string error_code;
    std::string diagnostic;
    std::uint32_t exit_code = 0;
    std::uint32_t win32_error = 0;
    bool has_exit_code = false;
    bool output_truncated = false;
};

struct FlacCuesheetImportResult {
    bool success = false;
    std::string error_code;
    std::string diagnostic;
    std::uint32_t exit_code = 0;
    std::uint32_t win32_error = 0;
    bool has_exit_code = false;
};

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

// Exports only the embedded FLAC CUESHEET. The selected playlist path is
// resolved by foobar2000 before this function is called; this typed adapter
// owns the metaflac arguments and never accepts a client-supplied command line.
[[nodiscard]] FlacCuesheetExportResult export_flac_cuesheet(
    std::wstring_view verified_metaflac_path,
    std::wstring_view playlist_resolved_flac_path) noexcept;

// Imports a validated CD-DA CUESHEET into a same-volume temporary FLAC copy.
// The command is fixed and explicitly disables automatic CUESHEET seekpoint
// insertion so an edit cannot silently rewrite the existing SEEKTABLE.
[[nodiscard]] FlacCuesheetImportResult import_flac_cuesheet_to_temporary_file(
    std::wstring_view verified_metaflac_path,
    std::wstring_view temporary_flac_path,
    std::wstring_view temporary_cuesheet_path,
    bool replace_existing_cuesheet) noexcept;

} // namespace craybridge::tools
