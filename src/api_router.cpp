#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <SDK/foobar2000.h>

#include "api_router.h"

#include "api_route_parser.h"
#include "file_creation_time.h"
#include "playlist_item_creation_time.h"
#include "timestamp_update_json.h"
#include "tool_verification_json.h"
#include "media_tool_process.h"
#include "volume_identity.h"
#include "mp3_id3_chapters.h"
#include "flac_cuesheet_metadata.h"
#include "flac_cuesheet_update_json.h"
#include "version.h"

#include <Windows.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace craybridge::api {
namespace {

constexpr auto kMainThreadDispatchTimeout = std::chrono::milliseconds(1500);

std::string make_error_body(std::string_view code,
                            std::string_view message) {
    return std::string("{\"success\":false,\"error\":{\"code\":\"") +
        std::string(code) + "\",\"message\":\"" +
        std::string(message) + "\"}}";
}


http::HttpResponse error_response(unsigned int status,
                                  std::string_view code,
                                  std::string_view message) {
    return {status, make_error_body(code, message)};
}

std::string timestamp_field(
    std::string_view name,
    const std::optional<std::uint64_t>& value,
    bool writable) {
    std::string output;
    output.reserve(160);
    output += "\"";
    output.append(name);
    output += "\":{\"supported\":true,\"readable\":";
    output += value.has_value() ? "true" : "false";
    output += ",\"writable\":";
    output += writable ? "true" : "false";

    if (value.has_value()) {
        output += ",\"unixMilliseconds\":";
        output += std::to_string(*value);
    } else {
        output += ",\"errorCode\":\"TIMESTAMP_UNAVAILABLE\"";
    }

    output += "}";
    return output;
}

void append_optional_timestamp(std::string& output,
                               std::string_view name,
                               const std::optional<std::uint64_t>& value,
                               bool& first) {
    if (!value.has_value()) return;
    if (!first) output += ",";
    first = false;
    output += "\"";
    output.append(name);
    output += "\":";
    output += std::to_string(*value);
}

std::string requested_timestamps_json(
    const file_time::TimestampUpdate& update) {
    std::string output = "{";
    bool first = true;
    append_optional_timestamp(output, "creationTime",
                              update.creation_time, first);
    append_optional_timestamp(output, "lastAccessTime",
                              update.last_access_time, first);
    append_optional_timestamp(output, "lastWriteTime",
                              update.last_write_time, first);
    output += "}";
    return output;
}

std::string actual_timestamps_json(
    const file_time::FileTimestamps& timestamps) {
    std::string output = "{";
    bool first = true;
    append_optional_timestamp(output, "creationTime",
                              timestamps.creation_time, first);
    append_optional_timestamp(output, "lastAccessTime",
                              timestamps.last_access_time, first);
    append_optional_timestamp(output, "lastWriteTime",
                              timestamps.last_write_time, first);
    append_optional_timestamp(output, "changeTime",
                              timestamps.change_time, first);
    output += "}";
    return output;
}

struct MainThreadResolveState {
    std::mutex mutex;
    std::condition_variable condition;
    bool cancelled = false;
    bool completed = false;
    playlist::ItemPathResult result;
};

enum class ResolveDispatchState {
    Completed,
    TimedOut,
    ShuttingDown
};

struct ResolveDispatchResult {
    ResolveDispatchState state = ResolveDispatchState::TimedOut;
    playlist::ItemPathResult item;
};

ResolveDispatchResult resolve_playlist_item_on_main_thread(
    std::uint64_t playlist_index,
    std::uint64_t item_index) {
    if (core_api::is_shutting_down() ||
        !core_api::are_services_available()) {
        return {ResolveDispatchState::ShuttingDown, {}};
    }

    auto state = std::make_shared<MainThreadResolveState>();

    try {
        fb2k::inMainThread([state, playlist_index, item_index] {
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                if (state->cancelled) return;
            }

            playlist::ItemPathResult result{};
            try {
                if (playlist_index > static_cast<std::uint64_t>(
                        (std::numeric_limits<t_size>::max)()) ||
                    item_index > static_cast<std::uint64_t>(
                        (std::numeric_limits<t_size>::max)())) {
                    result.win32_error = ERROR_INVALID_PARAMETER;
                } else {
                    result = playlist::resolve_item_path(
                        static_cast<std::size_t>(playlist_index),
                        static_cast<std::size_t>(item_index));
                }
            } catch (...) {
                result.win32_error = ERROR_GEN_FAILURE;
            }

            {
                std::lock_guard<std::mutex> lock(state->mutex);
                if (state->cancelled) return;
                state->result = std::move(result);
                state->completed = true;
            }
            state->condition.notify_one();
        });
    } catch (...) {
        return {ResolveDispatchState::ShuttingDown, {}};
    }

    std::unique_lock<std::mutex> lock(state->mutex);
    if (!state->condition.wait_for(
            lock,
            kMainThreadDispatchTimeout,
            [&state] { return state->completed || state->cancelled; })) {
        // If the SDK callback is still queued, it becomes a no-op on dequeue.
        state->cancelled = true;
        return {ResolveDispatchState::TimedOut, {}};
    }

    if (!state->completed) {
        return {ResolveDispatchState::ShuttingDown, {}};
    }

    return {ResolveDispatchState::Completed, std::move(state->result)};
}

http::HttpResponse resolve_error_response(const ResolveDispatchResult& resolved) {
    if (resolved.state == ResolveDispatchState::TimedOut) {
        return error_response(
            503, "SDK_DISPATCH_TIMEOUT",
            "foobar2000 did not process the playlist lookup before the deadline.");
    }

    if (resolved.state == ResolveDispatchState::ShuttingDown) {
        return error_response(
            503, "SERVICE_STOPPING",
            "foobar2000 is shutting down or its SDK services are unavailable.");
    }

    switch (resolved.item.win32_error) {
    case ERROR_NOT_FOUND:
        return error_response(
            404, "INVALID_PLAYLIST_INDEX",
            "The requested playlist does not exist.");

    case ERROR_INVALID_INDEX:
        return error_response(
            404, "INVALID_ITEM_INDEX",
            "The requested item does not exist in the playlist.");

    case ERROR_INVALID_PARAMETER:
        return error_response(
            400, "INVALID_PLAYLIST_COORDINATES",
            "The playlist or item index is outside the supported range.");

    case ERROR_NOT_SUPPORTED:
        return error_response(
            422, "ITEM_HAS_NO_NATIVE_PATH",
            "The selected playlist item has no native Windows file path. File attributes are unavailable for streams and virtual locations.");

    case ERROR_INVALID_THREAD_ID:
        return error_response(
            500, "SDK_THREAD_VIOLATION",
            "The playlist lookup was not executed on the foobar2000 main thread.");

    default:
        return error_response(
            500, "PLAYLIST_LOOKUP_FAILED",
            "foobar2000 could not resolve the requested playlist item.");
    }
}

