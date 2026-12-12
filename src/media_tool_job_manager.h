#pragma once

#include "media_tool_process.h"
#include "flac_cuesheet_transaction.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace craybridge::api {

enum class MediaToolJobSubmitStatus {
    Accepted,
    QueueFull,
    ServiceStopping,
    IdentifierFailure,
    ToolNotVerified,
    InvalidInput,
    InternalError
};

enum class MediaToolJobCancelStatus {
    Cancelled,
    Running,
    AlreadyCompleted,
    NotFound
};

struct MediaToolJobSnapshot {
    std::string id;
    std::string tool_id;
    std::string operation;
    std::string status;
    std::string phase;
    bool has_result = false;
    bool success = false;
    std::string error_code;
    std::string version;
    std::string architecture;
    std::string diagnostic;
    std::uint32_t exit_code = 0;
    std::uint32_t win32_error = 0;
    bool has_exit_code = false;
    bool output_truncated = false;
    bool rollback_attempted = false;
    bool rollback_succeeded = false;
    bool recovery_file_retained = false;
    std::string recovery_file_path;
};

struct VerifiedToolSnapshot {
    std::string tool_id;
    bool verified = false;
    std::string version;
    std::string architecture;
};

class MediaToolJobManager final {
public:
    MediaToolJobManager();
    ~MediaToolJobManager();

    MediaToolJobManager(const MediaToolJobManager&) = delete;
    MediaToolJobManager& operator=(const MediaToolJobManager&) = delete;

    [[nodiscard]] bool start() noexcept;
    void stop() noexcept;

    [[nodiscard]] MediaToolJobSubmitStatus submit_verification(
        tools::ToolId tool,
        std::wstring executable_path,
        std::string& job_id) noexcept;

    [[nodiscard]] MediaToolJobSubmitStatus submit_flac_cuesheet_edit(
        std::wstring playlist_resolved_flac_path,
        std::string proposed_cuesheet_utf8,
        std::string& job_id) noexcept;

    [[nodiscard]] bool query(
        std::string_view job_id,
        MediaToolJobSnapshot& output) const noexcept;

    [[nodiscard]] MediaToolJobCancelStatus cancel(
        std::string_view job_id) noexcept;

    [[nodiscard]] std::vector<VerifiedToolSnapshot> verified_tools() const;

    // Native-only lookup for typed operation adapters. The HTTP API never
    // returns the executable path to JavaScript.
    [[nodiscard]] bool get_verified_executable_path(
        tools::ToolId tool,
        std::wstring& output) const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace craybridge::api
