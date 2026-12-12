#include "mp3_id3_chapters.h"

#include <algorithm>
#include <array>
#include <limits>
#include <string_view>
#include <utility>

namespace craybridge::id3 {
namespace {

constexpr std::size_t kId3HeaderBytes = 10;
constexpr std::size_t kFrameHeaderBytes = 10;
constexpr std::uint32_t kNoOffset = 0xffffffffU;

bool has_id(std::span<const std::uint8_t> bytes,
            std::string_view id) noexcept {
    if (bytes.size() < id.size()) return false;
    for (std::size_t i = 0; i < id.size(); ++i) {
        if (bytes[i] != static_cast<std::uint8_t>(id[i])) return false;
    }
    return true;
}

bool decode_synchsafe(std::span<const std::uint8_t> bytes,
                      std::uint32_t& value) noexcept {
    if (bytes.size() < 4) return false;
    if ((bytes[0] | bytes[1] | bytes[2] | bytes[3]) & 0x80U) return false;
    value = (static_cast<std::uint32_t>(bytes[0]) << 21U)
        | (static_cast<std::uint32_t>(bytes[1]) << 14U)
        | (static_cast<std::uint32_t>(bytes[2]) << 7U)
        | static_cast<std::uint32_t>(bytes[3]);
    return true;
}

std::uint32_t read_u32_be(std::span<const std::uint8_t> bytes) noexcept {
    return (static_cast<std::uint32_t>(bytes[0]) << 24U)
        | (static_cast<std::uint32_t>(bytes[1]) << 16U)
        | (static_cast<std::uint32_t>(bytes[2]) << 8U)
        | static_cast<std::uint32_t>(bytes[3]);
}

bool valid_frame_id(std::span<const std::uint8_t> bytes) noexcept {
    if (bytes.size() < 4) return false;
    for (std::size_t i = 0; i < 4; ++i) {
        const auto value = bytes[i];
        const bool upper = value >= 'A' && value <= 'Z';
        const bool digit = value >= '0' && value <= '9';
        if (!upper && !digit) return false;
    }
    return true;
}

std::string_view frame_id_view(std::span<const std::uint8_t> bytes) noexcept {
    return {
        reinterpret_cast<const char*>(bytes.data()),
        4
    };
}

std::string latin1_to_utf8(std::span<const std::uint8_t> bytes) {
    std::string output;
    output.reserve(bytes.size() * 2);
    for (const auto value : bytes) {
        if (value < 0x80U) {
            output.push_back(static_cast<char>(value));
        } else {
            output.push_back(static_cast<char>(0xc0U | (value >> 6U)));
            output.push_back(static_cast<char>(0x80U | (value & 0x3fU)));
        }
    }
    return output;
}

std::string wide_to_utf8(std::wstring_view value) {
    if (value.empty()) return {};
    const int required = ::WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) return {};
    std::string output(static_cast<std::size_t>(required), '\0');
    if (::WideCharToMultiByte(
            CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
            static_cast<int>(value.size()), output.data(), required,
            nullptr, nullptr) <= 0) {
        return {};
    }
    return output;
}

std::string decode_text_frame(std::span<const std::uint8_t> payload,
                              std::uint8_t major_version) {
    if (payload.empty()) return {};
    const std::uint8_t encoding = payload[0];
    auto text = payload.subspan(1);
    if (text.empty()) return {};

    if (encoding == 0 || encoding == 3) {
        const auto terminator = std::find(text.begin(), text.end(), 0);
        text = text.first(static_cast<std::size_t>(terminator - text.begin()));
        if (encoding == 0) return latin1_to_utf8(text);
        if (major_version != 4 || text.empty()) return {};
        const int required = ::MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS,
            reinterpret_cast<const char*>(text.data()),
            static_cast<int>(text.size()), nullptr, 0);
        if (required <= 0) return {};
        std::wstring wide(static_cast<std::size_t>(required), L'\0');
        if (::MultiByteToWideChar(
                CP_UTF8, MB_ERR_INVALID_CHARS,
                reinterpret_cast<const char*>(text.data()),
                static_cast<int>(text.size()), wide.data(), required) <= 0) {
            return {};
        }
        return wide_to_utf8(wide);
    }

    if (encoding != 1 && encoding != 2) return {};
    if (encoding == 1 && major_version == 4 && text.size() >= 2
        && !((text[0] == 0xff && text[1] == 0xfe)
             || (text[0] == 0xfe && text[1] == 0xff))) {
        return {};
    }

