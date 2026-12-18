#pragma once

#include <Windows.h>

#include <string>
#include <string_view>

namespace craybridge::volume {

struct IdentityResult {
    bool success = false;
    std::string volume_identity;
    DWORD win32_error = ERROR_SUCCESS;
};

// Resolves the containing Windows volume from an internally resolved native
// playlist path. Only the volume GUID is returned; no filesystem path leaves
// the Bridge.
[[nodiscard]] IdentityResult query_volume_identity(
    std::wstring_view native_path) noexcept;

// Resolves a caller-configured absolute Windows directory path. The path is
// used only for volume lookup and is never returned by the API.
[[nodiscard]] IdentityResult query_directory_volume_identity_utf8(
    std::string_view native_path_utf8) noexcept;

} // namespace craybridge::volume
