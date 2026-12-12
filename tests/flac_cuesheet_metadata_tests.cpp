#include "../src/flac_cuesheet_metadata.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <limits>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        ++g_failures;
        std::cerr << "FAILED: " << message << '\n';
    }
}

void append_be64(std::vector<std::uint8_t>& bytes, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffU));
    }
}

void append_track(std::vector<std::uint8_t>& bytes,
                  std::uint64_t offset_samples,
                  std::uint8_t number,
                  const std::vector<craybridge::flac::CuesheetIndex>& indexes) {
    append_be64(bytes, offset_samples);
    bytes.push_back(number);
    bytes.insert(bytes.end(), 12, 0); // No ISRC.
    bytes.push_back(0); // Audio track, no pre-emphasis, reserved bits zero.
    bytes.insert(bytes.end(), 13, 0);
    bytes.push_back(static_cast<std::uint8_t>(indexes.size()));
    for (const auto& index : indexes) {
        append_be64(bytes, index.offset_samples);
        bytes.push_back(index.number);
        bytes.insert(bytes.end(), 3, 0);
    }
}

std::vector<std::uint8_t> make_cuesheet_block(
    bool is_cd,
    bool misalign_cd_offset = false,
    bool incorrect_lead_out = false,
    bool corrupt_reserved_bits = false) {
    std::vector<std::uint8_t> bytes(396, 0);
    bytes[136] = is_cd ? 0x80 : 0;
    bytes[395] = 2;

    const std::uint64_t track_offset = is_cd
        ? (misalign_cd_offset ? 1 : 0)
        : 12345;
    append_track(bytes, track_offset, 1, {{is_cd ? 0U : 123U, 1}});
    const std::uint64_t lead_out_offset = is_cd ? 88200U : 99999U;
    append_track(
        bytes,
        lead_out_offset,
        is_cd ? static_cast<std::uint8_t>(incorrect_lead_out ? 255 : 170)
              : static_cast<std::uint8_t>(incorrect_lead_out ? 170 : 255),
        {});

    if (corrupt_reserved_bits) bytes[136] |= 0x01U;
    return bytes;
}

