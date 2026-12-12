#include "../src/tool_verification_json.h"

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

void test_valid_windows_path() {
    std::wstring path;
    craybridge::api::ToolVerificationJsonError error{};
    const bool parsed = craybridge::api::parse_tool_verification_json(
        R"({"executablePath":"C:\\Tools\\metaflac.exe"})", path, error);
    expect(parsed, "valid executablePath must parse");
    expect(path == L"C:\\Tools\\metaflac.exe",
           "Windows path separators must decode exactly");
    expect(error == craybridge::api::ToolVerificationJsonError::None,
           "successful parse must clear error state");
}

void test_unicode_escapes_decode() {
    std::wstring path;
    craybridge::api::ToolVerificationJsonError error{};
        R"({"executablePath":"C:\\Tools\\M\u0065taFlac.exe"})", path, error);
        R"({"executablePath":"C:\\Tools\\M\\u0065taFlac.exe"})", path, error);
    expect(parsed, "Unicode JSON escape must be accepted");
    expect(path == L"C:\\Tools\\MetaFlac.exe",
           "Unicode escape must decode into the expected Windows path");
}

void test_empty_object_reports_missing_path() {
    std::wstring path;
    craybridge::api::ToolVerificationJsonError error{};
    const bool parsed = craybridge::api::parse_tool_verification_json(
        "{}", path, error);
    expect(!parsed, "empty verification request must fail");
    expect(error == craybridge::api::ToolVerificationJsonError::MissingExecutablePath,
           "empty object must report missing executablePath");
}

void test_extra_fields_are_rejected() {
    std::wstring path;
    craybridge::api::ToolVerificationJsonError error{};
    const bool parsed = craybridge::api::parse_tool_verification_json(
        R"({"executablePath":"C:\\Tools\\metaflac.exe","args":["--help"]})",
        path, error);
    expect(!parsed, "arbitrary command arguments must not be accepted");
    expect(error == craybridge::api::ToolVerificationJsonError::UnsupportedField,
           "extra request property must be rejected as unsupported");
}

void test_invalid_escape_is_rejected() {
    std::wstring path;
    craybridge::api::ToolVerificationJsonError error{};
        R"({"executablePath":"C:\\Tools\\bad\q.exe"})", path, error);
        R"({"executablePath":"C:\\Tools\\bad\\q.exe"})", path, error);
    expect(!parsed, "unknown JSON escape must be rejected");
}


void test_embedded_nul_is_rejected() {
    std::wstring path;
    craybridge::api::ToolVerificationJsonError error{};
    const bool parsed = craybridge::api::parse_tool_verification_json(
        R"({"executablePath":"C:\\Tools\\meta\u0000flac.exe"})", path, error);
    expect(!parsed, "embedded NUL in executable path must be rejected");
    expect(error == craybridge::api::ToolVerificationJsonError::InvalidExecutablePath,
           "embedded NUL must report invalid executable path");
}

} // namespace

int run_tool_verification_json_tests() {
    test_valid_windows_path();
    test_unicode_escapes_decode();
    test_empty_object_reports_missing_path();
    test_extra_fields_are_rejected();
    test_invalid_escape_is_rejected();
    test_embedded_nul_is_rejected();

    if (g_failures != 0) {
        std::cerr << g_failures << " tool verification JSON test(s) failed.\n";
        return 1;
    }

    std::cout << "All tool verification JSON tests passed.\n";
    return 0;
}
