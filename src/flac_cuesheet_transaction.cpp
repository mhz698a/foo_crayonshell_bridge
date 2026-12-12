#include "flac_cuesheet_transaction.h"

#include "file_creation_time.h"
#include "flac_cuesheet_metadata.h"
#include "media_tool_process.h"

#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace craybridge::flac {
namespace {

constexpr std::size_t kMaximumCueTextBytes = 16 * 1024;
constexpr std::uint64_t kMaximumMetadataBytes = 256ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaximumMetadataBlocks = 4096;
constexpr std::size_t kSha256Bytes = 32;

struct ProtectedBlock {
    std::uint8_t type = 0;
    std::uint32_t length = 0;
    std::array<std::uint8_t, kSha256Bytes> digest{};
};

struct FileSnapshot {
    std::vector<ProtectedBlock> protected_blocks;
    std::size_t padding_count = 0;
    std::uint64_t padding_bytes = 0;
    std::size_t cuesheet_count = 0;
    std::uint32_t cuesheet_length = 0;
    std::array<std::uint8_t, kSha256Bytes> cuesheet_digest{};
    std::uint64_t audio_offset = 0;
    std::uint64_t audio_size = 0;
    std::array<std::uint8_t, kSha256Bytes> audio_digest{};
};

class FileHandle final {
public:
    explicit FileHandle(HANDLE value = INVALID_HANDLE_VALUE) noexcept : value_(value) {}
    ~FileHandle() { if (value_ != INVALID_HANDLE_VALUE) ::CloseHandle(value_); }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
    [[nodiscard]] HANDLE get() const noexcept { return value_; }
    [[nodiscard]] bool valid() const noexcept { return value_ != INVALID_HANDLE_VALUE; }
    HANDLE release() noexcept {
        const HANDLE value = value_;
        value_ = INVALID_HANDLE_VALUE;
        return value;
    }
    void close() noexcept {
        if (value_ != INVALID_HANDLE_VALUE) {
            ::CloseHandle(value_);
            value_ = INVALID_HANDLE_VALUE;
        }
    }
private:
    HANDLE value_;
};

class Sha256 final {
public:
    Sha256() noexcept {
        if (::BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
            error_ = ERROR_GEN_FAILURE;
            return;
        }
        DWORD object_length = 0;
        DWORD returned = 0;
        if (::BCryptGetProperty(
                algorithm_, BCRYPT_OBJECT_LENGTH,
                reinterpret_cast<PUCHAR>(&object_length), sizeof(object_length),
                &returned, 0) < 0 || object_length == 0) {
            error_ = ERROR_GEN_FAILURE;
            return;
        }
        try {
            object_.resize(object_length);
        } catch (...) {
            error_ = ERROR_NOT_ENOUGH_MEMORY;
            return;
        }
        if (::BCryptCreateHash(
                algorithm_, &hash_, object_.data(), object_length,
                nullptr, 0, 0) < 0) {
            error_ = ERROR_GEN_FAILURE;
        }
    }

    ~Sha256() {
        if (hash_) ::BCryptDestroyHash(hash_);
        if (algorithm_) ::BCryptCloseAlgorithmProvider(algorithm_, 0);
    }

    [[nodiscard]] bool valid() const noexcept { return hash_ != nullptr; }
    [[nodiscard]] DWORD error() const noexcept { return error_; }

    bool update(const std::uint8_t* bytes, std::size_t size) noexcept {
        while (size > 0) {
            const ULONG chunk = static_cast<ULONG>(
                (std::min)(size, static_cast<std::size_t>((std::numeric_limits<ULONG>::max)())));
            if (::BCryptHashData(hash_, const_cast<PUCHAR>(bytes), chunk, 0) < 0) {
                error_ = ERROR_GEN_FAILURE;
                return false;
            }
            bytes += chunk;
            size -= chunk;
        }
        return true;
    }

