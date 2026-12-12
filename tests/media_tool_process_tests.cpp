#include "../src/media_tool_process.h"

#include <Windows.h>

#include <iostream>
#include <iterator>
#include <string>

namespace {

std::wstring current_executable_path();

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



std::wstring create_temp_fixture_file(std::wstring_view extension) {
    wchar_t directory[MAX_PATH]{};
    wchar_t temporary[MAX_PATH]{};
    const DWORD length = ::GetTempPathW(
        static_cast<DWORD>(std::size(directory)), directory);
    if (length == 0 || length >= std::size(directory)) return {};
    if (::GetTempFileNameW(directory, L"csh", 0, temporary) == 0) return {};

    ::DeleteFileW(temporary);
    std::wstring path(temporary);
    const auto dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return {};
    path.replace(dot, std::wstring::npos, extension);

    HANDLE file = ::CreateFileW(
        path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    constexpr char fixture[] = "FLAC CUESHEET import fixture";
    DWORD written = 0;
    const bool ok = ::WriteFile(file, fixture, sizeof(fixture) - 1, &written, nullptr)
        && written == sizeof(fixture) - 1;
    ::CloseHandle(file);
    if (!ok) {
        ::DeleteFileW(path.c_str());
        return {};
    }
    return path;
}

void test_flac_cuesheet_export_uses_typed_adapter() {
    const auto executable = current_executable_path();
    expect(!executable.empty(),
           "test executable path must be available for FLAC CUESHEET export");
    if (executable.empty()) return;

    const auto exported = craybridge::tools::export_flac_cuesheet(
        executable, L"C:\\Music\\fixture.flac");
    expect(exported.success,
           "typed metaflac export must accept the verified process fixture");
    expect(exported.has_exit_code && exported.exit_code == 0,
           "successful FLAC CUESHEET export must report exit code zero");
    expect(exported.cuesheet.find("TRACK 01 AUDIO") != std::string::npos,
           "export result must contain the CUESHEET track structure");
    expect(exported.cuesheet.find("INDEX 01 00:00:00") != std::string::npos,
           "export result must preserve the CUESHEET index text");

    const auto mixed_case_extension = craybridge::tools::export_flac_cuesheet(
        executable, L"C:\\Music\\fixture.FlAc");
    expect(mixed_case_extension.success,
           "FLAC extension matching must be case-insensitive");

    const auto wrong_format = craybridge::tools::export_flac_cuesheet(
        executable, L"C:\\Music\\fixture.mp3");
    expect(!wrong_format.success &&
               wrong_format.error_code == "UNSUPPORTED_MEDIA_TYPE",
           "typed CUESHEET export must reject non-FLAC playlist paths");

    const auto relative = craybridge::tools::export_flac_cuesheet(
        executable, L"fixture.flac");
    expect(!relative.success &&
               relative.error_code == "FLAC_CUESHEET_PATH_INVALID",
           "typed CUESHEET export must reject non-absolute playlist paths");
}

void test_flac_cuesheet_export_rejects_output_over_limit() {
    const auto executable = current_executable_path();
    expect(!executable.empty(),
           "test executable path must be available for FLAC output limit test");
    if (executable.empty()) return;

    expect(::SetEnvironmentVariableW(
               L"CRAYONSHELL_TEST_FLAC_CUESHEET_OUTPUT_BYTES", L"20000") != FALSE,
           "oversized CUESHEET fixture output must be configured");
    const auto result = craybridge::tools::export_flac_cuesheet(
        executable, L"C:\\Music\\fixture.flac");
    ::SetEnvironmentVariableW(
        L"CRAYONSHELL_TEST_FLAC_CUESHEET_OUTPUT_BYTES", nullptr);

    expect(!result.success,
           "oversized CUESHEET export must fail closed");
    expect(result.error_code == "FLAC_CUESHEET_TOO_LARGE",
           "oversized CUESHEET export must report the bounded output error");
    expect(result.output_truncated,
           "oversized CUESHEET export must record that output was truncated");
    expect(result.cuesheet.empty(),
           "partial CUESHEET output must never be returned as a valid document");
}


void test_flac_cuesheet_import_uses_fixed_safe_arguments() {
    const auto executable = current_executable_path();
    const auto temporary_flac = create_temp_fixture_file(L".flac");
    const auto temporary_cue = create_temp_fixture_file(L".cue");
    expect(!executable.empty(), "test executable path must be available for FLAC import");
    expect(!temporary_flac.empty() && !temporary_cue.empty(),
           "temporary FLAC and CUE input files must be created");
    if (executable.empty() || temporary_flac.empty() || temporary_cue.empty()) {
        if (!temporary_flac.empty()) ::DeleteFileW(temporary_flac.c_str());
        if (!temporary_cue.empty()) ::DeleteFileW(temporary_cue.c_str());
        return;
    }

    const auto imported =
        craybridge::tools::import_flac_cuesheet_to_temporary_file(
            executable, temporary_flac, temporary_cue, false);
    expect(imported.success,
           "the typed import adapter must pass the fixed preservative arguments");
    expect(imported.has_exit_code && imported.exit_code == 0,
           "successful CUESHEET import must expose exit code zero");

    const auto replaced =
        craybridge::tools::import_flac_cuesheet_to_temporary_file(
            executable, temporary_flac, temporary_cue, true);
    expect(replaced.success,
           "the typed adapter must remove an existing CUESHEET before import");
    expect(replaced.has_exit_code && replaced.exit_code == 0,
           "successful CUESHEET replacement must report exit code zero");

    const auto invalid = craybridge::tools::import_flac_cuesheet_to_temporary_file(
        executable, temporary_flac, L"relative.cue", false);
    expect(!invalid.success &&
               invalid.error_code == "FLAC_CUESHEET_IMPORT_PATH_INVALID",
           "relative CUE paths must be rejected before process launch");

    ::DeleteFileW(temporary_flac.c_str());
    ::DeleteFileW(temporary_cue.c_str());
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
    test_flac_cuesheet_export_uses_typed_adapter();
    test_flac_cuesheet_export_rejects_output_over_limit();
    test_flac_cuesheet_import_uses_fixed_safe_arguments();
    test_relative_path_is_rejected_before_process_start();

    if (g_failures != 0) {
        std::cerr << g_failures << " media tool process test(s) failed.\n";
        return 1;
    }

    std::cout << "All media tool process tests passed.\n";
    return 0;
}