    bool little_endian = encoding == 1;
    if (encoding == 1 && text.size() >= 2) {
        if (text[0] == 0xff && text[1] == 0xfe) {
            little_endian = true;
            text = text.subspan(2);
        } else if (text[0] == 0xfe && text[1] == 0xff) {
            little_endian = false;
            text = text.subspan(2);
        } else if (major_version == 3) {
            return {};
        }
    }

    std::size_t units = text.size() / 2;
    for (std::size_t i = 0; i < units; ++i) {
        const std::size_t offset = i * 2;
        if (text[offset] == 0 && text[offset + 1] == 0) {
            units = i;
            break;
        }
    }

    std::wstring wide;
    wide.reserve(units);
    for (std::size_t i = 0; i < units; ++i) {
        const std::size_t offset = i * 2;
        const std::uint16_t unit = little_endian
            ? static_cast<std::uint16_t>(text[offset])
                | (static_cast<std::uint16_t>(text[offset + 1]) << 8U)
            : (static_cast<std::uint16_t>(text[offset]) << 8U)
                | static_cast<std::uint16_t>(text[offset + 1]);
        wide.push_back(static_cast<wchar_t>(unit));
    }
    return wide_to_utf8(wide);
}

std::vector<std::uint8_t> remove_unsynchronisation(
    std::span<const std::uint8_t> input) {
    std::vector<std::uint8_t> output;
    output.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        output.push_back(input[i]);
        if (input[i] == 0xffU && i + 1 < input.size()
            && input[i + 1] == 0x00U) {
            ++i;
        }
    }
    return output;
}

struct FramePayload {
    std::span<const std::uint8_t> bytes;
    std::vector<std::uint8_t> decoded_storage;
    bool skipped = false;
    bool malformed = false;
};

FramePayload prepare_frame_payload(
    std::span<const std::uint8_t> bytes,
    std::uint8_t major_version,
    std::uint8_t format_flags) {
    FramePayload result{};
    result.bytes = bytes;

    if (major_version == 3) {
        if ((format_flags & 0xc0U) != 0) {
            result.skipped = true; // Compressed or encrypted frames.
            return result;
        }
        if ((format_flags & 0x20U) != 0) {
            if (bytes.empty()) result.malformed = true;
            else result.bytes = bytes.subspan(1); // Grouping identity.
        }
        return result;
    }

    if ((format_flags & 0x0cU) != 0) {
        result.skipped = true; // Compressed or encrypted frames.
        return result;
    }
    if ((format_flags & 0x02U) != 0) {
        result.decoded_storage = remove_unsynchronisation(result.bytes);
        result.bytes = result.decoded_storage;
    }
    if ((format_flags & 0x40U) != 0) {
        if (result.bytes.empty()) {
            result.malformed = true;
            return result;
        }
        result.bytes = result.bytes.subspan(1); // Grouping identity.
    }
    if ((format_flags & 0x01U) != 0) {
        if (result.bytes.size() < 4) {
            result.malformed = true;
            return result;
        }
        result.bytes = result.bytes.subspan(4); // Data length indicator.
    }
    return result;
}

struct ParsedEmbeddedText {
    std::string title;
    std::string description;
};

bool parse_embedded_frames(std::span<const std::uint8_t> bytes,
                           std::uint8_t major_version,
                           ParsedEmbeddedText& output) {
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        if (bytes.size() - offset < kFrameHeaderBytes) {
            const auto remainder = bytes.subspan(offset);
            if (std::all_of(remainder.begin(), remainder.end(),
                            [](std::uint8_t value) { return value == 0; })) {
                return true;
            }
            return false;
        }

        const auto header = bytes.subspan(offset, kFrameHeaderBytes);
        if (header[0] == 0) return true;
        if (!valid_frame_id(header)) return false;

        std::uint32_t frame_size = 0;
        const auto size_field = header.subspan(4, 4);
        if (major_version == 4) {
            if (!decode_synchsafe(size_field, frame_size)) return false;
        } else {
            frame_size = read_u32_be(size_field);
        }

        offset += kFrameHeaderBytes;
        if (frame_size > bytes.size() - offset) return false;

        const auto frame_body = bytes.subspan(offset, frame_size);
        auto prepared = prepare_frame_payload(
            frame_body, major_version, header[9]);
        if (prepared.malformed) return false;

        if (!prepared.skipped) {
            const auto id = frame_id_view(header);
            if (id == "TIT2" && output.title.empty()) {
                output.title = decode_text_frame(prepared.bytes, major_version);
            } else if (id == "TIT3" && output.description.empty()) {
                output.description = decode_text_frame(prepared.bytes, major_version);
            }
        }
        offset += frame_size;
    }
    return true;
}

