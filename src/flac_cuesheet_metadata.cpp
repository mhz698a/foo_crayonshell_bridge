#include "flac_cuesheet_metadata.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <limits>
#include <set>
#include <string_view>
#include <utility>

namespace craybridge::flac {
namespace {

constexpr std::size_t kFlacMarkerBytes = 4;
constexpr std::size_t kStreamInfoBytes = 34;
constexpr std::size_t kCuesheetFixedBytes = 396;
constexpr std::size_t kCuesheetTrackBytes = 36;
constexpr std::size_t kCuesheetIndexBytes = 12;
constexpr std::size_t kMaximumMetadataBlocks = 4096;
constexpr std::uint32_t kMaximumCuesheetBlockBytes = 16 * 1024 * 1024;

std::uint64_t read_be64(const std::uint8_t* bytes) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value = (value << 8) | bytes[i];
    }
    return value;
}

std::uint32_t read_be24(const std::uint8_t* bytes) noexcept {
    return (static_cast<std::uint32_t>(bytes[0]) << 16)
        | (static_cast<std::uint32_t>(bytes[1]) << 8)
        | static_cast<std::uint32_t>(bytes[2]);
}

bool all_zero(std::span<const std::uint8_t> bytes) noexcept {
    return std::all_of(bytes.begin(), bytes.end(),
        [](std::uint8_t value) { return value == 0; });
}

bool read_exact(HANDLE file, void* destination, DWORD byte_count) noexcept {
    auto* output = static_cast<std::uint8_t*>(destination);
    DWORD total = 0;
    while (total < byte_count) {
        DWORD received = 0;
        if (!::ReadFile(
                file,
                output + total,
                byte_count - total,
                &received,
                nullptr) || received == 0) {
            return false;
        }
        total += received;
    }
    return true;
}

bool seek_absolute(HANDLE file, std::uint64_t offset) noexcept {
    if (offset > static_cast<std::uint64_t>(
            (std::numeric_limits<LONGLONG>::max)())) {
        return false;
    }
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    return ::SetFilePointerEx(file, position, nullptr, FILE_BEGIN) != FALSE;
}

std::string catalog_string(std::span<const std::uint8_t> bytes) {
    const auto end = std::find(bytes.begin(), bytes.end(), std::uint8_t{0});
    return std::string(bytes.begin(), end);
}

bool valid_catalog(std::span<const std::uint8_t> bytes) noexcept {
    bool padding_started = false;
    for (const auto value : bytes) {
        if (value == 0) {
            padding_started = true;
            continue;
        }
        if (padding_started || value < 0x20 || value > 0x7e) return false;
    }
    return true;
}

bool valid_isrc(std::span<const std::uint8_t> bytes) noexcept {
    if (all_zero(bytes)) return true;
    return std::all_of(bytes.begin(), bytes.end(), [](std::uint8_t value) {
        return (value >= '0' && value <= '9')
            || (value >= 'A' && value <= 'Z')
            || (value >= 'a' && value <= 'z');
    });
}

} // namespace

