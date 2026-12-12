#pragma once

#include <cstdint>
#include <string>

namespace craybridge::flac {

struct CuesheetWriteResult {
    bool success = false;
    bool rollback_attempted = false;
    bool rollback_succeeded = false;
    bool recovery_file_retained = false;
    std::string recovery_file_path;
    std::string error_code;
    std::string diagnostic;
    std::uint32_t win32_error = 0;
    std::uint32_t rollback_error = 0;
};

// Transactional CD-DA CUESHEET update. The file path must originate from a
// foobar2000 playlist row, and metaflac must already be verified by the Bridge.
// Non-CD-DA CUESHEETs are deliberately rejected because the CUE text interface
// cannot represent all sample offsets without rounding.
[[nodiscard]] CuesheetWriteResult write_cd_da_cuesheet_transaction(
    const std::wstring& verified_metaflac_path,
    const std::wstring& playlist_resolved_flac_path,
    const std::string& proposed_cuesheet_utf8) noexcept;

} // namespace craybridge::flac