bool read_null_terminated_id(std::span<const std::uint8_t> bytes,
                             std::size_t& offset,
                             std::string& output) {
    if (offset > bytes.size()) return false;
    const auto begin = bytes.begin() + static_cast<std::ptrdiff_t>(offset);
    const auto terminator = std::find(begin, bytes.end(), 0);
    if (terminator == bytes.end()) return false;
    const auto length = static_cast<std::size_t>(terminator - begin);
    if (length == 0 || length > 1024) return false;
    output = latin1_to_utf8(bytes.subspan(offset, length));
    offset += length + 1;
    return true;
}

bool parse_chapter_frame(std::span<const std::uint8_t> bytes,
                         std::uint8_t major_version,
                         Chapter& output) {
    std::size_t offset = 0;
    if (!read_null_terminated_id(bytes, offset, output.element_id)) return false;
    if (bytes.size() - offset < 16) return false;

    output.start_time_ms = read_u32_be(bytes.subspan(offset, 4));
    offset += 4;
    output.end_time_ms = read_u32_be(bytes.subspan(offset, 4));
    offset += 4;

    const auto start_offset = read_u32_be(bytes.subspan(offset, 4));
    offset += 4;
    const auto end_offset = read_u32_be(bytes.subspan(offset, 4));
    offset += 4;

    if (start_offset != kNoOffset) output.start_offset_bytes = start_offset;
    if (end_offset != kNoOffset) output.end_offset_bytes = end_offset;

    ParsedEmbeddedText embedded{};
    if (!parse_embedded_frames(bytes.subspan(offset), major_version, embedded)) {
        return false;
    }
    output.title = std::move(embedded.title);
    output.description = std::move(embedded.description);
    return true;
}

bool parse_toc_frame(std::span<const std::uint8_t> bytes,
                     std::uint8_t major_version,
                     TableOfContents& output) {
    std::size_t offset = 0;
    if (!read_null_terminated_id(bytes, offset, output.element_id)) return false;
    if (bytes.size() - offset < 2) return false;

    const auto flags = bytes[offset++];
    const auto entry_count = bytes[offset++];
    output.top_level = (flags & 0x02U) != 0;
    output.ordered = (flags & 0x01U) != 0;

    // The on-disk field is one byte, so all values from 0 to 255 are valid.
    output.child_element_ids.reserve(entry_count);
    for (std::uint8_t index = 0; index < entry_count; ++index) {
        std::string child;
        if (!read_null_terminated_id(bytes, offset, child)) return false;
        output.child_element_ids.push_back(std::move(child));
    }

    ParsedEmbeddedText embedded{};
    if (!parse_embedded_frames(bytes.subspan(offset), major_version, embedded)) {
        return false;
    }
    output.title = std::move(embedded.title);
    output.description = std::move(embedded.description);
    return true;
}

bool read_exact(HANDLE file, void* destination, std::size_t byte_count,
                DWORD& error) {
    auto* output = static_cast<std::uint8_t*>(destination);
    std::size_t remaining = byte_count;
    while (remaining > 0) {
        const DWORD request = static_cast<DWORD>(
            (std::min)(remaining, static_cast<std::size_t>(
                (std::numeric_limits<DWORD>::max)())));
        DWORD transferred = 0;
        if (!::ReadFile(file, output, request, &transferred, nullptr)) {
            error = ::GetLastError();
            return false;
        }
        if (transferred == 0) {
            error = ERROR_HANDLE_EOF;
            return false;
        }
        output += transferred;
        remaining -= transferred;
    }
    error = ERROR_SUCCESS;
    return true;
}

} // namespace