    bool finish(std::array<std::uint8_t, kSha256Bytes>& digest) noexcept {
        if (::BCryptFinishHash(hash_, digest.data(),
                               static_cast<ULONG>(digest.size()), 0) < 0) {
            error_ = ERROR_GEN_FAILURE;
            return false;
        }
        return true;
    }
private:
    BCRYPT_ALG_HANDLE algorithm_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
    std::vector<std::uint8_t> object_;
    DWORD error_ = ERROR_SUCCESS;
};

std::uint32_t read_be24(const std::uint8_t* bytes) noexcept {
    return (static_cast<std::uint32_t>(bytes[0]) << 16)
        | (static_cast<std::uint32_t>(bytes[1]) << 8)
        | static_cast<std::uint32_t>(bytes[2]);
}

bool seek_absolute(HANDLE file, std::uint64_t offset) noexcept {
    if (offset > static_cast<std::uint64_t>((std::numeric_limits<LONGLONG>::max)())) {
        return false;
    }
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    return ::SetFilePointerEx(file, position, nullptr, FILE_BEGIN) != FALSE;
}

bool read_exact(HANDLE file, std::uint8_t* bytes, DWORD size) noexcept {
    DWORD total = 0;
    while (total < size) {
        DWORD received = 0;
        if (!::ReadFile(file, bytes + total, size - total, &received, nullptr)
            || received == 0) {
            return false;
        }
        total += received;
    }
    return true;
}

bool hash_file_region(
    HANDLE file,
    std::uint64_t offset,
    std::uint64_t size,
    std::array<std::uint8_t, kSha256Bytes>& digest,
    DWORD& error) noexcept {
    if (!seek_absolute(file, offset)) {
        error = ::GetLastError();
        return false;
    }

    Sha256 hash;
    if (!hash.valid()) {
        error = hash.error();
        return false;
    }

    std::array<std::uint8_t, 64 * 1024> buffer{};
    std::uint64_t remaining = size;
    while (remaining > 0) {
        const DWORD requested = static_cast<DWORD>(
            (std::min)(remaining, static_cast<std::uint64_t>(buffer.size())));
        if (!read_exact(file, buffer.data(), requested)) {
            error = ::GetLastError();
            return false;
        }
        if (!hash.update(buffer.data(), requested)) {
            error = hash.error();
            return false;
        }
        remaining -= requested;
    }

    if (!hash.finish(digest)) {
        error = hash.error();
        return false;
    }
    error = ERROR_SUCCESS;
    return true;
}

bool is_zero_region(HANDLE file, std::uint64_t offset, std::uint64_t size,
                    DWORD& error) noexcept {
    if (!seek_absolute(file, offset)) {
        error = ::GetLastError();
        return false;
    }
    std::array<std::uint8_t, 64 * 1024> buffer{};
    std::uint64_t remaining = size;
    while (remaining > 0) {
        const DWORD requested = static_cast<DWORD>(
            (std::min)(remaining, static_cast<std::uint64_t>(buffer.size())));
        if (!read_exact(file, buffer.data(), requested)) {
            error = ::GetLastError();
            return false;
        }
        if (!std::all_of(buffer.begin(), buffer.begin() + requested,
                         [](std::uint8_t value) { return value == 0; })) {
            error = ERROR_BAD_FORMAT;
            return false;
        }
        remaining -= requested;
    }
    error = ERROR_SUCCESS;
    return true;
}

bool read_file_snapshot(const std::wstring& path,
                        FileSnapshot& output,
                        DWORD& error) noexcept {
    output = {};
    FileHandle file(::CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr));
    if (!file.valid()) {
        error = ::GetLastError();
        return false;
    }

    LARGE_INTEGER file_size{};
    if (!::GetFileSizeEx(file.get(), &file_size) || file_size.QuadPart < 4) {
        error = ::GetLastError();
        return false;
    }

    std::array<std::uint8_t, 4> marker{};
    if (!seek_absolute(file.get(), 0) || !read_exact(file.get(), marker.data(), 4) ||
        marker != std::array<std::uint8_t, 4>{'f', 'L', 'a', 'C'}) {
        error = ERROR_BAD_FORMAT;
        return false;
    }

