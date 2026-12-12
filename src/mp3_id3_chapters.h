#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace craybridge::id3 {

enum class ChapterReadStatus {
    Success,
    NoId3v2Tag,
    UnsupportedVersion,
    UnsupportedUnsynchronisation,
    TagTooLarge,
    MalformedTag,
    NoChapterFrames,
    FileOpenFailed,
    FileReadFailed
};

struct Chapter {
    std::string element_id;
    std::uint32_t start_time_ms = 0;
    std::uint32_t end_time_ms = 0;
    std::optional<std::uint32_t> start_offset_bytes;
    std::optional<std::uint32_t> end_offset_bytes;
    std::string title;
    std::string description;
};

struct TableOfContents {
    std::string element_id;
    bool top_level = false;
    bool ordered = false;
    std::string title;
    std::string description;
    std::vector<std::string> child_element_ids;
};

struct ChapterReadResult {
    ChapterReadStatus status = ChapterReadStatus::MalformedTag;
    std::uint8_t major_version = 0;
    std::uint64_t tag_size_bytes = 0;
    DWORD win32_error = ERROR_SUCCESS;
    bool truncated = false;
    std::vector<Chapter> chapters;
    std::vector<TableOfContents> tables_of_contents;
};

inline constexpr std::uint64_t kMaximumId3v2TagBytes = 16ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kMaximumChapterFrames = 4096;

[[nodiscard]] ChapterReadResult parse_id3v2_tag(
    std::span<const std::uint8_t> tag_bytes);

[[nodiscard]] ChapterReadResult read_mp3_chapters(
    const std::wstring& physical_path);

[[nodiscard]] const char* chapter_read_status_name(
    ChapterReadStatus status) noexcept;

} // namespace craybridge::id3
