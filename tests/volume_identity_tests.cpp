#include "../src/volume_identity.h"

#include <Windows.h>

#include <array>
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

bool create_temp_file(std::array<wchar_t, MAX_PATH>& file_path) {
    std::array<wchar_t, MAX_PATH> temp_path{};
    const DWORD length = ::GetTempPathW(
        static_cast<DWORD>(temp_path.size()), temp_path.data());
    if (length == 0 || length >= static_cast<DWORD>(temp_path.size())) {
        expect(false, "GetTempPathW must return a usable path");
        return false;
    }
    if (::GetTempFileNameW(temp_path.data(), L"csi", 0, file_path.data()) == 0) {
        expect(false, "GetTempFileNameW must create a temporary file");
        return false;
    }
    return true;
}

void test_empty_path_is_rejected() {
    const auto result = craybridge::volume::query_volume_identity(L"");
    expect(!result.success, "empty path must not produce a volume identity");
    expect(result.win32_error == ERROR_INVALID_NAME,
           "empty path must report ERROR_INVALID_NAME");
    expect(result.volume_identity.empty(),
           "failed volume query must not return an identity");
}

void test_existing_directory_accepts_utf8_path() {
    std::array<wchar_t, MAX_PATH> path{};
    const DWORD length = ::GetTempPathW(
        static_cast<DWORD>(path.size()), path.data());
    if (length == 0 || length >= static_cast<DWORD>(path.size())) {
        expect(false, "GetTempPathW must return an existing directory");
        return;
    }

    const int required = ::WideCharToMultiByte(
        CP_UTF8, 0, path.data(), -1, nullptr, 0, nullptr, nullptr);
    if (required <= 1) {
        expect(false, "WideCharToMultiByte must encode the temporary directory");
        return;
    }
    std::string utf8_path(static_cast<std::size_t>(required), '\\0');
    if (::WideCharToMultiByte(
            CP_UTF8, 0, path.data(), -1,
            utf8_path.data(), required, nullptr, nullptr) != required) {
        expect(false, "WideCharToMultiByte must encode the complete temporary directory");
        return;
    }
    utf8_path.pop_back();

    const auto result =
        craybridge::volume::query_directory_volume_identity_utf8(utf8_path);
    expect(result.success, "existing UTF-8 directory must expose a volume GUID");
    expect(result.volume_identity.size() == 36,
           "directory volume query must return a canonical GUID");
}

void test_existing_file_returns_stable_volume_guid() {
    std::array<wchar_t, MAX_PATH> path{};
    if (!create_temp_file(path)) return;

    const auto first = craybridge::volume::query_volume_identity(path.data());
    const auto second = craybridge::volume::query_volume_identity(path.data());

    expect(first.success, "local temporary file must expose a volume GUID");
    expect(first.win32_error == ERROR_SUCCESS,
           "successful volume query must report ERROR_SUCCESS");
    expect(first.volume_identity.size() == 36,
           "successful volume query must return a canonical GUID");
    expect(first.volume_identity == second.volume_identity,
           "the same file must produce a stable volume identity");
    expect(first.volume_identity.find_first_not_of("0123456789abcdef-") == std::string::npos,
           "volume identity must contain only GUID hexadecimal characters");

    ::DeleteFileW(path.data());
}

} // namespace

int run_volume_identity_tests() {
    test_empty_path_is_rejected();
    test_existing_directory_accepts_utf8_path();
    test_existing_file_returns_stable_volume_guid();

    if (g_failures != 0) {
        std::cerr << g_failures << " volume identity test(s) failed.\n";
        return 1;
    }

    std::cout << "All volume identity tests passed.\n";
    return 0;
}