    std::uint64_t cursor = 4;
    std::uint64_t metadata_total = 0;
    bool found_streaminfo = false;
    bool last_block = false;
    for (std::size_t block_index = 0;
         block_index < kMaximumMetadataBlocks && !last_block;
         ++block_index) {
        if (cursor > static_cast<std::uint64_t>(file_size.QuadPart) ||
            static_cast<std::uint64_t>(file_size.QuadPart) - cursor < 4) {
            error = ERROR_BAD_FORMAT;
            return false;
        }

        std::array<std::uint8_t, 4> header{};
        if (!seek_absolute(file.get(), cursor) ||
            !read_exact(file.get(), header.data(), 4)) {
            error = ::GetLastError();
            return false;
        }

        last_block = (header[0] & 0x80U) != 0;
        const std::uint8_t type = header[0] & 0x7fU;
        const std::uint32_t length = read_be24(header.data() + 1);
        if (type == 127) {
            error = ERROR_BAD_FORMAT;
            return false;
        }

        const std::uint64_t payload = cursor + 4;
        if (payload > static_cast<std::uint64_t>(file_size.QuadPart) ||
            length > static_cast<std::uint64_t>(file_size.QuadPart) - payload) {
            error = ERROR_BAD_FORMAT;
            return false;
        }
        metadata_total += 4ULL + length;
        if (metadata_total > kMaximumMetadataBytes ||
            metadata_total > static_cast<std::uint64_t>(file_size.QuadPart) - 4ULL) {
            error = ERROR_FILE_TOO_LARGE;
            return false;
        }

        if (block_index == 0) {
            if (type != 0 || length != 34) {
                error = ERROR_BAD_FORMAT;
                return false;
            }
            found_streaminfo = true;
            ProtectedBlock block{};
            block.type = type;
            block.length = length;
            if (!hash_file_region(
                    file.get(), payload, length, block.digest, error)) {
                return false;
            }
            try {
                output.protected_blocks.push_back(block);
            } catch (...) {
                error = ERROR_NOT_ENOUGH_MEMORY;
                return false;
            }
        } else if (type == 5) {
            ++output.cuesheet_count;
            output.cuesheet_length = length;
            if (!hash_file_region(
                    file.get(), payload, length,
                    output.cuesheet_digest, error)) {
                return false;
            }
        } else if (type == 1) {
            ++output.padding_count;
            output.padding_bytes += length;
            if (!is_zero_region(file.get(), payload, length, error)) return false;
        } else {
            ProtectedBlock block{};
            block.type = type;
            block.length = length;
            if (!hash_file_region(
                    file.get(), payload, length, block.digest, error)) {
                return false;
            }
            try {
                output.protected_blocks.push_back(block);
            } catch (...) {
                error = ERROR_NOT_ENOUGH_MEMORY;
                return false;
            }
        }

        cursor = payload + length;
    }

    if (!last_block || !found_streaminfo ||
        cursor > static_cast<std::uint64_t>(file_size.QuadPart) ||
        output.cuesheet_count > 1) {
        error = ERROR_BAD_FORMAT;
        return false;
    }

    output.audio_offset = cursor;
    output.audio_size = static_cast<std::uint64_t>(file_size.QuadPart) - cursor;
    if (!hash_file_region(file.get(), output.audio_offset, output.audio_size,
                          output.audio_digest, error)) {
        return false;
    }

    error = ERROR_SUCCESS;
    return true;
}

bool same_non_cuesheet_content(const FileSnapshot& before,
                               const FileSnapshot& after) noexcept {
    if (before.padding_count != after.padding_count ||
        before.padding_bytes != after.padding_bytes ||
        before.audio_size != after.audio_size ||
        before.protected_blocks.size() != after.protected_blocks.size() ||
        before.audio_digest != after.audio_digest) {
        return false;
    }
    for (std::size_t i = 0; i < before.protected_blocks.size(); ++i) {
        const auto& left = before.protected_blocks[i];
        const auto& right = after.protected_blocks[i];
        if (left.type != right.type ||
            left.length != right.length ||
            left.digest != right.digest) {
            return false;
        }
    }
    return true;
}

bool same_protected_content(const FileSnapshot& before,
                            const FileSnapshot& after) noexcept {
    if (before.cuesheet_count != after.cuesheet_count ||
        !same_non_cuesheet_content(before, after)) {
        return false;
    }
    if (before.cuesheet_count == 0) return true;
    return before.cuesheet_length == after.cuesheet_length &&
        before.cuesheet_digest == after.cuesheet_digest;
}

std::wstring parent_directory(const std::wstring& path) {
    const auto separator = path.find_last_of(L"\\/");
    return separator == std::wstring::npos
        ? std::wstring{}
        : path.substr(0, separator + 1);
}

