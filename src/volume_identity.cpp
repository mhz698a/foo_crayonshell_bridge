#include "volume_identity.h"

#include <array>
#include <string>

namespace craybridge::volume {

IdentityResult query_volume_identity(std::wstring_view native_path) noexcept {
    IdentityResult result{};
    if (native_path.empty()) {
        result.win32_error = ERROR_INVALID_NAME;
        return result;
    }

    try {
        const std::wstring path(native_path);
        std::array<wchar_t, MAX_PATH> volume_root{};
        if (!::GetVolumePathNameW(
                path.c_str(), volume_root.data(),
                static_cast<DWORD>(volume_root.size()))) {
            result.win32_error = ::GetLastError();
            return result;
        }

        std::array<wchar_t, MAX_PATH> volume_name{};
        if (!::GetVolumeNameForVolumeMountPointW(
                volume_root.data(), volume_name.data(),
                static_cast<DWORD>(volume_name.size()))) {
            result.win32_error = ::GetLastError();
            return result;
        }

        const std::wstring_view name(volume_name.data());
        constexpr std::wstring_view prefix = L"\\\\?\\Volume{";
        constexpr std::wstring_view suffix = L"}\\";
        if (!name.starts_with(prefix) ||
            !name.ends_with(suffix) ||
            name.size() <= prefix.size() + suffix.size()) {
            result.win32_error = ERROR_NOT_SUPPORTED;
            return result;
        }

        const auto guid = name.substr(
            prefix.size(), name.size() - prefix.size() - suffix.size());
        if (guid.size() != 36) {
            result.win32_error = ERROR_INVALID_DATA;
            return result;
        }

        result.volume_identity.reserve(guid.size());
        for (std::size_t index = 0; index < guid.size(); ++index) {
            const wchar_t ch = guid[index];
            const bool separator = index == 8 || index == 13
                || index == 18 || index == 23;
            const bool hexadecimal = (ch >= L'0' && ch <= L'9')
                || (ch >= L'a' && ch <= L'f')
                || (ch >= L'A' && ch <= L'F');
            if ((separator && ch != L'-') || (!separator && !hexadecimal)) {
                result.volume_identity.clear();
                result.win32_error = ERROR_INVALID_DATA;
                return result;
            }

            char value = static_cast<char>(ch);
            if (value >= 'A' && value <= 'Z') {
                value = static_cast<char>(value - 'A' + 'a');
            }
            result.volume_identity.push_back(value);
        }

        result.success = true;
        result.win32_error = ERROR_SUCCESS;
        return result;
    } catch (...) {
        result.volume_identity.clear();
        result.win32_error = ERROR_GEN_FAILURE;
        return result;
    }
}

} // namespace craybridge::volume