ChapterReadResult parse_id3v2_tag(
    std::span<const std::uint8_t> tag_bytes) {
    ChapterReadResult result{};

    if (tag_bytes.size() < kId3HeaderBytes || !has_id(tag_bytes, "ID3")) {
        result.status = ChapterReadStatus::NoId3v2Tag;
        return result;
    }

    result.major_version = tag_bytes[3];
    if (result.major_version != 3 && result.major_version != 4) {
        result.status = ChapterReadStatus::UnsupportedVersion;
        return result;
    }
    if (tag_bytes[4] == 0xffU) {
        result.status = ChapterReadStatus::MalformedTag;
        return result;
    }

    std::uint32_t declared_tag_size = 0;
    if (!decode_synchsafe(tag_bytes.subspan(6, 4), declared_tag_size)) {
        result.status = ChapterReadStatus::MalformedTag;
        return result;
    }

    result.tag_size_bytes = declared_tag_size;
    const std::uint8_t header_flags = tag_bytes[5];
    const bool has_footer = result.major_version == 4
        && (header_flags & 0x10U) != 0;
    const std::uint64_t expected_tag_body_bytes =
        static_cast<std::uint64_t>(declared_tag_size)
        + (has_footer ? 10ULL : 0ULL);
    if (expected_tag_body_bytes
        != static_cast<std::uint64_t>(tag_bytes.size() - kId3HeaderBytes)) {
        result.status = ChapterReadStatus::MalformedTag;
        return result;
    }
    const std::uint8_t reserved_flags = result.major_version == 3
        ? 0x1fU
        : 0x0fU;
    if ((header_flags & reserved_flags) != 0) {
        result.status = ChapterReadStatus::MalformedTag;
        return result;
    }
    if ((header_flags & 0x80U) != 0) {
        // v2.3 applies unsynchronisation to the complete tag. v2.4 can mark
        // every frame unsynchronised. This reader does not guess frame
        // boundaries after a tag-level transformation.
        result.status = ChapterReadStatus::UnsupportedUnsynchronisation;
        return result;
    }

    std::size_t frame_end = tag_bytes.size();
    if (has_footer) {
        const auto footer = tag_bytes.last(10);
        if (!has_id(footer, "3DI")
            || footer[3] != tag_bytes[3]
            || footer[4] != tag_bytes[4]
            || footer[5] != tag_bytes[5]
            || !std::equal(footer.begin() + 6, footer.end(),
                           tag_bytes.begin() + 6)) {
            result.status = ChapterReadStatus::MalformedTag;
            return result;
        }
        frame_end -= 10;
    }

    std::size_t offset = kId3HeaderBytes;
    if ((header_flags & 0x40U) != 0) {
        if (frame_end - offset < 4) {
            result.status = ChapterReadStatus::MalformedTag;
            return result;
        }

        std::uint32_t extended_size = 0;
        if (result.major_version == 4) {
            if (!decode_synchsafe(tag_bytes.subspan(offset, 4), extended_size)
                || extended_size < 6) {
                result.status = ChapterReadStatus::MalformedTag;
                return result;
            }
        } else {
            extended_size = read_u32_be(tag_bytes.subspan(offset, 4)) + 4U;
            if (extended_size < 10) {
                result.status = ChapterReadStatus::MalformedTag;
                return result;
            }
        }

        if (extended_size > frame_end - offset) {
            result.status = ChapterReadStatus::MalformedTag;
            return result;
        }
        offset += extended_size;
    }

    while (offset < frame_end) {
        if (frame_end - offset < kFrameHeaderBytes) {
            const auto remainder = tag_bytes.subspan(offset, frame_end - offset);
            if (std::all_of(remainder.begin(), remainder.end(),
                            [](std::uint8_t value) { return value == 0; })) {
                break;
            }
            result.status = ChapterReadStatus::MalformedTag;
            result.chapters.clear();
            result.tables_of_contents.clear();
            return result;
        }

        const auto header = tag_bytes.subspan(offset, kFrameHeaderBytes);
        if (header[0] == 0) break;
        if (!valid_frame_id(header)) {
            result.status = ChapterReadStatus::MalformedTag;
            result.chapters.clear();
            result.tables_of_contents.clear();
            return result;
        }

        std::uint32_t frame_size = 0;
        if (result.major_version == 4) {
            if (!decode_synchsafe(header.subspan(4, 4), frame_size)) {
                result.status = ChapterReadStatus::MalformedTag;
                result.chapters.clear();
                result.tables_of_contents.clear();
                return result;
            }
        } else {
            frame_size = read_u32_be(header.subspan(4, 4));
        }

        offset += kFrameHeaderBytes;
        if (frame_size > frame_end - offset) {
            result.status = ChapterReadStatus::MalformedTag;
            result.chapters.clear();
            result.tables_of_contents.clear();
            return result;
        }

        const auto frame_body = tag_bytes.subspan(offset, frame_size);
        const auto id = frame_id_view(header);
        if (id == "CHAP" || id == "CTOC") {
            auto prepared = prepare_frame_payload(
                frame_body, result.major_version, header[9]);
            if (prepared.malformed) {
                result.status = ChapterReadStatus::MalformedTag;
                result.chapters.clear();
                result.tables_of_contents.clear();
                return result;
            }

            if (!prepared.skipped) {
                if (id == "CHAP") {
                    if (result.chapters.size() >= kMaximumChapterFrames) {
                        result.truncated = true;
                    } else {
                        Chapter chapter{};
                        if (!parse_chapter_frame(
                                prepared.bytes, result.major_version, chapter)) {
                            result.status = ChapterReadStatus::MalformedTag;
                            result.chapters.clear();
                            result.tables_of_contents.clear();
                            return result;
                        }
                        result.chapters.push_back(std::move(chapter));
                    }
                } else {
                    TableOfContents toc{};
                    if (!parse_toc_frame(
                            prepared.bytes, result.major_version, toc)) {
                        result.status = ChapterReadStatus::MalformedTag;
                        result.chapters.clear();
                        result.tables_of_contents.clear();
                        return result;
                    }
                    result.tables_of_contents.push_back(std::move(toc));
                }
            }
        }

        offset += frame_size;
    }

    result.status = result.chapters.empty()
        ? ChapterReadStatus::NoChapterFrames
        : ChapterReadStatus::Success;
    return result;
}

