#pragma once

#include "media_tool_process.h"

#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>

namespace craybridge::api {

struct PlaylistTimestampRoute {
    std::uint64_t playlist_index = 0;
    std::uint64_t item_index = 0;
};

namespace detail {
inline bool parse_route_index(std::string_view value,
                              std::uint64_t& output) noexcept {
    if (value.empty()) return false;
    std::uint64_t parsed = 0;
    const auto result = std::from_chars(
        value.data(), value.data() + value.size(), parsed, 10);
    if (result.ec != std::errc{} ||
        result.ptr != value.data() + value.size()) {
        return false;
    }
    output = parsed;
    return true;
}

inline bool is_lower_hex_job_id(std::string_view value) noexcept {
    if (value.size() != 32) return false;
    for (const char ch : value) {
        if (!((ch >= '0' && ch <= '9') ||
              (ch >= 'a' && ch <= 'f'))) {
            return false;
        }
    }
    return true;
}
} // namespace detail

// Only the canonical route is accepted. Query strings, encoded separators,
// signs, empty values, extra path segments and integer overflow are rejected.
[[nodiscard]] inline bool parse_playlist_timestamp_route(
    std::string_view target,
    PlaylistTimestampRoute& output) noexcept {
    constexpr std::string_view prefix = "/api/v1/playlists/";
    constexpr std::string_view item_separator = "/items/";
    constexpr std::string_view suffix = "/timestamps";

    if (!target.starts_with(prefix)) return false;
    target.remove_prefix(prefix.size());

    const auto marker = target.find(item_separator);
    if (marker == std::string_view::npos) return false;

    const auto playlist_text = target.substr(0, marker);
    target.remove_prefix(marker + item_separator.size());

    if (!target.ends_with(suffix)) return false;
    target.remove_suffix(suffix.size());
    if (target.find('/') != std::string_view::npos) return false;

    PlaylistTimestampRoute parsed{};
    if (!detail::parse_route_index(playlist_text, parsed.playlist_index) ||
        !detail::parse_route_index(target, parsed.item_index)) {
        return false;
    }

    output = parsed;
    return true;
}

// Uses the same stable playlist/item coordinates as timestamp reads, but
// returns only a volume GUID. Query strings and extra path segments are rejected.
[[nodiscard]] inline bool parse_playlist_volume_route(
    std::string_view target,
    PlaylistTimestampRoute& output) noexcept {
    constexpr std::string_view prefix = "/api/v1/playlists/";
    constexpr std::string_view item_separator = "/items/";
    constexpr std::string_view suffix = "/volume";

    if (!target.starts_with(prefix)) return false;
    target.remove_prefix(prefix.size());

    const auto marker = target.find(item_separator);
    if (marker == std::string_view::npos) return false;

    const auto playlist_text = target.substr(0, marker);
    target.remove_prefix(marker + item_separator.size());

    if (!target.ends_with(suffix)) return false;
    target.remove_suffix(suffix.size());
    if (target.find('/') != std::string_view::npos) return false;

    PlaylistTimestampRoute parsed{};
    if (!detail::parse_route_index(playlist_text, parsed.playlist_index) ||
        !detail::parse_route_index(target, parsed.item_index)) {
        return false;
    }

    output = parsed;
    return true;
}

// Accepts one URL-encoded absolute Windows directory path and returns it
// only to the in-process router. The API response never serializes the path.
[[nodiscard]] inline bool parse_filesystem_volume_route(
    std::string_view target,
    std::string& native_path_utf8) noexcept {
    native_path_utf8.clear();
    constexpr std::string_view prefix =
        "/api/v1/filesystem/volume?path=";
    if (!target.starts_with(prefix)) return false;
    target.remove_prefix(prefix.size());
    if (target.empty() || target.find('&') != std::string_view::npos) {
        return false;
    }

    const auto hex_value = [](char value) noexcept -> int {
        if (value >= '0' && value <= '9') return value - '0';
        if (value >= 'a' && value <= 'f') return value - 'a' + 10;
        if (value >= 'A' && value <= 'F') return value - 'A' + 10;
        return -1;
    };

    try {
        std::string decoded;
        decoded.reserve(target.size());
        for (std::size_t index = 0; index < target.size(); ++index) {
            unsigned char value = static_cast<unsigned char>(target[index]);
            if (value == '%') {
                if (index + 2 >= target.size()) return false;
                const int high = hex_value(target[index + 1]);
                const int low = hex_value(target[index + 2]);
                if (high < 0 || low < 0) return false;
                value = static_cast<unsigned char>((high << 4) | low);
                index += 2;
            }
            if (value == 0 || value < 0x20 || value == 0x7f) return false;
            decoded.push_back(static_cast<char>(value));
        }

        const bool drive_path = decoded.size() >= 3
            && ((decoded[0] >= 'A' && decoded[0] <= 'Z')
                || (decoded[0] >= 'a' && decoded[0] <= 'z'))
            && decoded[1] == ':'
            && (decoded[2] == '\\' || decoded[2] == '/');
        const bool unc_path = decoded.size() >= 5
            && decoded[0] == '\\' && decoded[1] == '\\';
        if (!drive_path && !unc_path) return false;

        native_path_utf8 = decoded;
        return true;
    } catch (...) {
        return false;
    }
}

// Read-only ID3v2 chapter discovery for an existing MP3 playlist row.
[[nodiscard]] inline bool parse_playlist_chapters_route(
    std::string_view target,
    PlaylistTimestampRoute& output) noexcept {
    constexpr std::string_view prefix = "/api/v1/playlists/";
    constexpr std::string_view item_separator = "/items/";
    constexpr std::string_view suffix = "/chapters";

    if (!target.starts_with(prefix)) return false;
    target.remove_prefix(prefix.size());

    const auto marker = target.find(item_separator);
    if (marker == std::string_view::npos) return false;

    const auto playlist_text = target.substr(0, marker);
    target.remove_prefix(marker + item_separator.size());

    if (!target.ends_with(suffix)) return false;
    target.remove_suffix(suffix.size());
    if (target.find('/') != std::string_view::npos) return false;

    PlaylistTimestampRoute parsed{};
    if (!detail::parse_route_index(playlist_text, parsed.playlist_index) ||
        !detail::parse_route_index(target, parsed.item_index)) {
        return false;
    }

    output = parsed;
    return true;
}


[[nodiscard]] inline bool parse_playlist_flac_cuesheet_route(
    std::string_view target,
    PlaylistTimestampRoute& output) noexcept {
    constexpr std::string_view prefix = "/api/v1/playlists/";
    constexpr std::string_view item_separator = "/items/";
    constexpr std::string_view suffix = "/flac-cuesheet";

    if (!target.starts_with(prefix)) return false;
    target.remove_prefix(prefix.size());

    const auto marker = target.find(item_separator);
    if (marker == std::string_view::npos) return false;

    const auto playlist_text = target.substr(0, marker);
    target.remove_prefix(marker + item_separator.size());

    if (!target.ends_with(suffix)) return false;
    target.remove_suffix(suffix.size());
    if (target.find('/') != std::string_view::npos) return false;

    PlaylistTimestampRoute parsed{};
    if (!detail::parse_route_index(playlist_text, parsed.playlist_index) ||
        !detail::parse_route_index(target, parsed.item_index)) {
        return false;
    }

    output = parsed;
    return true;
}

[[nodiscard]] inline bool parse_tool_verification_route(
    std::string_view target,
    tools::ToolId& output) noexcept {
    constexpr std::string_view prefix = "/api/v1/tools/";
    constexpr std::string_view suffix = "/verify";
    if (!target.starts_with(prefix) || !target.ends_with(suffix)) return false;
    target.remove_prefix(prefix.size());
    target.remove_suffix(suffix.size());
    if (target.empty() || target.find('/') != std::string_view::npos) return false;
    tools::ToolId parsed{};
    if (!tools::parse_tool_id(target, parsed)) return false;
    output = parsed;
    return true;
}

[[nodiscard]] inline bool parse_media_tool_job_route(
    std::string_view target,
    std::string_view& job_id) noexcept {
    constexpr std::string_view prefix = "/api/v1/process-jobs/";
    if (!target.starts_with(prefix)) return false;
    const auto candidate = target.substr(prefix.size());
    if (!detail::is_lower_hex_job_id(candidate)) return false;
    job_id = candidate;
    return true;
}

[[nodiscard]] inline bool parse_timestamp_job_route(
    std::string_view target,
    std::string_view& job_id) noexcept {
    constexpr std::string_view prefix = "/api/v1/jobs/";
    if (!target.starts_with(prefix)) return false;

    const auto candidate = target.substr(prefix.size());
    if (!detail::is_lower_hex_job_id(candidate)) return false;

    job_id = candidate;
    return true;
}

} // namespace craybridge::api