bool reserve_unique_sibling(const std::wstring& source,
                            std::wstring_view suffix,
                            std::wstring& output) noexcept {
    try {
        const auto directory = parent_directory(source);
        if (directory.empty()) return false;
        for (unsigned attempt = 0; attempt < 16; ++attempt) {
            std::array<std::uint8_t, 16> random{};
            if (::BCryptGenRandom(nullptr, random.data(),
                    static_cast<ULONG>(random.size()),
                    BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
                return false;
            }
            constexpr wchar_t hex[] = L"0123456789abcdef";
            std::wstring name = L".crayonshell-";
            name.reserve(64 + suffix.size());
            for (const auto byte : random) {
                name.push_back(hex[(byte >> 4) & 0x0f]);
                name.push_back(hex[byte & 0x0f]);
            }
            name.append(suffix);
            output = directory + name;
            const DWORD attributes = ::GetFileAttributesW(output.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES &&
                ::GetLastError() == ERROR_FILE_NOT_FOUND) {
                return true;
            }
        }
        output.clear();
        return false;
    } catch (...) {
        output.clear();
        return false;
    }
}

bool write_all(HANDLE file, std::string_view text, DWORD& error) noexcept {
    std::size_t offset = 0;
    while (offset < text.size()) {
        const DWORD requested = static_cast<DWORD>(
            (std::min)(text.size() - offset,
                       static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
        DWORD written = 0;
        if (!::WriteFile(file, text.data() + offset, requested, &written, nullptr)
            || written == 0) {
            error = ::GetLastError();
            return false;
        }
        offset += written;
    }
    if (!::FlushFileBuffers(file)) {
        error = ::GetLastError();
        return false;
    }
    error = ERROR_SUCCESS;
    return true;
}

bool write_temp_cuesheet(const std::wstring& path,
                         std::string_view text,
                         DWORD& error) noexcept {
    FileHandle file(::CreateFileW(
        path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_TEMPORARY, nullptr));
    if (!file.valid()) {
        error = ::GetLastError();
        return false;
    }
    return write_all(file.get(), text, error);
}

bool is_valid_utf8(std::string_view text) noexcept {
    if (text.empty() || text.size() > kMaximumCueTextBytes ||
        text.find('\0') != std::string_view::npos ||
        text.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        return false;
    }
    return ::MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0) > 0;
}

bool normalize_cue_lines(std::string_view input,
                         std::vector<std::string>& output) {
    output.clear();
    std::size_t offset = 0;
    std::size_t file_directives = 0;

    while (offset <= input.size()) {
        const auto end = input.find_first_of("\r\n", offset);
        auto line = input.substr(
            offset, end == std::string_view::npos ? input.size() - offset : end - offset);
        offset = end == std::string_view::npos
            ? input.size() + 1
            : end + ((input[end] == '\r' && end + 1 < input.size() &&
                      input[end + 1] == '\n') ? 2 : 1);

        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
            line.remove_prefix(1);
        }
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) {
            line.remove_suffix(1);
        }
        if (line.empty()) continue;

        const auto split = line.find_first_of(" \t");
        std::string keyword(line.substr(0, split));
        std::transform(keyword.begin(), keyword.end(), keyword.begin(),
            [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
        auto rest = split == std::string_view::npos
            ? std::string_view{}
            : line.substr(split + 1);
        while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) {
            rest.remove_prefix(1);
        }

        if (keyword == "FILE") {
            ++file_directives;
            if (file_directives != 1) return false;

            std::string_view type;
            if (!rest.empty() && rest.front() == '"') {
                const auto quote = rest.find('"', 1);
                if (quote == std::string_view::npos) return false;
                rest.remove_prefix(quote + 1);
                while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) {
                    rest.remove_prefix(1);
                }
                type = rest;
            } else {
                const auto name_end = rest.find_first_of(" \t");
                if (name_end == std::string_view::npos) return false;
                rest.remove_prefix(name_end);
                while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) {
                    rest.remove_prefix(1);
                }
                type = rest;
            }
            std::string file_type(type);
            std::transform(file_type.begin(), file_type.end(), file_type.begin(),
                [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
            if (file_type != "WAVE" && file_type != "BINARY"
                && file_type != "FLAC") return false;
            // FILE path/type are not stored in the native FLAC CUESHEET block.
            output.emplace_back("FILE <SOURCE>");
            continue;
        }

        // Normalize directive keyword and insignificant whitespace, but keep
        // quoted values intact so comments/titles and flags remain comparable.
        std::string canonical = keyword;
        if (!rest.empty()) {
            canonical.push_back(' ');
            bool in_quotes = false;
            bool pending_space = false;
            for (const char ch : rest) {
                if (ch == '"') {
                    if (pending_space && !canonical.empty() && canonical.back() != ' ') {
                        canonical.push_back(' ');
                    }
                    pending_space = false;
                    in_quotes = !in_quotes;
                    canonical.push_back(ch);
                } else if (!in_quotes && (ch == ' ' || ch == '\t')) {
                    pending_space = true;
                } else {
                    if (pending_space && !canonical.empty() && canonical.back() != ' ') {
                        canonical.push_back(' ');
                    }
                    pending_space = false;
                    canonical.push_back(ch);
                }
            }
        }
        output.push_back(std::move(canonical));
    }
    return file_directives == 1;
}

bool same_cue_text(std::string_view proposed,
                   std::string_view exported) {
    std::vector<std::string> left;
    std::vector<std::string> right;
    return normalize_cue_lines(proposed, left) &&
           normalize_cue_lines(exported, right) &&
           left == right;
}

bool same_required_timestamps(const file_time::FileTimestamps& left,
                              const file_time::FileTimestamps& right) noexcept {
    return left.creation_time && right.creation_time &&
           left.last_access_time && right.last_access_time &&
           left.last_write_time && right.last_write_time &&
           left.creation_time == right.creation_time &&
           left.last_access_time == right.last_access_time &&
           left.last_write_time == right.last_write_time;
}

bool restore_timestamp_snapshot(const std::wstring& path,
                                const file_time::FileTimestamps& timestamps,
                                DWORD& error) noexcept {
    if (!timestamps.creation_time || !timestamps.last_access_time ||
        !timestamps.last_write_time) {
        error = ERROR_INVALID_DATA;
        return false;
    }
    file_time::TimestampUpdate update{};
    update.creation_time = timestamps.creation_time;
    update.last_access_time = timestamps.last_access_time;
    update.last_write_time = timestamps.last_write_time;
    const auto written = file_time::write_file_timestamps(path, update);
    if (!written.success || !written.readback_success ||
        !same_required_timestamps(timestamps, written.timestamps)) {
        error = written.success
            ? (written.readback_error != ERROR_SUCCESS
                ? written.readback_error : ERROR_INVALID_DATA)
            : written.win32_error;
        return false;
    }
    error = ERROR_SUCCESS;
    return true;
}

bool same_file_snapshot(const std::wstring& path,
                        const FileSnapshot& expected,
                        DWORD& error) noexcept {
    FileSnapshot actual{};
    if (!read_file_snapshot(path, actual, error)) return false;
    if (!same_protected_content(expected, actual) ||
        expected.cuesheet_length != actual.cuesheet_length ||
        expected.cuesheet_digest != actual.cuesheet_digest) {
        error = ERROR_INVALID_DATA;
        return false;
    }
    error = ERROR_SUCCESS;
    return true;
}

void delete_if_exists(const std::wstring& path) noexcept {
    if (!path.empty()) ::DeleteFileW(path.c_str());
}

bool path_to_utf8(const std::wstring& path, std::string& output) noexcept {
    output.clear();
    if (path.empty() ||
        path.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        return false;
    }
    const int required = ::WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, path.data(),
        static_cast<int>(path.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) return false;
    try {
        output.resize(static_cast<std::size_t>(required));
    } catch (...) {
        output.clear();
        return false;
    }
    const int converted = ::WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, path.data(),
        static_cast<int>(path.size()), output.data(), required,
        nullptr, nullptr);
    if (converted != required) {
        output.clear();
        return false;
    }
    return true;
}

