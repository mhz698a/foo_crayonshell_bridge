#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace craybridge::flac {

enum class CuesheetReadStatus {
    Success,
    NoCuesheet,
    FileOpenFailed,
    FileReadFailed,
    MalformedFlac,
    MalformedCuesheet,
    DuplicateCuesheet
};

struct CuesheetIndex {
    std::uint64_t offset_samples = 0;
    std::uint8_t number = 0;
};

struct CuesheetTrack {
    std::uint64_t offset_samples = 0;
    std::uint8_t number = 0;
    std::string isrc;
    bool non_audio = false;
    bool pre_emphasis = false;
    std::vector<CuesheetIndex> indexes;
};

struct EmbeddedCuesheet {
    std::string media_catalog_number;
    std::uint64_t lead_in_samples = 0;
    bool is_cd = false;
    std::uint32_t sample_rate = 0;
    std::uint8_t channels = 0;
    std::uint8_t bits_per_sample = 0;
    std::uint64_t total_samples = 0;
    std::vector<CuesheetTrack> tracks;
};

struct CuesheetParseResult {
    bool success = false;
    EmbeddedCuesheet cuesheet;
    std::string diagnostic;
};

struct CuesheetReadResult {
    CuesheetReadStatus status = CuesheetReadStatus::MalformedFlac;
    EmbeddedCuesheet cuesheet;
    std::uint32_t win32_error = 0;
    std::string diagnostic;
};

[[nodiscard]] CuesheetParseResult parse_cuesheet_block(
    std::span<const std::uint8_t> bytes) noexcept;

[[nodiscard]] CuesheetReadResult read_embedded_cuesheet(
    const std::wstring& flac_path) noexcept;

[[nodiscard]] const char* cuesheet_read_status_name(
    CuesheetReadStatus status) noexcept;

} // namespace craybridge::flac