bool write_all(HANDLE file, const std::vector<std::uint8_t>& bytes) {
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const DWORD requested = static_cast<DWORD>(
            (std::min)(bytes.size() - offset,
                       static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
        DWORD written = 0;
        if (!::WriteFile(file, bytes.data() + offset, requested, &written, nullptr)
            || written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}

std::wstring create_temp_flac_path() {
    wchar_t directory[MAX_PATH]{};
    wchar_t path[MAX_PATH]{};
    const DWORD length = ::GetTempPathW(
        static_cast<DWORD>(std::size(directory)), directory);
    if (length == 0 || length >= std::size(directory)) return {};
    if (::GetTempFileNameW(directory, L"csh", 0, path) == 0) return {};
    return path;
}

bool write_flac_fixture(const std::wstring& path,
                        const std::vector<std::uint8_t>& cuesheet,
                        bool include_cuesheet = true) {
    std::vector<std::uint8_t> bytes{'f', 'L', 'a', 'C'};

    // STREAMINFO is the first metadata block and contains the sample rate and
    // total sample count used to validate native CUESHEET offsets.
    bytes.push_back(include_cuesheet ? 0x00 : 0x80);
    bytes.push_back(0x00);
    bytes.push_back(0x00);
    bytes.push_back(34);
    std::array<std::uint8_t, 34> stream_info{};
    const std::uint64_t packed =
        (static_cast<std::uint64_t>(44100) << 44)
        | (static_cast<std::uint64_t>(1) << 41)
        | (static_cast<std::uint64_t>(15) << 36)
        | static_cast<std::uint64_t>(88200);
    for (std::size_t i = 0; i < 8; ++i) {
        stream_info[10 + i] = static_cast<std::uint8_t>(
            (packed >> ((7 - i) * 8)) & 0xffU);
    }
    bytes.insert(bytes.end(), stream_info.begin(), stream_info.end());

    if (include_cuesheet) {
        bytes.push_back(0x85); // Last metadata block, type 5 (CUESHEET).
        const auto length = static_cast<std::uint32_t>(cuesheet.size());
        bytes.push_back(static_cast<std::uint8_t>((length >> 16) & 0xffU));
        bytes.push_back(static_cast<std::uint8_t>((length >> 8) & 0xffU));
        bytes.push_back(static_cast<std::uint8_t>(length & 0xffU));
        bytes.insert(bytes.end(), cuesheet.begin(), cuesheet.end());
    }
    bytes.insert(bytes.end(), {0xff, 0xf8, 0x00, 0x00}); // Metadata reader must not decode audio.

    HANDLE file = ::CreateFileW(
        path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const bool written = write_all(file, bytes);
    ::FlushFileBuffers(file);
    ::CloseHandle(file);
    return written;
}

void test_parses_cd_da_cuesheet_in_native_sample_units() {
    const auto block = make_cuesheet_block(true);
    const auto result = craybridge::flac::parse_cuesheet_block(block);
    expect(result.success, "valid CD-DA CUESHEET block must parse");
    expect(result.cuesheet.is_cd, "CD-DA flag must be preserved");
    expect(result.cuesheet.tracks.size() == 2,
           "CUESHEET must preserve normal track plus lead-out");
    expect(result.cuesheet.tracks[0].offset_samples == 0,
           "CD-DA track offset must remain an exact sample count");
    expect(result.cuesheet.tracks[0].indexes.size() == 1
               && result.cuesheet.tracks[0].indexes[0].number == 1,
           "CUESHEET index number and position must be preserved");
    expect(result.cuesheet.tracks[1].number == 170,
           "CD-DA lead-out track number must be 170");
}

void test_parses_non_cd_da_offsets_without_rounding_to_cue_frames() {
    const auto block = make_cuesheet_block(false);
    const auto result = craybridge::flac::parse_cuesheet_block(block);
    expect(result.success, "valid non-CD-DA CUESHEET block must parse");
    expect(!result.cuesheet.is_cd, "non-CD-DA flag must be preserved");
    expect(result.cuesheet.tracks[0].offset_samples == 12345,
           "non-CD-DA track offset must retain unaligned sample precision");
    expect(result.cuesheet.tracks[0].indexes[0].offset_samples == 123,
           "non-CD-DA index offset must not be rounded to a 75 Hz frame");
    expect(result.cuesheet.tracks[1].number == 255,
           "non-CD-DA lead-out track number must be 255");
}

void test_rejects_invalid_cd_da_alignment_and_reserved_bits() {
    const auto misaligned = craybridge::flac::parse_cuesheet_block(
        make_cuesheet_block(true, true));
    expect(!misaligned.success,
           "CD-DA track offsets not divisible by 588 samples must be rejected");

    const auto reserved = craybridge::flac::parse_cuesheet_block(
        make_cuesheet_block(true, false, false, true));
    expect(!reserved.success,
           "non-zero reserved bits must be rejected");
}

void test_rejects_wrong_lead_out_track_number() {
    const auto cd = craybridge::flac::parse_cuesheet_block(
        make_cuesheet_block(true, false, true));
    const auto non_cd = craybridge::flac::parse_cuesheet_block(
        make_cuesheet_block(false, false, true));
    expect(!cd.success, "CD-DA CUESHEET with wrong lead-out number must fail");
    expect(!non_cd.success, "non-CD-DA CUESHEET with wrong lead-out number must fail");
}

void test_reads_cuesheet_block_from_flac_without_reading_audio_frames() {
    const auto path = create_temp_flac_path();
    expect(!path.empty(), "temporary FLAC fixture path must be created");
    if (path.empty()) return;

    const bool written = write_flac_fixture(path, make_cuesheet_block(true));
    expect(written, "synthetic FLAC metadata fixture must be written");
    if (written) {
        const auto result = craybridge::flac::read_embedded_cuesheet(path);
        expect(result.status == craybridge::flac::CuesheetReadStatus::Success,
               "native FLAC metadata reader must find the embedded CUESHEET");
        expect(result.cuesheet.sample_rate == 44100,
               "STREAMINFO sample rate must be extracted accurately");
        expect(result.cuesheet.total_samples == 88200,
               "STREAMINFO total sample count must be extracted accurately");
        expect(result.cuesheet.channels == 2,
               "STREAMINFO channel count must be extracted accurately");
        expect(result.cuesheet.bits_per_sample == 16,
               "STREAMINFO bit depth must be extracted accurately");
    }
    ::DeleteFileW(path.c_str());
}

void test_reads_streaminfo_for_flac_without_cuesheet() {
    const auto path = create_temp_flac_path();
    expect(!path.empty(), "temporary no-CUESHEET FLAC fixture path must be created");
    if (path.empty()) return;

    const bool written = write_flac_fixture(path, {}, false);
    expect(written, "synthetic FLAC without a CUESHEET must be written");
    if (written) {
        const auto result = craybridge::flac::read_embedded_cuesheet(path);
        expect(result.status == craybridge::flac::CuesheetReadStatus::NoCuesheet,
               "reader must distinguish a valid FLAC with no CUESHEET");
        expect(result.cuesheet.sample_rate == 44100,
               "no-CUESHEET FLAC must still expose its sample rate");
        expect(result.cuesheet.channels == 2,
               "no-CUESHEET FLAC must still expose its channel count");
        expect(result.cuesheet.bits_per_sample == 16,
               "no-CUESHEET FLAC must still expose its bit depth");
        expect(result.cuesheet.total_samples == 88200,
               "no-CUESHEET FLAC must still expose its total sample count");
    }
    ::DeleteFileW(path.c_str());
}

} // namespace

int run_flac_cuesheet_metadata_tests() {
    test_parses_cd_da_cuesheet_in_native_sample_units();
    test_parses_non_cd_da_offsets_without_rounding_to_cue_frames();
    test_rejects_invalid_cd_da_alignment_and_reserved_bits();
    test_rejects_wrong_lead_out_track_number();
    test_reads_cuesheet_block_from_flac_without_reading_audio_frames();
    test_reads_streaminfo_for_flac_without_cuesheet();

    if (g_failures != 0) {
        std::cerr << g_failures << " FLAC CUESHEET metadata test(s) failed.\n";
        return 1;
    }
    std::cout << "All FLAC CUESHEET metadata tests passed.\n";
    return 0;
}