struct TemporaryFiles {
    std::wstring temporary_flac;
    std::wstring temporary_cue;
    std::wstring backup_flac;
    std::wstring recovery_backup;
    std::wstring failed_replacement;
    bool retain_backup = false;

    ~TemporaryFiles() {
        delete_if_exists(temporary_flac);
        delete_if_exists(temporary_cue);
        delete_if_exists(failed_replacement);
        if (!retain_backup) {
            delete_if_exists(backup_flac);
            delete_if_exists(recovery_backup);
        }
    }
};

} // namespace

CuesheetWriteResult write_cd_da_cuesheet_transaction(
    const std::wstring& verified_metaflac_path,
    const std::wstring& playlist_resolved_flac_path,
    const std::string& proposed_cuesheet_utf8) noexcept {
    CuesheetWriteResult result{};
    TemporaryFiles temporary_files;
    auto& temporary_flac = temporary_files.temporary_flac;
    auto& temporary_cue = temporary_files.temporary_cue;
    auto& backup_flac = temporary_files.backup_flac;
    auto& failed_replacement = temporary_files.failed_replacement;

    const auto fail = [&result](const char* code, const char* message,
                                DWORD error = ERROR_SUCCESS) {
        result.error_code = code;
        result.diagnostic = message;
        result.win32_error = error;
    };

    try {
        if (verified_metaflac_path.empty() ||
            playlist_resolved_flac_path.empty() ||
            !is_valid_utf8(proposed_cuesheet_utf8)) {
            fail("FLAC_CUESHEET_INPUT_INVALID",
                 "The verified metaflac path, playlist FLAC path or proposed UTF-8 CUESHEET is invalid.",
                 ERROR_INVALID_PARAMETER);
            return result;
        }

        // Lock the selected file before capturing dates or metadata. Reads
        // and the complete transaction must not race another writer.
        FileHandle source_lock(::CreateFileW(
            playlist_resolved_flac_path.c_str(),
            GENERIC_READ | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr));
        if (!source_lock.valid()) {
            fail("FLAC_CUESHEET_FILE_BUSY",
                 "The selected FLAC file is locked for writing by another process.",
                 ::GetLastError());
            return result;
        }

        const auto original_cuesheet =
            read_embedded_cuesheet(playlist_resolved_flac_path);
        const bool has_original_cuesheet =
            original_cuesheet.status == CuesheetReadStatus::Success;
        if (!has_original_cuesheet &&
            original_cuesheet.status != CuesheetReadStatus::NoCuesheet) {
            fail("FLAC_CUESHEET_NOT_AVAILABLE",
                 "The selected FLAC does not have a valid readable CUESHEET state.",
                 original_cuesheet.win32_error);
            return result;
        }

        const auto& original_stream = original_cuesheet.cuesheet;
        const bool cd_da_stream =
            original_stream.sample_rate == 44100 &&
            (original_stream.channels == 1 || original_stream.channels == 2) &&
            original_stream.bits_per_sample == 16 &&
            original_stream.total_samples > 0 &&
            original_stream.total_samples % 588U == 0;
        if (!cd_da_stream ||
            (has_original_cuesheet && !original_stream.is_cd)) {
            fail("FLAC_NON_CDDA_WRITE_UNSUPPORTED",
                 "CUESHEET import requires a 44.1 kHz, 16-bit mono/stereo CD-DA FLAC stream with frame-aligned sample count.",
                 ERROR_NOT_SUPPORTED);
            return result;
        }

        file_time::TimestampQueryResult original_times =
            file_time::query_file_timestamps(playlist_resolved_flac_path);
        if (!original_times.success ||
            !original_times.timestamps.creation_time ||
            !original_times.timestamps.last_access_time ||
            !original_times.timestamps.last_write_time) {
            fail("FLAC_CUESHEET_TIMESTAMPS_UNAVAILABLE",
                 "The three writable Windows file timestamps could not be captured before the CUESHEET edit.",
                 original_times.win32_error == ERROR_SUCCESS
                    ? ERROR_INVALID_DATA : original_times.win32_error);
            return result;
        }

        FileSnapshot original_snapshot{};
        DWORD win32_error = ERROR_SUCCESS;
        if (!read_file_snapshot(
                playlist_resolved_flac_path, original_snapshot, win32_error)) {
            fail("FLAC_CUESHEET_SNAPSHOT_FAILED",
                 "The original FLAC metadata and audio stream could not be fingerprinted.",
                 win32_error);
            return result;
        }

        if (!reserve_unique_sibling(
                playlist_resolved_flac_path, L".csh-tmp.flac", temporary_flac) ||
            !reserve_unique_sibling(
                playlist_resolved_flac_path, L".csh-import.cue", temporary_cue) ||
            !reserve_unique_sibling(
                playlist_resolved_flac_path, L".csh-backup.flac", backup_flac) ||
            !reserve_unique_sibling(
                playlist_resolved_flac_path, L".csh-recovery.flac", temporary_files.recovery_backup) ||
            !reserve_unique_sibling(
                playlist_resolved_flac_path, L".csh-failed.flac", failed_replacement)) {
            fail("FLAC_CUESHEET_TEMP_PATH_FAILED",
                 "A same-volume temporary path could not be created.",
                 ERROR_NOT_ENOUGH_MEMORY);
            return result;
        }

        if (!::CopyFileW(playlist_resolved_flac_path.c_str(),
                         temporary_flac.c_str(), TRUE)) {
            fail("FLAC_CUESHEET_TEMP_COPY_FAILED",
                 "The original FLAC file could not be copied to a same-volume temporary file.",
                 ::GetLastError());
            return result;
        }

        if (!write_temp_cuesheet(
                temporary_cue, proposed_cuesheet_utf8, win32_error)) {
            fail("FLAC_CUESHEET_TEMP_WRITE_FAILED",
                 "The proposed CUESHEET could not be written to a temporary UTF-8 file.",
                 win32_error);
            return result;
        }

        const auto imported = tools::import_flac_cuesheet_to_temporary_file(
            verified_metaflac_path,
            temporary_flac,
            temporary_cue,
            has_original_cuesheet);
        if (!imported.success) {
            fail(imported.error_code.c_str(),
                 imported.diagnostic.c_str(), imported.win32_error);
            return result;
        }

        const auto proposed_native = read_embedded_cuesheet(temporary_flac);
        const std::uint64_t expected_lead_in = has_original_cuesheet
            ? original_stream.lead_in_samples
            : 88200ULL;
        if (proposed_native.status != CuesheetReadStatus::Success ||
            !proposed_native.cuesheet.is_cd ||
            proposed_native.cuesheet.sample_rate != original_stream.sample_rate ||
            proposed_native.cuesheet.channels != original_stream.channels ||
            proposed_native.cuesheet.bits_per_sample != original_stream.bits_per_sample ||
            proposed_native.cuesheet.total_samples != original_stream.total_samples ||
            proposed_native.cuesheet.lead_in_samples != expected_lead_in) {
            fail("FLAC_CUESHEET_ROUNDTRIP_INVALID",
                 "The imported CUESHEET did not preserve the FLAC stream identity and CD-DA constraints.",
                 proposed_native.win32_error == ERROR_SUCCESS
                    ? ERROR_INVALID_DATA : proposed_native.win32_error);
            return result;
        }

        const auto exported = tools::export_flac_cuesheet(
            verified_metaflac_path, temporary_flac);
        if (!exported.success ||
            !same_cue_text(proposed_cuesheet_utf8, exported.cuesheet)) {
            fail("FLAC_CUESHEET_ROUNDTRIP_MISMATCH",
                 "The CUESHEET exported after import does not match the proposed structure.",
                 exported.win32_error == ERROR_SUCCESS
                    ? ERROR_INVALID_DATA : exported.win32_error);
            return result;
        }

        FileSnapshot temporary_snapshot{};
        if (!read_file_snapshot(temporary_flac, temporary_snapshot, win32_error) ||
            temporary_snapshot.cuesheet_count != 1 ||
            !same_non_cuesheet_content(original_snapshot, temporary_snapshot)) {
            fail("FLAC_CUESHEET_PROTECTED_DATA_CHANGED",
                 "The temporary FLAC changed the audio stream or a protected metadata block, including SEEKTABLE.",
                 win32_error == ERROR_SUCCESS ? ERROR_INVALID_DATA : win32_error);
            return result;
        }

        FileSnapshot current_source_snapshot{};
        if (!read_file_snapshot(
                playlist_resolved_flac_path, current_source_snapshot, win32_error) ||
            !same_protected_content(original_snapshot, current_source_snapshot)) {
            fail("FLAC_CUESHEET_SOURCE_CHANGED",
                 "The original FLAC changed while the CUESHEET transaction was being prepared.",
                 win32_error == ERROR_SUCCESS ? ERROR_INVALID_DATA : win32_error);
            return result;
        }

        if (!restore_timestamp_snapshot(
                temporary_flac, original_times.timestamps, win32_error)) {
            fail("FLAC_CUESHEET_TEMP_TIMESTAMPS_FAILED",
                 "The three original Windows file timestamps could not be restored and read back on the temporary FLAC.",
                 win32_error);
            return result;
        }

        FileSnapshot final_source_snapshot{};
        if (!read_file_snapshot(
                playlist_resolved_flac_path, final_source_snapshot, win32_error) ||
            !same_protected_content(original_snapshot, final_source_snapshot)) {
            fail("FLAC_CUESHEET_SOURCE_CHANGED",
                 "The original FLAC changed immediately before the atomic replacement.",
                 win32_error == ERROR_SUCCESS ? ERROR_INVALID_DATA : win32_error);
            return result;
        }

        if (!::ReplaceFileW(
                playlist_resolved_flac_path.c_str(),
                temporary_flac.c_str(),
                backup_flac.c_str(),
                REPLACEFILE_WRITE_THROUGH,
                nullptr,
                nullptr)) {
            fail("FLAC_CUESHEET_REPLACE_FAILED",
                 "Windows could not atomically replace the original FLAC file.",
                 ::GetLastError());
            return result;
        }
        temporary_files.retain_backup = true;
        source_lock.close();

        const auto committed_times =
            file_time::query_file_timestamps(playlist_resolved_flac_path);
        const bool timestamps_ok = committed_times.success &&
            same_required_timestamps(original_times.timestamps,
                                      committed_times.timestamps);
        const bool metadata_ok = same_file_snapshot(
            playlist_resolved_flac_path, temporary_snapshot, win32_error);

        if (!timestamps_ok || !metadata_ok) {
            result.rollback_attempted = true;
            DWORD rollback_error = ERROR_SUCCESS;
            if (!timestamps_ok) {
                restore_timestamp_snapshot(
                    playlist_resolved_flac_path,
                    original_times.timestamps,
                    win32_error);
            }

            if (!::CopyFileW(backup_flac.c_str(),
                              temporary_files.recovery_backup.c_str(), TRUE)) {
                rollback_error = ::GetLastError();
            } else if (::ReplaceFileW(
                    playlist_resolved_flac_path.c_str(),
                    backup_flac.c_str(),
                    failed_replacement.c_str(),
                    REPLACEFILE_WRITE_THROUGH,
                    nullptr,
                    nullptr)) {
                result.rollback_succeeded =
                    same_file_snapshot(
                        playlist_resolved_flac_path,
                        original_snapshot,
                        rollback_error);
                if (result.rollback_succeeded) {
                    result.rollback_succeeded = restore_timestamp_snapshot(
                        playlist_resolved_flac_path,
                        original_times.timestamps,
                        rollback_error);
                }
            } else {
                rollback_error = ::GetLastError();
            }
            result.rollback_error = static_cast<std::uint32_t>(rollback_error);

            if (result.rollback_succeeded) {
                temporary_files.retain_backup = false;
            }
            result.recovery_file_retained = !result.rollback_succeeded;
            if (result.recovery_file_retained) {
                const auto& retained_path =
                    ::GetFileAttributesW(temporary_files.recovery_backup.c_str()) != INVALID_FILE_ATTRIBUTES
                        ? temporary_files.recovery_backup
                        : backup_flac;
                path_to_utf8(retained_path, result.recovery_file_path);
            }
            result.error_code = result.rollback_succeeded
                ? "FLAC_CUESHEET_COMMIT_ROLLED_BACK"
                : "FLAC_CUESHEET_ROLLBACK_FAILED";
            result.diagnostic = result.rollback_succeeded
                ? "Post-commit verification failed; the original FLAC was restored."
                : "Post-commit verification failed and automatic rollback could not be confirmed. Preserve the backup file for manual recovery.";
            result.win32_error = timestamps_ok
                ? (win32_error == ERROR_SUCCESS
                    ? ERROR_INVALID_DATA : win32_error)
                : (committed_times.win32_error == ERROR_SUCCESS
                    ? ERROR_INVALID_DATA : committed_times.win32_error);
            return result;
        }

        result.success = true;
        result.error_code.clear();
        result.diagnostic = "The FLAC CUESHEET was imported, verified and committed atomically.";
        delete_if_exists(backup_flac);
        delete_if_exists(temporary_files.recovery_backup);
        temporary_files.retain_backup = false;
        return result;
    } catch (...) {
        fail("FLAC_CUESHEET_TRANSACTION_INTERNAL_ERROR",
             "The Bridge could not complete the FLAC CUESHEET transaction.",
             ERROR_NOT_ENOUGH_MEMORY);
        return result;
    }

    return result;
}

} // namespace craybridge::flac
