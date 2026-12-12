#include "../src/media_tool_process.h"

#include <iostream>
#include <string>

namespace {

int g_failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        ++g_failures;
        std::cerr << "FAILED: " << message << '\n';
    }
}

void test_tool_allowlist() {
    using craybridge::tools::ToolId;
    ToolId id = ToolId::Metaflac;

    expect(craybridge::tools::parse_tool_id("metaflac", id) &&
               id == ToolId::Metaflac,
           "metaflac ID must be recognized");
    expect(craybridge::tools::parse_tool_id("mkvextract", id) &&
               id == ToolId::MkvExtract,
           "mkvextract ID must be recognized");
    expect(craybridge::tools::parse_tool_id("mkvpropedit", id) &&
               id == ToolId::MkvPropEdit,
           "mkvpropedit ID must be recognized");
    expect(craybridge::tools::parse_tool_id("mp4box", id) &&
               id == ToolId::Mp4Box,
           "mp4box ID must be recognized");
    expect(!craybridge::tools::parse_tool_id("powershell", id),
           "unlisted executable IDs must be rejected");
    expect(!craybridge::tools::parse_tool_id("../metaflac", id),
           "path traversal must not be accepted as a tool ID");
}

void test_tool_id_names_are_stable() {
    using craybridge::tools::ToolId;
    expect(craybridge::tools::tool_id_name(ToolId::Metaflac) == "metaflac",
           "metaflac ID must serialize consistently");
    expect(craybridge::tools::tool_id_name(ToolId::MkvExtract) == "mkvextract",
           "mkvextract ID must serialize consistently");
    expect(craybridge::tools::tool_id_name(ToolId::MkvPropEdit) == "mkvpropedit",
           "mkvpropedit ID must serialize consistently");
    expect(craybridge::tools::tool_id_name(ToolId::Mp4Box) == "mp4box",
           "mp4box ID must serialize consistently");
}

void test_relative_path_is_rejected_before_process_start() {
    const auto result = craybridge::tools::verify_tool_executable(
        craybridge::tools::ToolId::Metaflac,
        L"metaflac.exe");
    expect(!result.success, "relative executable path must fail verification");
    expect(result.error_code == "TOOL_PATH_INVALID",
           "relative path must return stable validation error");
    expect(!result.has_exit_code,
           "path validation failure must not create a child process");
}

} // namespace

int run_media_tool_process_tests() {
    test_tool_allowlist();
    test_tool_id_names_are_stable();
    test_relative_path_is_rejected_before_process_start();

    if (g_failures != 0) {
        std::cerr << g_failures << " media tool process test(s) failed.\n";
        return 1;
    }

    std::cout << "All media tool process tests passed.\n";
    return 0;
}