ChapterReadResult read_mp3_chapters(const std::wstring& physical_path) {
    ChapterReadResult result{};
    HANDLE file = ::CreateFileW(
        physical_path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        result.status = ChapterReadStatus::FileOpenFailed;
        result.win32_error = ::GetLastError();
        return result;
    }

    LARGE_INTEGER file_size{};
    if (!::GetFileSizeEx(file, &file_size) || file_size.QuadPart < 0) {
        result.status = ChapterReadStatus::FileReadFailed;
        result.win32_error = ::GetLastError();
        ::CloseHandle(file);
        return result;
    }
    if (file_size.QuadPart < static_cast<LONGLONG>(kId3HeaderBytes)) {
        result.status = ChapterReadStatus::NoId3v2Tag;
        ::CloseHandle(file);
        return result;
    }

    std::array<std::uint8_t, kId3HeaderBytes> header{};
    if (!read_exact(file, header.data(), header.size(), result.win32_error)) {
        result.status = ChapterReadStatus::FileReadFailed;
        ::CloseHandle(file);
        return result;
    }

    if (!has_id(header, "ID3")) {
        result.status = ChapterReadStatus::NoId3v2Tag;
        ::CloseHandle(file);
        return result;
    }

    std::uint32_t tag_size = 0;
    if (!decode_synchsafe(
            std::span<const std::uint8_t>(header).subspan(6, 4), tag_size)) {
        result.status = ChapterReadStatus::MalformedTag;
        ::CloseHandle(file);
        return result;
    }
    if (tag_size > kMaximumId3v2TagBytes) {
        result.status = ChapterReadStatus::TagTooLarge;
        result.tag_size_bytes = tag_size;
        ::CloseHandle(file);
        return result;
    }

    const bool has_footer = header[3] == 4 && (header[5] & 0x10U) != 0;
    const std::uint64_t total_size =
        static_cast<std::uint64_t>(kId3HeaderBytes) + tag_size
        + (has_footer ? 10ULL : 0ULL);
    if (total_size > static_cast<std::uint64_t>(file_size.QuadPart)) {
        result.status = ChapterReadStatus::MalformedTag;
        result.tag_size_bytes = tag_size;
        ::CloseHandle(file);
        return result;
    }

    std::vector<std::uint8_t> tag_bytes;
    try {
        tag_bytes.resize(static_cast<std::size_t>(total_size));
    } catch (...) {
        result.status = ChapterReadStatus::TagTooLarge;
        result.tag_size_bytes = tag_size;
        ::CloseHandle(file);
        return result;
    }

    std::copy(header.begin(), header.end(), tag_bytes.begin());
    if (tag_size > 0
        && !read_exact(file, tag_bytes.data() + kId3HeaderBytes,
                       tag_size, result.win32_error)) {
        result.status = ChapterReadStatus::FileReadFailed;
        result.tag_size_bytes = tag_size;
        ::CloseHandle(file);
        return result;
    }

    ::CloseHandle(file);
    return parse_id3v2_tag(tag_bytes);
}

const char* chapter_read_status_name(ChapterReadStatus status) noexcept {
    switch (status) {
    case ChapterReadStatus::Success: return "chapters";
    case ChapterReadStatus::NoId3v2Tag: return "no-id3v2-tag";
    case ChapterReadStatus::UnsupportedVersion: return "unsupported-version";
    case ChapterReadStatus::UnsupportedUnsynchronisation: return "unsupported-unsynchronisation";
    case ChapterReadStatus::TagTooLarge: return "tag-too-large";
    case ChapterReadStatus::MalformedTag: return "malformed-tag";
    case ChapterReadStatus::NoChapterFrames: return "no-chapter-frames";
    case ChapterReadStatus::FileOpenFailed: return "file-open-failed";
    case ChapterReadStatus::FileReadFailed: return "file-read-failed";
    default: return "unknown";
    }
}

} // namespace craybridge::id3