http::HttpResponse filesystem_error_response(DWORD error,
                                             bool writing) {
    unsigned int status = 500;
    std::string_view code = writing
        ? "FILE_METADATA_WRITE_FAILED"
        : "FILE_METADATA_READ_FAILED";
    std::string_view message = writing
        ? "Windows could not update the media file attributes."
        : "Windows could not read the media file attributes.";

    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        status = 404;
        code = "FILE_NOT_FOUND";
        message = "The media file referenced by the playlist item was not found.";
        break;

    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
        status = 403;
        code = "FILE_ACCESS_DENIED";
        message = "Windows denied access to the media file attributes.";
        break;

    case ERROR_DIRECTORY:
        status = 422;
        code = "ITEM_NOT_SUPPORTED";
        message = "The selected playlist item does not resolve to a media file.";
        break;

    case ERROR_NOT_SUPPORTED:
        status = 422;
        code = writing
            ? "TIMESTAMP_FIELD_NOT_WRITABLE"
            : "FILE_METADATA_NOT_SUPPORTED";
        message = writing
            ? "The requested Windows timestamp field cannot be written."
            : "The file system does not support reading these media file attributes.";
        break;

    case ERROR_INVALID_PARAMETER:
    case ERROR_ARITHMETIC_OVERFLOW:
        if (writing) {
            status = 400;
            code = "INVALID_TIMESTAMP";
            message = "A timestamp value is outside the supported Windows FILETIME range.";
        }
        break;

    default:
        break;
    }

    // Preserve the native Windows error code without returning the physical
    // path. This distinguishes unsupported providers, offline files and other
    // file-system failures that otherwise collapse into one generic message.
    std::string body =
        "{\"success\":false,\"error\":{\"code\":\"" +
        std::string(code) + "\",\"message\":\"" +
        std::string(message) + "\",\"win32Error\":";
    body += std::to_string(error);
    body += "}}";
    return {status, std::move(body)};
}