CuesheetParseResult parse_cuesheet_block(
    std::span<const std::uint8_t> bytes) noexcept {
    CuesheetParseResult result{};
    if (bytes.size() < kCuesheetFixedBytes) {
        result.diagnostic = "The FLAC CUESHEET metadata block is shorter than its fixed header.";
        return result;
    }

    try {
        const auto catalog = bytes.first(128);
        if (!valid_catalog(catalog)) {
            result.diagnostic = "The CUESHEET media catalog contains non-printable bytes.";
            return result;
        }

        // The one-bit CD-DA flag occupies the high bit of byte 136.
        // Its lower seven bits and the following 258 reserved bytes MUST be zero.
        if ((bytes[136] & 0x7fU) != 0 ||
            !all_zero(bytes.subspan(137, 258))) {
            result.diagnostic = "The FLAC CUESHEET reserved header bits are not zero.";
            return result;
        }

        EmbeddedCuesheet parsed{};
        parsed.media_catalog_number = catalog_string(catalog);
        parsed.lead_in_samples = read_be64(bytes.data() + 128);
        parsed.is_cd = (bytes[136] & 0x80U) != 0;

        const std::uint8_t track_count = bytes[395];
        if (track_count == 0 || (parsed.is_cd && track_count > 100)) {
            result.diagnostic = "The FLAC CUESHEET has an invalid track count.";
            return result;
        }

        std::size_t offset = kCuesheetFixedBytes;
        std::set<std::uint8_t> track_numbers;
        std::uint64_t previous_track_offset = 0;
        parsed.tracks.reserve(track_count);

        for (std::size_t track_index = 0;
             track_index < track_count;
             ++track_index) {
            if (offset > bytes.size() ||
                bytes.size() - offset < kCuesheetTrackBytes) {
                result.diagnostic = "A FLAC CUESHEET track header is truncated.";
                return result;
            }

            const auto* track_bytes = bytes.data() + offset;
            CuesheetTrack track{};
            track.offset_samples = read_be64(track_bytes);
            track.number = track_bytes[8];

            const auto isrc_bytes = std::span<const std::uint8_t>(
                track_bytes + 9, 12);
            if (!valid_isrc(isrc_bytes)) {
                result.diagnostic = "A FLAC CUESHEET ISRC contains invalid bytes.";
                return result;
            }
            track.isrc = catalog_string(isrc_bytes);

            const std::uint8_t flags = track_bytes[21];
            if ((flags & 0x3fU) != 0 ||
                !all_zero(std::span<const std::uint8_t>(track_bytes + 22, 13))) {
                result.diagnostic = "A FLAC CUESHEET track contains non-zero reserved bits.";
                return result;
            }
            track.non_audio = (flags & 0x80U) != 0;
            track.pre_emphasis = (flags & 0x40U) != 0;

            const std::uint8_t index_count = track_bytes[35];
            offset += kCuesheetTrackBytes;

            const bool is_lead_out = track_index + 1 == track_count;
            if (track.number == 0 ||
                (parsed.is_cd && is_lead_out && track.number != 170) ||
                (!parsed.is_cd && is_lead_out && track.number != 255) ||
                (parsed.is_cd && !is_lead_out &&
                    (track.number < 1 || track.number > 99)) ||
                (!parsed.is_cd && !is_lead_out && track.number == 255) ||
                (is_lead_out && index_count != 0) ||
                (!is_lead_out && index_count == 0) ||
                index_count > 100 ||
                !track_numbers.insert(track.number).second) {
                result.diagnostic = "A FLAC CUESHEET track number or index count is invalid.";
                return result;
            }

            if ((track_index > 0 && track.offset_samples <= previous_track_offset)
                || (parsed.is_cd && track.offset_samples % 588U != 0)) {
                result.diagnostic = parsed.is_cd
                    ? "A CD-DA CUESHEET track offset is out of order or not aligned to 588 samples."
                    : "A FLAC CUESHEET track offset is out of order.";
                return result;
            }
            previous_track_offset = track.offset_samples;

            track.indexes.reserve(index_count);
            std::set<std::uint8_t> index_numbers;
            std::uint64_t previous_index_offset = 0;
            std::uint8_t previous_index_number = 0;
            for (std::size_t index = 0; index < index_count; ++index) {
                if (offset > bytes.size() ||
                    bytes.size() - offset < kCuesheetIndexBytes) {
                    result.diagnostic = "A FLAC CUESHEET index point is truncated.";
                    return result;
                }

                const auto* index_bytes = bytes.data() + offset;
                CuesheetIndex entry{};
                entry.offset_samples = read_be64(index_bytes);
                entry.number = index_bytes[8];
                if (!all_zero(std::span<const std::uint8_t>(index_bytes + 9, 3)) ||
                    !index_numbers.insert(entry.number).second ||
                    (index > 0 && (entry.offset_samples < previous_index_offset
                        || entry.number <= previous_index_number))) {
                    result.diagnostic = "A FLAC CUESHEET index point is invalid or out of order.";
                    return result;
                }
                if (parsed.is_cd && entry.offset_samples % 588U != 0) {
                    result.diagnostic = "A CD-DA CUESHEET index offset is not aligned to 588 samples.";
                    return result;
                }

                previous_index_offset = entry.offset_samples;
                previous_index_number = entry.number;
                track.indexes.push_back(entry);
                offset += kCuesheetIndexBytes;
            }

            if (!is_lead_out && !track.indexes.empty() &&
                track.indexes.front().number > 1) {
                result.diagnostic = "The first FLAC CUESHEET index point must be INDEX 00 or INDEX 01.";
                return result;
            }

            parsed.tracks.push_back(std::move(track));
        }

        if (offset != bytes.size()) {
            result.diagnostic = "The FLAC CUESHEET block length does not match its declared tracks and index points.";
            return result;
        }

        if (parsed.is_cd) {
            if (parsed.tracks.back().number != 170) {
                result.diagnostic = "A CD-DA CUESHEET must end with lead-out track 170.";
                return result;
            }
        } else if (parsed.tracks.back().number != 255) {
            result.diagnostic = "A non-CD-DA CUESHEET must end with lead-out track 255.";
            return result;
        }

        result.cuesheet = std::move(parsed);
        result.success = true;
        return result;
    } catch (...) {
        result.diagnostic = "The Bridge could not allocate resources to parse the FLAC CUESHEET.";
        return result;
    }
}

