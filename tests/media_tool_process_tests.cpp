#include "../src/media_tool_process.h"

#include <Windows.h>

#include <iostream>
#include <iterator>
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


std::wstring current_executable_path() {
    wchar_t buffer[32768]{};
    const DWORD length = ::GetModuleFileNameW(
        nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    return length > 0 && length < std::size(buffer)
        ? std::wstring(buffer, length)
        : std::wstring{};
}


void test_version_probe_output_is_bounded_and_drained() {
    const auto path = current_executable_path();
    expect(!path.empty(), "test executable path must be available for output cap test");
    if (path.empty()) return;

    expect(::SetEnvironmentVariableW(
               L"CRAYONSHELL_TEST_VERSION_OUTPUT_BYTES", L"80000") != FALSE,
           "large child output fixture must be configured");
    const auto result = craybridge::tools::verify_tool_executable(
        craybridge::tools::ToolId::Metaflac, path);
    ::SetEnvironmentVariableW(L"CRAYONSHELL_TEST_VERSION_OUTPUT_BYTES", nullptr);

    expect(result.success,
           "large but valid version output must still verify successfully");
    expect(result.version == "1.2.3",
           "version must be parsed from the beginning of bounded output");
    expect(result.output_truncated,
           "output beyond the 64 KiB capture limit must be reported as truncated");
}

void test_version_probe_times_out_and_terminates_child() {
    const auto path = current_executable_path();
    expect(!path.empty(), "test executable path must be available for timeout test");
    if (path.empty()) return;

    expect(::SetEnvironmentVariableW(
               L"CRAYONSHELL_TEST_VERSION_DELAY_MS", L"9000") != FALSE,
           "slow child fixture must be configured");
    const auto result = craybridge::tools::verify_tool_executable(
        craybridge::tools::ToolId::Metaflac, path);
    ::SetEnvironmentVariableW(L"CRAYONSHELL_TEST_VERSION_DELAY_MS", nullptr);

    expect(!result.success,
           "version probe exceeding eight seconds must fail");
    expect(result.error_code == "TOOL_VERSION_TIMEOUT",
           "slow version probe must report its stable timeout code");
    expect(result.has_exit_code && result.exit_code == ERROR_TIMEOUT,
           "timed-out child process must report the timeout exit marker");
}

void test_version_probe_launches_and_validates_identity() {
    const auto path = current_executable_path();
    expect(!path.empty(), "test executable path must be resolvable");
    if (path.empty()) return;

    const auto valid = craybridge::tools::verify_tool_executable(
        craybridge::tools::ToolId::Metaflac, path);
    expect(valid.success, "version probe fixture must verify successfully");
    expect(valid.version == "1.2.3",
           "version parser must retain the executable's reported version");
    expect(valid.has_exit_code && valid.exit_code == 0,
           "successful version probe must report child exit code zero");
    expect(valid.architecture == "x86" || valid.architecture == "x64",
           "verification must report the executable PE architecture");

    const auto wrong_identity = craybridge::tools::verify_tool_executable(
        craybridge::tools::ToolId::MkvExtract, path);
    expect(!wrong_identity.success,
           "a valid executable with another tool identity must be rejected");
    expect(wrong_identity.error_code == "TOOL_IDENTITY_MISMATCH",
           "wrong tool identity must return a stable error");
}

} // namespace

int run_media_tool_process_tests() {
    test_tool_allowlist();
    test_tool_id_names_are_stable();
    test_version_probe_launches_and_validates_identity();
    test_version_probe_output_is_bounded_and_drained();
    test_version_probe_times_out_and_terminates_child();
    test_relative_path_is_rejected_before_process_start();

    if (g_failures != 0) {
        std::cerr << g_failures << " media tool process test(s) failed.\n";
        return 1;
    }

    std::cout << "All media tool process tests passed.\n";
    return 0;
}