bool header_name_equals(std::string_view left,
                        std::string_view right) noexcept {
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
        char a = left[i];
        char b = right[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

std::string json_quote(std::string_view value) {
    std::string output;
    output.reserve(value.size() + 2);
    output.push_back('"');
    constexpr char hex[] = "0123456789abcdef";
    for (const unsigned char ch : value) {
        switch (ch) {
        case '"': output += "\\\""; break;
        case '\\': output += "\\\\"; break;
        case '\b': output += "\\b"; break;
        case '\f': output += "\\f"; break;
        case '\n': output += "\\n"; break;
        case '\r': output += "\\r"; break;
        case '\t': output += "\\t"; break;
        default:
            if (ch < 0x20U) {
                output += "\\u00";
                output.push_back(hex[(ch >> 4U) & 0x0fU]);
                output.push_back(hex[ch & 0x0fU]);
            } else {
                output.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    output.push_back('"');
    return output;
}

std::string optional_u32_json(
    const std::optional<std::uint32_t>& value) {
    return value.has_value() ? std::to_string(*value) : "null";
}

bool is_mp3_path(const std::wstring& path) noexcept {
    const auto separator = path.find_last_of(L"\\/");
    const auto dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos ||
        (separator != std::wstring::npos && dot < separator)) {
        return false;
    }
    const auto extension = path.substr(dot);
    return extension.size() == 4
        && extension[0] == L'.'
        && (extension[1] == L'm' || extension[1] == L'M')
        && (extension[2] == L'p' || extension[2] == L'P')
        && extension[3] == L'3';
}


bool is_flac_path(const std::wstring& path) noexcept {
    const auto separator = path.find_last_of(L"\\/");
    const auto dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos ||
        (separator != std::wstring::npos && dot < separator)) {
        return false;
    }
    const auto extension = path.substr(dot);
    return extension.size() == 5
        && extension[0] == L'.'
        && (extension[1] == L'f' || extension[1] == L'F')
        && (extension[2] == L'l' || extension[2] == L'L')
        && (extension[3] == L'a' || extension[3] == L'A')
        && (extension[4] == L'c' || extension[4] == L'C');
}

http::HttpResponse mp3_read_file_error(const id3::ChapterReadResult& result) {
    unsigned int status = 500;
    std::string_view code = "MP3_CHAPTER_READ_FAILED";
    std::string_view message = "Windows could not read the MP3 ID3v2 chapter tag.";

    if (result.win32_error == ERROR_FILE_NOT_FOUND ||
        result.win32_error == ERROR_PATH_NOT_FOUND) {
        status = 404;
        code = "FILE_NOT_FOUND";
        message = "The selected MP3 file no longer exists.";
    } else if (result.win32_error == ERROR_ACCESS_DENIED ||
               result.win32_error == ERROR_SHARING_VIOLATION) {
        status = 403;
        code = "FILE_ACCESS_DENIED";
        message = "Windows denied read access to the selected MP3 file.";
    }

    std::string body =
        "{\"success\":false,\"error\":{\"code\":"
        + json_quote(code) + ",\"message\":"
        + json_quote(message) + ",\"win32Error\":"
        + std::to_string(result.win32_error) + "}}";
    return {status, std::move(body)};
}

bool has_json_content_type(const http::Request& request) noexcept {
    const http::Header* content_type = nullptr;
    for (const auto& header : request.headers) {
        if (!header_name_equals(header.name, "content-type")) continue;
        if (content_type != nullptr) return false;
        content_type = &header;
    }

    if (content_type == nullptr) return false;

    std::string value = content_type->value;
    while (!value.empty() &&
           (value.back() == ' ' || value.back() == '\t')) {
        value.pop_back();
    }
    std::size_t begin = 0;
    while (begin < value.size() &&
           (value[begin] == ' ' || value[begin] == '\t')) {
        ++begin;
    }
    value.erase(0, begin);

    for (auto& ch : value) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }

    return value == "application/json" ||
           value == "application/json; charset=utf-8";
}

http::HttpResponse timestamp_json_error(
    TimestampUpdateJsonError error) {
    switch (error) {
    case TimestampUpdateJsonError::UnknownField:
        return error_response(
            400, "UNKNOWN_TIMESTAMP_FIELD",
            "Only creationTime, lastAccessTime and lastWriteTime are accepted.");

    case TimestampUpdateJsonError::DuplicateField:
        return error_response(
            400, "DUPLICATE_TIMESTAMP_FIELD",
            "Each timestamp field may appear only once.");

    case TimestampUpdateJsonError::UnsupportedField:
        return error_response(
            422, "TIMESTAMP_FIELD_NOT_WRITABLE",
            "Windows ChangeTime is read-only and cannot be changed by this API.");

    case TimestampUpdateJsonError::InvalidTimestamp:
        return error_response(
            422, "INVALID_TIMESTAMP",
            "Timestamp values must be unsigned Unix milliseconds within the Windows FILETIME range.");

    case TimestampUpdateJsonError::InvalidJson:
    case TimestampUpdateJsonError::None:
    default:
        return error_response(
            400, "INVALID_JSON_BODY",
            "The request body must be a JSON object containing at least one supported timestamp.");
    }
}

} // namespace

ApiController::ApiController()
    : started_at_ms_(::GetTickCount64()) {}

bool ApiController::start() noexcept {
    if (shutting_down_.load()) return false;
    if (!jobs_.start()) return false;
    if (!media_tool_jobs_.start()) {
        jobs_.stop();
        return false;
    }
    return true;
}

void ApiController::begin_shutdown() noexcept {
    shutting_down_.store(true);
}

void ApiController::stop() noexcept {
    media_tool_jobs_.stop();
    jobs_.stop();
}

http::HttpResponse ApiController::handle(
    const http::Request& request) noexcept {
    try {
        if (shutting_down_.load()) {
            return error_response(
                503, "SERVICE_STOPPING",
                "The local metadata service is stopping.");
        }

        if (request.target == "/api/v1/system/health") {
            if (request.method != "GET") {
                return error_response(
                    405, "METHOD_NOT_ALLOWED",
                    "The health endpoint accepts GET requests only.");
            }
            return health();
        }

        PlaylistTimestampRoute playlist_route{};
        const bool is_playlist_route =
            parse_playlist_timestamp_route(request.target, playlist_route);
        PlaylistTimestampRoute volume_route{};
        const bool is_volume_route =
            parse_playlist_volume_route(request.target, volume_route);
        std::string filesystem_volume_path;
        const bool is_filesystem_volume_route =
            parse_filesystem_volume_route(request.target, filesystem_volume_path);
        PlaylistTimestampRoute chapter_route{};
        const bool is_chapter_route =
            parse_playlist_chapters_route(request.target, chapter_route);
        PlaylistTimestampRoute flac_cuesheet_route{};
        const bool is_flac_cuesheet_route =
            parse_playlist_flac_cuesheet_route(request.target, flac_cuesheet_route);

        std::string_view job_id;
        const bool is_job_route =
            parse_timestamp_job_route(request.target, job_id);
        std::string_view media_tool_job_id;
        const bool is_media_tool_job_route =
            parse_media_tool_job_route(request.target, media_tool_job_id);
        tools::ToolId tool_id{};
        const bool is_tool_verification_route =
            parse_tool_verification_route(request.target, tool_id);
        const bool is_tool_list_route =
            request.target == "/api/v1/tools";

        if (request.method == "GET" && is_tool_list_route) {
            return list_verified_tools();
        }

        if (request.method == "POST" && is_tool_verification_route) {
            return schedule_tool_verification(request, tool_id);
        }

        if (request.method == "GET" && is_media_tool_job_route) {
            return get_media_tool_job(media_tool_job_id);
        }

        if (request.method == "DELETE" && is_media_tool_job_route) {
            return cancel_media_tool_job(media_tool_job_id);
        }

        if (request.method == "GET" && is_playlist_route) {
            return read_playlist_timestamps(
                playlist_route.playlist_index,
                playlist_route.item_index);
        }

        if (request.method == "GET" && is_volume_route) {
            return read_playlist_volume_identity(
                volume_route.playlist_index,
                volume_route.item_index);
        }

        if (request.method == "GET" && is_filesystem_volume_route) {
            return read_filesystem_volume_identity(filesystem_volume_path);
        }

        if (request.method == "GET" && is_chapter_route) {
            return read_playlist_chapters(
                chapter_route.playlist_index,
                chapter_route.item_index);
        }

        if (request.method == "GET" && is_flac_cuesheet_route) {
            return read_playlist_flac_cuesheet(
                flac_cuesheet_route.playlist_index,
                flac_cuesheet_route.item_index);
        }

        if (request.method == "POST" && is_flac_cuesheet_route) {
            return schedule_playlist_flac_cuesheet_write(
                request,
                flac_cuesheet_route.playlist_index,
                flac_cuesheet_route.item_index);
        }

        if (request.method == "PATCH" && is_playlist_route) {
            return schedule_playlist_timestamp_write(
                request,
                playlist_route.playlist_index,
                playlist_route.item_index);
        }

        if (request.method == "GET" && is_job_route) {
            return get_timestamp_job(job_id);
        }

        if (request.method == "DELETE" && is_job_route) {
            return cancel_timestamp_job(job_id);
        }

        if (is_playlist_route || is_volume_route || is_chapter_route ||
            is_flac_cuesheet_route || is_job_route || is_media_tool_job_route ||
            is_tool_verification_route || is_tool_list_route) {
            return error_response(
                405, "METHOD_NOT_ALLOWED",
                "The HTTP method is not supported for this endpoint.");
        }

        return error_response(
            404, "ROUTE_NOT_FOUND",
            "The requested API route does not exist.");
    } catch (...) {
        return error_response(
            500, "INTERNAL_ERROR",
            "The local metadata service could not process the request.");
    }
}

http::HttpResponse ApiController::health() const {
    const auto now = ::GetTickCount64();
    const auto uptime = now >= started_at_ms_ ? now - started_at_ms_ : 0;

    std::string body =
        "{\"success\":true,\"data\":{"
        "\"protocolVersion\":1,"
        "\"componentVersion\":\"" CRAYONSHELL_BRIDGE_VERSION "\","
        "\"uptimeMs\":";
    body += std::to_string(uptime);
    body +=
        ",\"capabilities\":{"
        "\"readFileSize\":true,"
        "\"readCreationTime\":true,"
        "\"writeCreationTime\":true,"
        "\"readLastAccessTime\":true,"
        "\"writeLastAccessTime\":true,"
        "\"readLastWriteTime\":true,"
        "\"writeLastWriteTime\":true,"
        "\"readChangeTime\":true,"
        "\"writeChangeTime\":false,"
        "\"metadbRefresh\":false,"
        "\"readPhysicalVolumeIdentity\":true,"
        "\"readConfiguredDirectoryVolumeIdentity\":true,"
        "\"readMp3Id3Chapters\":true,"
        "\"readFlacEmbeddedCuesheet\":true,"
        "\"verifyExternalTools\":true,"
        "\"managedMediaToolJobs\":true"
        "}}}";

    return {200, std::move(body)};
}

http::HttpResponse ApiController::list_verified_tools() const {
    const auto verified = media_tool_jobs_.verified_tools();
    std::string body = "{\"success\":true,\"data\":{\"tools\":[";
    bool first = true;
    for (const auto& item : verified) {
        if (!first) body += ",";
        first = false;
        body += "{\"id\":" + json_quote(item.tool_id);
        body += ",\"verified\":";
        body += item.verified ? "true" : "false";
        body += ",\"version\":";
        body += item.verified ? json_quote(item.version) : "null";
        body += ",\"architecture\":";
        body += item.verified ? json_quote(item.architecture) : "null";
        body += "}";
    }
    body += "]}}";
    return {200, std::move(body)};
}

http::HttpResponse ApiController::schedule_tool_verification(
    const http::Request& request,
    tools::ToolId tool) {
    if (!has_json_content_type(request)) {
        return error_response(
            415, "UNSUPPORTED_MEDIA_TYPE",
            "Tool verification requires Content-Type application/json.");
    }

    std::wstring executable_path;
    ToolVerificationJsonError parse_error{};
    if (!parse_tool_verification_json(
            request.body, executable_path, parse_error)) {
        switch (parse_error) {
        case ToolVerificationJsonError::MissingExecutablePath:
            return error_response(
                400, "EXECUTABLE_PATH_REQUIRED",
                "The request must contain executablePath.");
        case ToolVerificationJsonError::InvalidExecutablePath:
            return error_response(
                400, "EXECUTABLE_PATH_INVALID",
                "The executablePath value is invalid.");
        case ToolVerificationJsonError::UnsupportedField:
            return error_response(
                400, "UNSUPPORTED_REQUEST_FIELD",
                "The request contains an unsupported field.");
        case ToolVerificationJsonError::InvalidJson:
        default:
            return error_response(
                400, "INVALID_JSON_BODY",
                "The request body is not a valid tool verification object.");
        }
    }

    std::string job_id;
    const auto submitted = media_tool_jobs_.submit_verification(
        tool, std::move(executable_path), job_id);

    switch (submitted) {
    case MediaToolJobSubmitStatus::QueueFull:
        return error_response(
            503, "PROCESS_JOB_QUEUE_FULL",
            "The external tool verification queue is full.");
    case MediaToolJobSubmitStatus::ServiceStopping:
        return error_response(
            503, "SERVICE_STOPPING",
            "The local metadata service is stopping.");
    case MediaToolJobSubmitStatus::IdentifierFailure:
        return error_response(
            500, "PROCESS_JOB_IDENTIFIER_FAILURE",
            "A secure process job identifier could not be generated.");
    case MediaToolJobSubmitStatus::InternalError:
        return error_response(
            500, "PROCESS_JOB_SUBMISSION_FAILED",
            "The external tool verification could not be queued.");
    case MediaToolJobSubmitStatus::Accepted:
        break;
    }

    std::string body =
        "{\"success\":true,\"data\":{\"jobId\":" +
        json_quote(job_id) +
        ",\"toolId\":" + json_quote(tools::tool_id_name(tool)) +
        ",\"status\":\"queued\",\"phase\":\"queued\","
        "\"progressPercent\":null,\"statusUrl\":";
    body += json_quote("/api/v1/process-jobs/" + job_id);
    body += "}}";
    return {202, std::move(body)};
}

http::HttpResponse ApiController::get_media_tool_job(
    std::string_view job_id) const {
    MediaToolJobSnapshot snapshot{};
    if (!media_tool_jobs_.query(job_id, snapshot)) {
        return error_response(
            404, "PROCESS_JOB_NOT_FOUND",
            "The requested media tool job does not exist or has expired.");
    }

    std::string body =
        "{\"success\":true,\"data\":{\"jobId\":" +
        json_quote(snapshot.id) +
        ",\"toolId\":" + json_quote(snapshot.tool_id) +
        ",\"operation\":" + json_quote(snapshot.operation) +
        ",\"status\":" + json_quote(snapshot.status) +
        ",\"phase\":" + json_quote(snapshot.phase) +
        ",\"progressPercent\":null";

    if (snapshot.has_result) {
        body += ",\"result\":{\"success\":";
        body += snapshot.success ? "true" : "false";
        body += ",\"errorCode\":";
        body += snapshot.error_code.empty() ? "null" : json_quote(snapshot.error_code);
        body += ",\"version\":";
        body += snapshot.version.empty() ? "null" : json_quote(snapshot.version);
        body += ",\"architecture\":";
        body += snapshot.architecture.empty() ? "null" : json_quote(snapshot.architecture);
        body += ",\"exitCode\":";
        body += snapshot.has_exit_code
            ? std::to_string(snapshot.exit_code) : "null";
        body += ",\"win32Error\":" + std::to_string(snapshot.win32_error);
        body += ",\"diagnostic\":" + json_quote(snapshot.diagnostic);
        body += ",\"outputTruncated\":";
        body += snapshot.output_truncated ? "true" : "false";
        body += ",\"rollbackAttempted\":";
        body += snapshot.rollback_attempted ? "true" : "false";
        body += ",\"rollbackSucceeded\":";
        body += snapshot.rollback_succeeded ? "true" : "false";
        body += ",\"recoveryFileRetained\":";
        body += snapshot.recovery_file_retained ? "true" : "false";
        body += ",\"recoveryFilePath\":";
        body += snapshot.recovery_file_path.empty()
            ? "null" : json_quote(snapshot.recovery_file_path);
        body += "}";
    }
    body += "}}";
    return {200, std::move(body)};
}

http::HttpResponse ApiController::cancel_media_tool_job(
    std::string_view job_id) {
    switch (media_tool_jobs_.cancel(job_id)) {
    case MediaToolJobCancelStatus::Cancelled:
        return {200,
            "{\"success\":true,\"data\":{\"jobId\":" +
            json_quote(job_id) + ",\"status\":\"cancelled\"}}"};
    case MediaToolJobCancelStatus::Running:
        return error_response(
            409, "PROCESS_JOB_ALREADY_RUNNING",
            "A running tool verification cannot be cancelled.");
    case MediaToolJobCancelStatus::AlreadyCompleted:
        return error_response(
            409, "PROCESS_JOB_ALREADY_COMPLETED",
            "A completed or cancelled tool job cannot be cancelled.");
    case MediaToolJobCancelStatus::NotFound:
    default:
        return error_response(
            404, "PROCESS_JOB_NOT_FOUND",
            "The requested media tool job does not exist or has expired.");
    }
}

http::HttpResponse ApiController::read_playlist_timestamps(
    std::uint64_t playlist_index,
    std::uint64_t item_index) const {
    const auto resolved = resolve_playlist_item_on_main_thread(
        playlist_index, item_index);

    if (resolved.state != ResolveDispatchState::Completed) {
        return resolve_error_response(resolved);
    }
    if (!resolved.item.success) {
        return resolve_error_response(resolved);
    }

    // The retained handle preserves subsong identity. The worker uses only
    // the copied physical path for Windows metadata I/O.
    const auto timestamps =
        file_time::query_file_timestamps(resolved.item.physical_path);

    if (!timestamps.success) {
        return filesystem_error_response(timestamps.win32_error, false);
    }

    std::string body =
        "{\"success\":true,\"data\":{\"playlistIndex\":";
    body += std::to_string(playlist_index);
    body += ",\"itemIndex\":";
    body += std::to_string(item_index);
    body += ",\"fileSizeBytes\":";
    body += timestamps.timestamps.size_bytes.has_value()
        ? std::to_string(*timestamps.timestamps.size_bytes)
        : "null";
    body += ",\"timestamps\":{";
    body += timestamp_field("creationTime",
                            timestamps.timestamps.creation_time, true);
    body += ",";
    body += timestamp_field("lastAccessTime",
                            timestamps.timestamps.last_access_time, true);
    body += ",";
    body += timestamp_field("lastWriteTime",
                            timestamps.timestamps.last_write_time, true);
    body += ",";
    body += timestamp_field("changeTime",
                            timestamps.timestamps.change_time, false);
    body += "}}}";

    return {200, std::move(body)};
}

http::HttpResponse ApiController::read_playlist_volume_identity(
    std::uint64_t playlist_index,
    std::uint64_t item_index) const {
    const auto resolved = resolve_playlist_item_on_main_thread(
        playlist_index, item_index);

    if (resolved.state != ResolveDispatchState::Completed) {
        return resolve_error_response(resolved);
    }
    if (!resolved.item.success) {
        return resolve_error_response(resolved);
    }

    const auto identity = volume::query_volume_identity(
        resolved.item.physical_path);
    if (!identity.success) {
        unsigned int status = 422;
        std::string_view code = "VOLUME_IDENTITY_UNAVAILABLE";
        std::string_view message =
            "Windows could not provide a stable volume GUID for this playlist item. Moves are not safe.";

        if (identity.win32_error == ERROR_FILE_NOT_FOUND ||
            identity.win32_error == ERROR_PATH_NOT_FOUND) {
            status = 404;
            code = "FILE_NOT_FOUND";
            message = "The media file referenced by the playlist item was not found.";
        } else if (identity.win32_error == ERROR_ACCESS_DENIED) {
            status = 403;
            code = "FILE_ACCESS_DENIED";
            message = "Windows denied access to the media file's volume information.";
        }

        std::string body =
            "{\"success\":false,\"error\":{\"code\":\"" +
            std::string(code) + "\",\"message\":\"" +
            std::string(message) + "\",\"win32Error\":";
        body += std::to_string(identity.win32_error);
        body += "}}";
        return {status, std::move(body)};
    }

    // Only an opaque volume GUID leaves the Bridge. The physical file path
    // remains inside the native component and is never serialized.
    std::string body =
        "{\"success\":true,\"data\":{\"playlistIndex\":" +
        std::to_string(playlist_index) +
        ",\"itemIndex\":" + std::to_string(item_index) +
        ",\"volumeIdentity\":" + json_quote(identity.volume_identity) + "}}";
    return {200, std::move(body)};
}

http::HttpResponse ApiController::read_filesystem_volume_identity(
    std::string_view native_path_utf8) const {
    const auto identity =
        volume::query_directory_volume_identity_utf8(native_path_utf8);
    if (!identity.success) {
        unsigned int status = 422;
        std::string_view code = "VOLUME_IDENTITY_UNAVAILABLE";
        std::string_view message =
            "Windows could not provide a stable volume GUID for the configured directory.";

        if (identity.win32_error == ERROR_FILE_NOT_FOUND ||
            identity.win32_error == ERROR_PATH_NOT_FOUND) {
            status = 404;
            code = "DIRECTORY_NOT_FOUND";
            message = "The configured recycle directory was not found.";
        } else if (identity.win32_error == ERROR_ACCESS_DENIED) {
            status = 403;
            code = "DIRECTORY_ACCESS_DENIED";
            message = "Windows denied access to the configured recycle directory.";
        } else if (identity.win32_error == ERROR_DIRECTORY) {
            status = 422;
            code = "PATH_IS_NOT_DIRECTORY";
            message = "The configured recycle path is not a directory.";
        } else if (identity.win32_error == ERROR_INVALID_NAME) {
            status = 400;
            code = "INVALID_DIRECTORY_PATH";
            message = "The configured recycle directory path is invalid.";
        }

        std::string body =
            "{\"success\":false,\"error\":{\"code\":\"" +
            std::string(code) + "\",\"message\":\"" +
            std::string(message) + "\",\"win32Error\":";
        body += std::to_string(identity.win32_error);
        body += "}}";
        return {status, std::move(body)};
    }

    // Only the opaque volume GUID is returned. The caller-supplied directory
    // path is neither echoed nor retained by the Bridge.
    return {200,
        "{\"success\":true,\"data\":{\"volumeIdentity\":" +
        json_quote(identity.volume_identity) + "}}"};
}

http::HttpResponse ApiController::read_playlist_chapters(
    std::uint64_t playlist_index,
    std::uint64_t item_index) const {
    const auto resolved = resolve_playlist_item_on_main_thread(
        playlist_index, item_index);

    if (resolved.state != ResolveDispatchState::Completed) {
        return resolve_error_response(resolved);
    }
    if (!resolved.item.success) {
        return resolve_error_response(resolved);
    }
    if (!is_mp3_path(resolved.item.physical_path)) {
        return error_response(
            422, "UNSUPPORTED_MEDIA_TYPE",
            "ID3v2 CHAP/CTOC inspection is available only for local MP3 playlist items.");
    }

    // The physical path is resolved by foobar2000 and remains native-only.
    // The reader opens only the leading ID3v2 tag (maximum 16 MiB), never the
    // MPEG audio payload. No caller-supplied path is accepted by this route.
    const auto chapters = id3::read_mp3_chapters(resolved.item.physical_path);
    if (chapters.status == id3::ChapterReadStatus::FileOpenFailed ||
        chapters.status == id3::ChapterReadStatus::FileReadFailed) {
        return mp3_read_file_error(chapters);
    }

    std::string body =
        "{\"success\":true,\"data\":{\"playlistIndex\":";
    body += std::to_string(playlist_index);
    body += ",\"itemIndex\":";
    body += std::to_string(item_index);
    body += ",\"format\":\"mp3\",\"status\":";
    body += json_quote(id3::chapter_read_status_name(chapters.status));
    body += ",\"id3MajorVersion\":";
    body += chapters.major_version == 0
        ? "null" : std::to_string(chapters.major_version);
    body += ",\"tagSizeBytes\":";
    body += std::to_string(chapters.tag_size_bytes);
    body += ",\"maximumTagSizeBytes\":";
    body += std::to_string(id3::kMaximumId3v2TagBytes);
    body += ",\"truncated\":";
    body += chapters.truncated ? "true" : "false";

    body += ",\"chapters\":[";
    for (std::size_t index = 0; index < chapters.chapters.size(); ++index) {
        if (index != 0) body += ",";
        const auto& chapter = chapters.chapters[index];
        body += "{\"elementId\":";
        body += json_quote(chapter.element_id);
        body += ",\"startTimeMs\":";
        body += std::to_string(chapter.start_time_ms);
        body += ",\"endTimeMs\":";
        body += std::to_string(chapter.end_time_ms);
        body += ",\"startOffsetBytes\":";
        body += optional_u32_json(chapter.start_offset_bytes);
        body += ",\"endOffsetBytes\":";
        body += optional_u32_json(chapter.end_offset_bytes);
        body += ",\"title\":";
        body += json_quote(chapter.title);
        body += ",\"description\":";
        body += json_quote(chapter.description);
        body += "}";
    }
    body += "],\"tablesOfContents\":[";

    for (std::size_t index = 0; index < chapters.tables_of_contents.size(); ++index) {
        if (index != 0) body += ",";
        const auto& toc = chapters.tables_of_contents[index];
        body += "{\"elementId\":";
        body += json_quote(toc.element_id);
        body += ",\"topLevel\":";
        body += toc.top_level ? "true" : "false";
        body += ",\"ordered\":";
        body += toc.ordered ? "true" : "false";
        body += ",\"title\":";
        body += json_quote(toc.title);
        body += ",\"description\":";
        body += json_quote(toc.description);
        body += ",\"childElementIds\":[";
        for (std::size_t child = 0; child < toc.child_element_ids.size(); ++child) {
            if (child != 0) body += ",";
            body += json_quote(toc.child_element_ids[child]);
        }
        body += "]}";
    }
    body += "]}}";
    return {200, std::move(body)};
}




http::HttpResponse ApiController::schedule_playlist_flac_cuesheet_write(
    const http::Request& request,
    std::uint64_t playlist_index,
    std::uint64_t item_index) {
    if (!has_json_content_type(request)) {
        return error_response(
            415, "UNSUPPORTED_MEDIA_TYPE",
            "FLAC CUESHEET updates require Content-Type application/json.");
    }

    std::string cuesheet_text;
    FlacCuesheetUpdateJsonError parse_error{};
    if (!parse_flac_cuesheet_update_json(
            request.body, cuesheet_text, parse_error)) {
        switch (parse_error) {
        case FlacCuesheetUpdateJsonError::MissingCuesheetText:
            return error_response(
                400, "FLAC_CUESHEET_TEXT_REQUIRED",
                "The request must contain cuesheetText.");
        case FlacCuesheetUpdateJsonError::InvalidCuesheetText:
            return error_response(
                400, "FLAC_CUESHEET_TEXT_INVALID",
                "The proposed CUESHEET must be valid non-empty UTF-8 text within the size limit.");
        case FlacCuesheetUpdateJsonError::UnsupportedField:
            return error_response(
                400, "UNSUPPORTED_REQUEST_FIELD",
                "The CUESHEET update accepts only cuesheetText; paths and process arguments are not accepted.");
        case FlacCuesheetUpdateJsonError::InvalidJson:
        default:
            return error_response(
                400, "INVALID_JSON_BODY",
                "The request body is not a valid FLAC CUESHEET update object.");
        }
    }

    const auto resolved = resolve_playlist_item_on_main_thread(
        playlist_index, item_index);
    if (resolved.state != ResolveDispatchState::Completed) {
        return resolve_error_response(resolved);
    }
    if (!resolved.item.success) {
        return resolve_error_response(resolved);
    }
    if (!is_flac_path(resolved.item.physical_path)) {
        return error_response(
            422, "UNSUPPORTED_MEDIA_TYPE",
            "Embedded CUESHEET editing is available only for local FLAC playlist items.");
    }

    const auto original = flac::read_embedded_cuesheet(
        resolved.item.physical_path);
    const bool has_existing_cuesheet =
        original.status == flac::CuesheetReadStatus::Success;
    if (!has_existing_cuesheet &&
        original.status != flac::CuesheetReadStatus::NoCuesheet) {
        return error_response(
            422,
            flac::cuesheet_read_status_name(original.status),
            original.diagnostic.empty()
                ? "The selected FLAC does not have a valid readable CUESHEET state."
                : original.diagnostic);
    }
    const auto& stream = original.cuesheet;
    const bool cd_da_stream =
        stream.sample_rate == 44100 &&
        (stream.channels == 1 || stream.channels == 2) &&
        stream.bits_per_sample == 16 &&
        stream.total_samples > 0 &&
        stream.total_samples % 588U == 0;
    if (!cd_da_stream || (has_existing_cuesheet && !stream.is_cd)) {
        return error_response(
            422, "FLAC_NON_CDDA_WRITE_UNSUPPORTED",
            "CUESHEET import requires a 44.1 kHz, 16-bit mono/stereo CD-DA FLAC stream with frame-aligned sample count.");
    }

    std::string job_id;
    const auto submitted = media_tool_jobs_.submit_flac_cuesheet_edit(
        resolved.item.physical_path,
        std::move(cuesheet_text),
        job_id);

    switch (submitted) {
    case MediaToolJobSubmitStatus::ToolNotVerified:
        return error_response(
            409, "TOOL_NOT_VERIFIED",
            "Configure and verify metaflac before editing an embedded FLAC CUESHEET.");
    case MediaToolJobSubmitStatus::InvalidInput:
        return error_response(
            400, "FLAC_CUESHEET_TEXT_INVALID",
            "The proposed CUESHEET is empty or exceeds the supported size.");
    case MediaToolJobSubmitStatus::QueueFull:
        return error_response(
            503, "PROCESS_JOB_QUEUE_FULL",
            "The media process queue is full.");
    case MediaToolJobSubmitStatus::ServiceStopping:
        return error_response(
            503, "SERVICE_STOPPING",
            "The local metadata service is stopping.");
    case MediaToolJobSubmitStatus::IdentifierFailure:
        return error_response(
            500, "PROCESS_JOB_IDENTIFIER_FAILURE",
            "A secure process job identifier could not be generated.");
    case MediaToolJobSubmitStatus::InternalError:
        return error_response(
            500, "PROCESS_JOB_SUBMISSION_FAILED",
            "The FLAC CUESHEET update could not be queued.");
    case MediaToolJobSubmitStatus::Accepted:
        break;
    }

    std::string body =
        "{\"success\":true,\"data\":{\"jobId\":" +
        json_quote(job_id) +
        ",\"toolId\":\"metaflac\",\"operation\":\"edit-flac-cuesheet\","
        "\"status\":\"queued\",\"phase\":\"queued\","
        "\"progressPercent\":null,\"statusUrl\":";
    body += json_quote("/api/v1/process-jobs/" + job_id);
    body += "}}";
    return {202, std::move(body)};
}

http::HttpResponse ApiController::read_playlist_flac_cuesheet(
    std::uint64_t playlist_index,
    std::uint64_t item_index) const {
    const auto resolved = resolve_playlist_item_on_main_thread(
        playlist_index, item_index);

    if (resolved.state != ResolveDispatchState::Completed) {
        return resolve_error_response(resolved);
    }
    if (!resolved.item.success) {
        return resolve_error_response(resolved);
    }
    if (!is_flac_path(resolved.item.physical_path)) {
        return error_response(
            422, "UNSUPPORTED_MEDIA_TYPE",
            "Embedded CUESHEET inspection is available only for local FLAC playlist items.");
    }

    // Read the native block first. This preserves exact sample offsets and
    // distinguishes CD-DA from non-CD-DA before any conversion to CUE text.
    const auto native = flac::read_embedded_cuesheet(resolved.item.physical_path);
    if (native.status == flac::CuesheetReadStatus::NoCuesheet) {
        return {
            200,
            "{\"success\":true,\"data\":{\"playlistIndex\":" +
                std::to_string(playlist_index) +
                ",\"itemIndex\":" + std::to_string(item_index) +
                ",\"format\":\"flac\",\"status\":\"no-cuesheet\",\"sampleRate\":" +
                std::to_string(native.cuesheet.sample_rate) +
                ",\"channels\":" + std::to_string(native.cuesheet.channels) +
                ",\"bitsPerSample\":" + std::to_string(native.cuesheet.bits_per_sample) +
                ",\"totalSamples\":" + json_quote(std::to_string(native.cuesheet.total_samples)) +
                ",\"isCdStream\":" +
                ((native.cuesheet.sample_rate == 44100 &&
                  (native.cuesheet.channels == 1 || native.cuesheet.channels == 2) &&
                  native.cuesheet.bits_per_sample == 16 &&
                  native.cuesheet.total_samples > 0 &&
                  native.cuesheet.total_samples % 588U == 0) ? "true" : "false") + "}}"
        };
    }
    if (native.status != flac::CuesheetReadStatus::Success) {
        const bool missing =
            native.win32_error == ERROR_FILE_NOT_FOUND ||
            native.win32_error == ERROR_PATH_NOT_FOUND;
        const bool denied = native.win32_error == ERROR_ACCESS_DENIED;
        const unsigned int status = missing ? 404 : denied ? 403 : 422;
        const char* code = flac::cuesheet_read_status_name(native.status);
        return error_response(
            status,
            code,
            native.diagnostic.empty()
                ? "The native FLAC CUESHEET metadata block is invalid or unavailable."
                : native.diagnostic);
    }

    std::string cuesheet_text_json = "null";
    if (native.cuesheet.is_cd) {
        std::wstring metaflac_path;
        if (!media_tool_jobs_.get_verified_executable_path(
                tools::ToolId::Metaflac, metaflac_path)) {
            return error_response(
                409, "TOOL_NOT_VERIFIED",
                "Configure and verify metaflac before exporting a CD-DA FLAC CUESHEET.");
        }

        const auto exported = tools::export_flac_cuesheet(
            metaflac_path, resolved.item.physical_path);
        if (!exported.success) {
            const bool too_large =
                exported.error_code == "FLAC_CUESHEET_TOO_LARGE";
            const bool invalid_path =
                exported.error_code == "FLAC_CUESHEET_PATH_INVALID";
            const unsigned int status = too_large ? 413
                : invalid_path ? 400
                : exported.error_code == "UNSUPPORTED_MEDIA_TYPE" ? 422
                : exported.error_code == "FLAC_CUESHEET_EXPORT_TIMEOUT" ? 504
                : 422;
            return error_response(
                status,
                exported.error_code.empty()
                    ? "FLAC_CUESHEET_EXPORT_FAILED"
                    : exported.error_code,
                exported.diagnostic.empty()
                    ? "metaflac could not export the CD-DA FLAC CUESHEET."
                    : exported.diagnostic);
        }
        cuesheet_text_json = json_quote(exported.cuesheet);
    }

    const auto& cuesheet = native.cuesheet;
    std::string body =
        "{\"success\":true,\"data\":{\"playlistIndex\":";
    body += std::to_string(playlist_index);
    body += ",\"itemIndex\":";
    body += std::to_string(item_index);
    body += ",\"format\":\"flac\",\"status\":\"cuesheet\",\"isCd\":";
    body += cuesheet.is_cd ? "true" : "false";
    body += ",\"leadInSamples\":";
    body += json_quote(std::to_string(cuesheet.lead_in_samples));
    body += ",\"sampleRate\":";
    body += std::to_string(cuesheet.sample_rate);
    body += ",\"channels\":";
    body += std::to_string(cuesheet.channels);
    body += ",\"bitsPerSample\":";
    body += std::to_string(cuesheet.bits_per_sample);
    body += ",\"isCdStream\":";
    body += (cuesheet.sample_rate == 44100 &&
        (cuesheet.channels == 1 || cuesheet.channels == 2) &&
        cuesheet.bits_per_sample == 16 &&
        cuesheet.total_samples > 0 &&
        cuesheet.total_samples % 588U == 0) ? "true" : "false";
    body += ",\"totalSamples\":";
    body += json_quote(std::to_string(cuesheet.total_samples));
    body += ",\"mediaCatalogNumber\":";
    body += json_quote(cuesheet.media_catalog_number);
    body += ",\"cuesheetText\":";
    body += cuesheet_text_json;
    body += ",\"tracks\":[";
    for (std::size_t track_index = 0;
         track_index < cuesheet.tracks.size();
         ++track_index) {
        if (track_index != 0) body += ",";
        const auto& track = cuesheet.tracks[track_index];
        body += "{\"number\":";
        body += std::to_string(track.number);
        body += ",\"offsetSamples\":";
        body += json_quote(std::to_string(track.offset_samples));
        body += ",\"isrc\":";
        body += json_quote(track.isrc);
        body += ",\"nonAudio\":";
        body += track.non_audio ? "true" : "false";
        body += ",\"preEmphasis\":";
        body += track.pre_emphasis ? "true" : "false";
        body += ",\"indexes\":[";
        for (std::size_t index = 0; index < track.indexes.size(); ++index) {
            if (index != 0) body += ",";
            body += "{\"number\":";
            body += std::to_string(track.indexes[index].number);
            body += ",\"offsetSamples\":";
            body += json_quote(std::to_string(
                track.indexes[index].offset_samples));
            body += "}";
        }
        body += "]}";
    }
    body += "]}}";
    return {200, std::move(body)};
}

http::HttpResponse ApiController::schedule_playlist_timestamp_write(
    const http::Request& request,
    std::uint64_t playlist_index,
    std::uint64_t item_index) {
    if (!has_json_content_type(request)) {
        return error_response(
            415, "UNSUPPORTED_MEDIA_TYPE",
            "Timestamp updates require Content-Type application/json.");
    }

    file_time::TimestampUpdate update{};
    TimestampUpdateJsonError parse_error{};
    if (!parse_timestamp_update_json(request.body, update, parse_error)) {
        return timestamp_json_error(parse_error);
    }

    // Resolve the row now, before enqueuing. The queued job stores only this
    // internally resolved path, so later playlist reorderings cannot redirect it.
    const auto resolved = resolve_playlist_item_on_main_thread(
        playlist_index, item_index);

    if (resolved.state != ResolveDispatchState::Completed) {
        return resolve_error_response(resolved);
    }
    if (!resolved.item.success) {
        return resolve_error_response(resolved);
    }

    std::string job_id;
    const auto submitted = jobs_.submit(
        resolved.item.physical_path,
        playlist_index,
        item_index,
        update,
        job_id);

    switch (submitted) {
    case TimestampJobSubmitStatus::QueueFull:
        return error_response(
            503, "JOB_QUEUE_FULL",
            "The timestamp write queue is full. Retry after existing jobs finish.");
    case TimestampJobSubmitStatus::ServiceStopping:
        return error_response(
            503, "SERVICE_STOPPING",
            "The local metadata service is stopping.");
    case TimestampJobSubmitStatus::IdentifierFailure:
        return error_response(
            500, "JOB_IDENTIFIER_FAILURE",
            "A secure timestamp job identifier could not be generated.");
    case TimestampJobSubmitStatus::InternalError:
        return error_response(
            500, "JOB_SUBMISSION_FAILED",
            "The timestamp write job could not be queued.");
    case TimestampJobSubmitStatus::Accepted:
        break;
    }

    std::string body =
        "{\"success\":true,\"data\":{\"jobId\":\"" + job_id +
        "\",\"status\":\"queued\",\"playlistIndex\":" +
        std::to_string(playlist_index) +
        ",\"itemIndex\":" + std::to_string(item_index) +
        ",\"statusUrl\":\"/api/v1/jobs/" + job_id + "\"}}";
    return {202, std::move(body)};
}

http::HttpResponse ApiController::get_timestamp_job(
    std::string_view job_id) const {
    TimestampJobSnapshot snapshot{};
    if (!jobs_.query(job_id, snapshot)) {
        return error_response(
            404, "JOB_NOT_FOUND",
            "The requested timestamp job does not exist or has expired.");
    }

    std::string body =
        "{\"success\":true,\"data\":{\"jobId\":\"" + snapshot.id +
        "\",\"status\":\"" + snapshot.status +
        "\",\"playlistIndex\":" + std::to_string(snapshot.playlist_index) +
        ",\"itemIndex\":" + std::to_string(snapshot.item_index) +
        ",\"requested\":" + requested_timestamps_json(snapshot.requested);

    if (snapshot.has_result) {
        body += ",\"filesystem\":{\"writeSucceeded\":";
        body += snapshot.result.success ? "true" : "false";
        body += ",\"writeErrorCode\":";
        body += std::to_string(snapshot.result.win32_error);
        body += ",\"readbackSucceeded\":";
        body += snapshot.result.readback_success ? "true" : "false";
        body += ",\"readbackErrorCode\":";
        body += std::to_string(snapshot.result.readback_error);
        if (snapshot.result.readback_success) {
            body += ",\"actual\":";
            body += actual_timestamps_json(snapshot.result.timestamps);
        }
        body += "}";
    }

    body += ",\"metadbRefresh\":{\"status\":\"not_attempted\","
            "\"available\":false}}}";
    return {200, std::move(body)};
}

http::HttpResponse ApiController::cancel_timestamp_job(
    std::string_view job_id) {
    switch (jobs_.cancel(job_id)) {
    case TimestampJobCancelStatus::Cancelled:
        return {200,
            "{\"success\":true,\"data\":{\"jobId\":\"" +
            std::string(job_id) + "\",\"status\":\"cancelled\"}}"};
    case TimestampJobCancelStatus::Running:
        return error_response(
            409, "JOB_ALREADY_RUNNING",
            "A timestamp job cannot be cancelled after its filesystem operation has started.");
    case TimestampJobCancelStatus::AlreadyCompleted:
        return error_response(
            409, "JOB_ALREADY_COMPLETED",
            "A completed or cancelled timestamp job cannot be cancelled.");
    case TimestampJobCancelStatus::NotFound:
    default:
        return error_response(
            404, "JOB_NOT_FOUND",
            "The requested timestamp job does not exist or has expired.");
    }
}

} // namespace craybridge::api