CuesheetReadResult read_embedded_cuesheet(
    const std::wstring& flac_path) noexcept {
    CuesheetReadResult result{};
    HANDLE file = ::CreateFileW(
        flac_path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        result.status = CuesheetReadStatus::FileOpenFailed;
        result.win32_error = ::GetLastError();
        return result;
    }

    LARGE_INTEGER file_size{};
    if (!::GetFileSizeEx(file, &file_size) ||
        file_size.QuadPart < static_cast<LONGLONG>(kFlacMarkerBytes)) {
        result.status = CuesheetReadStatus::MalformedFlac;
        result.win32_error = ::GetLastError();
        ::CloseHandle(file);
        return result;
    }

    std::array<std::uint8_t, kFlacMarkerBytes> marker{};
    if (!read_exact(file, marker.data(), static_cast<DWORD>(marker.size())) ||
        marker != std::array<std::uint8_t, kFlacMarkerBytes>{'f', 'L', 'a', 'C'}) {
        result.status = CuesheetReadStatus::MalformedFlac;
        result.win32_error = ERROR_BAD_FORMAT;
        ::CloseHandle(file);
        return result;
    }

    bool found_cuesheet = false;
    bool found_streaminfo = false;
    std::uint64_t cursor = kFlacMarkerBytes;
    std::uint64_t total_metadata_bytes = 0;
    std::vector<std::uint8_t> cuesheet_block;

    for (std::size_t block_index = 0;
         block_index < kMaximumMetadataBlocks;
         ++block_index) {
        std::array<std::uint8_t, 4> header{};
        if (cursor > static_cast<std::uint64_t>(file_size.QuadPart) ||
            static_cast<std::uint64_t>(file_size.QuadPart) - cursor < header.size() ||
            !seek_absolute(file, cursor) ||
            !read_exact(file, header.data(), static_cast<DWORD>(header.size()))) {
            result.status = CuesheetReadStatus::FileReadFailed;
            result.win32_error = ::GetLastError();
            ::CloseHandle(file);
            return result;
        }

        const bool is_last = (header[0] & 0x80U) != 0;
        const std::uint8_t type = header[0] & 0x7fU;
        const std::uint32_t length = read_be24(header.data() + 1);
        if (type == 127) {
            result.status = CuesheetReadStatus::MalformedFlac;
            result.win32_error = ERROR_BAD_FORMAT;
            result.diagnostic = "The FLAC metadata block uses the reserved block type 127.";
            ::CloseHandle(file);
            return result;
        }
        const std::uint64_t payload_offset = cursor + header.size();
        if (payload_offset > static_cast<std::uint64_t>(file_size.QuadPart) ||
            length > static_cast<std::uint64_t>(file_size.QuadPart) - payload_offset) {
            result.status = CuesheetReadStatus::MalformedFlac;
            result.win32_error = ERROR_BAD_FORMAT;
            ::CloseHandle(file);
            return result;
        }

        total_metadata_bytes += header.size() + length;
        if (total_metadata_bytes >
            static_cast<std::uint64_t>(file_size.QuadPart) - kFlacMarkerBytes) {
            result.status = CuesheetReadStatus::MalformedFlac;
            result.win32_error = ERROR_BAD_FORMAT;
            ::CloseHandle(file);
            return result;
        }

        if (block_index == 0) {
            if (type != 0 || length != kStreamInfoBytes) {
                result.status = CuesheetReadStatus::MalformedFlac;
                result.win32_error = ERROR_BAD_FORMAT;
                ::CloseHandle(file);
                return result;
            }
            std::array<std::uint8_t, kStreamInfoBytes> stream_info{};
            if (!read_exact(file, stream_info.data(),
                            static_cast<DWORD>(stream_info.size()))) {
                result.status = CuesheetReadStatus::FileReadFailed;
                result.win32_error = ::GetLastError();
                ::CloseHandle(file);
                return result;
            }

            const std::uint32_t packed_rate =
                (static_cast<std::uint32_t>(stream_info[10]) << 12) |
                (static_cast<std::uint32_t>(stream_info[11]) << 4) |
                (static_cast<std::uint32_t>(stream_info[12]) >> 4);
            result.cuesheet.sample_rate = packed_rate;
            result.cuesheet.channels = static_cast<std::uint8_t>(
                ((stream_info[12] & 0x0eU) >> 1U) + 1U);
            result.cuesheet.bits_per_sample = static_cast<std::uint8_t>(
                (((stream_info[12] & 0x01U) << 4U)
                    | ((stream_info[13] & 0xf0U) >> 4U)) + 1U);
            result.cuesheet.total_samples =
                (static_cast<std::uint64_t>(stream_info[13] & 0x0fU) << 32) |
                (static_cast<std::uint64_t>(stream_info[14]) << 24) |
                (static_cast<std::uint64_t>(stream_info[15]) << 16) |
                (static_cast<std::uint64_t>(stream_info[16]) << 8) |
                static_cast<std::uint64_t>(stream_info[17]);
            found_streaminfo = true;
        } else if (type == 5) {
            if (found_cuesheet) {
                result.status = CuesheetReadStatus::DuplicateCuesheet;
                result.win32_error = ERROR_BAD_FORMAT;
                ::CloseHandle(file);
                return result;
            }
            if (length > kMaximumCuesheetBlockBytes) {
                result.status = CuesheetReadStatus::MalformedCuesheet;
                result.win32_error = ERROR_FILE_TOO_LARGE;
                ::CloseHandle(file);
                return result;
            }
            try {
                cuesheet_block.resize(length);
            } catch (...) {
                result.status = CuesheetReadStatus::FileReadFailed;
                result.win32_error = ERROR_NOT_ENOUGH_MEMORY;
                ::CloseHandle(file);
                return result;
            }
            if (!read_exact(file, cuesheet_block.data(), length)) {
                result.status = CuesheetReadStatus::FileReadFailed;
                result.win32_error = ::GetLastError();
                ::CloseHandle(file);
                return result;
            }
            found_cuesheet = true;
        }

        cursor = payload_offset + length;
        if (is_last) {
            ::CloseHandle(file);
            if (!found_streaminfo) {
                result.status = CuesheetReadStatus::MalformedFlac;
                result.win32_error = ERROR_BAD_FORMAT;
                return result;
            }
            if (!found_cuesheet) {
                result.status = CuesheetReadStatus::NoCuesheet;
                result.win32_error = ERROR_SUCCESS;
                result.diagnostic = "The FLAC file does not contain an embedded CUESHEET block.";
                return result;
            }

            auto parsed = parse_cuesheet_block(cuesheet_block);
            if (!parsed.success) {
                result.status = CuesheetReadStatus::MalformedCuesheet;
                result.win32_error = ERROR_BAD_FORMAT;
                result.diagnostic = std::move(parsed.diagnostic);
                return result;
            }
            parsed.cuesheet.sample_rate = result.cuesheet.sample_rate;
            parsed.cuesheet.channels = result.cuesheet.channels;
            parsed.cuesheet.bits_per_sample = result.cuesheet.bits_per_sample;
            parsed.cuesheet.total_samples = result.cuesheet.total_samples;
            if (parsed.cuesheet.total_samples != 0) {
                for (std::size_t track_index = 0;
                     track_index < parsed.cuesheet.tracks.size();
                     ++track_index) {
                    const auto& track = parsed.cuesheet.tracks[track_index];
                    if (track.offset_samples > parsed.cuesheet.total_samples ||
                        (track_index + 1 == parsed.cuesheet.tracks.size() &&
                         track.offset_samples != parsed.cuesheet.total_samples)) {
                        result.status = CuesheetReadStatus::MalformedCuesheet;
                        result.win32_error = ERROR_BAD_FORMAT;
                        result.diagnostic = "A CUESHEET track offset is beyond the FLAC stream length.";
                        return result;
                    }
                    for (const auto& index : track.indexes) {
                        if (index.offset_samples >
                            parsed.cuesheet.total_samples - track.offset_samples) {
                            result.status = CuesheetReadStatus::MalformedCuesheet;
                            result.win32_error = ERROR_BAD_FORMAT;
                            result.diagnostic = "A CUESHEET index point is beyond the FLAC stream length.";
                            return result;
                        }
                    }
                }
            }
            result.cuesheet = std::move(parsed.cuesheet);
            result.status = CuesheetReadStatus::Success;
            result.win32_error = ERROR_SUCCESS;
            return result;
        }

        if (cursor >= static_cast<std::uint64_t>(file_size.QuadPart)) {
            result.status = CuesheetReadStatus::MalformedFlac;
            result.win32_error = ERROR_BAD_FORMAT;
            ::CloseHandle(file);
            return result;
        }
    }

    ::CloseHandle(file);
    result.status = CuesheetReadStatus::MalformedFlac;
    result.win32_error = ERROR_BAD_FORMAT;
    return result;
}

const char* cuesheet_read_status_name(CuesheetReadStatus status) noexcept {
    switch (status) {
    case CuesheetReadStatus::Success: return "cuesheet";
    case CuesheetReadStatus::NoCuesheet: return "no-cuesheet";
    case CuesheetReadStatus::FileOpenFailed: return "file-open-failed";
    case CuesheetReadStatus::FileReadFailed: return "file-read-failed";
    case CuesheetReadStatus::MalformedFlac: return "malformed-flac";
    case CuesheetReadStatus::MalformedCuesheet: return "malformed-cuesheet";
    case CuesheetReadStatus::DuplicateCuesheet: return "duplicate-cuesheet";
    }
    return "malformed-flac";
}

} // namespace craybridge::flac
