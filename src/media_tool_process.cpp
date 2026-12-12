#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "media_tool_process.h"

#include <Windows.h>
#include <winnt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cwctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace craybridge::tools {
namespace {

constexpr std::size_t kMaximumCapturedOutput = 64 * 1024;
constexpr ULONGLONG kVersionProbeTimeoutMs = 8000;
constexpr std::size_t kMaximumFlacCuesheetOutput = 16 * 1024;

struct PeArchitecture {
    bool success = false;
    std::string name;
    DWORD error = ERROR_BAD_EXE_FORMAT;
};

bool read_exact(HANDLE file, void* destination, DWORD bytes) noexcept {
    DWORD read = 0;
    return ::ReadFile(file, destination, bytes, &read, nullptr) != FALSE &&
           read == bytes;
}

PeArchitecture inspect_pe_architecture(const std::wstring& path) noexcept {
    HANDLE file = ::CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return {false, {}, ::GetLastError()};
    }

    PeArchitecture result{};
    LARGE_INTEGER file_size{};
    IMAGE_DOS_HEADER dos{};

    if (!::GetFileSizeEx(file, &file_size) ||
        file_size.QuadPart < static_cast<LONGLONG>(sizeof(dos)) ||
        !read_exact(file, &dos, sizeof(dos)) ||
        dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < 0 ||
        static_cast<LONGLONG>(dos.e_lfanew) + sizeof(DWORD) +
            sizeof(IMAGE_FILE_HEADER) > file_size.QuadPart) {
        result.error = ERROR_BAD_EXE_FORMAT;
        ::CloseHandle(file);
        return result;
    }

    LARGE_INTEGER offset{};
    offset.QuadPart = dos.e_lfanew;
    DWORD signature = 0;
    IMAGE_FILE_HEADER header{};
    if (!::SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) ||
        !read_exact(file, &signature, sizeof(signature)) ||
        signature != IMAGE_NT_SIGNATURE ||
        !read_exact(file, &header, sizeof(header))) {
        result.error = ERROR_BAD_EXE_FORMAT;
        ::CloseHandle(file);
        return result;
    }

    ::CloseHandle(file);

    SYSTEM_INFO system_info{};
    ::GetNativeSystemInfo(&system_info);

    switch (header.Machine) {
    case IMAGE_FILE_MACHINE_I386:
        result.name = "x86";
        result.success =
            system_info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL ||
            system_info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ||
            system_info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64;
        break;
    case IMAGE_FILE_MACHINE_AMD64:
        result.name = "x64";
        result.success =
            system_info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ||
            system_info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64;
        break;
    case IMAGE_FILE_MACHINE_ARM64:
        result.name = "arm64";
        result.success =
            system_info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64;
        break;
    default:
        result.error = ERROR_EXE_MACHINE_TYPE_MISMATCH;
        return result;
    }

    result.error = result.success ? ERROR_SUCCESS : ERROR_EXE_MACHINE_TYPE_MISMATCH;
    return result;
}

bool is_absolute_windows_path(std::wstring_view value) noexcept {
    if (value.size() >= 3 &&
        ((value[0] >= L'A' && value[0] <= L'Z') ||
         (value[0] >= L'a' && value[0] <= L'z')) &&
        value[1] == L':' &&
        (value[2] == L'\\' || value[2] == L'/')) {
        return true;
    }
    return value.size() >= 5 &&
           ((value[0] == L'\\' && value[1] == L'\\') ||
            (value[0] == L'/' && value[1] == L'/'));
}

bool normalize_executable_path(
    std::wstring_view input,
    std::wstring& output,
    std::uint32_t& error) noexcept {
    if (input.empty() || input.size() > 32760 ||
        !is_absolute_windows_path(input)) {
        error = ERROR_INVALID_NAME;
        return false;
    }

    try {
        std::wstring candidate(input);
        const DWORD required = ::GetFullPathNameW(
            candidate.c_str(), 0, nullptr, nullptr);
        if (required == 0 || required > 32760) {
            error = ::GetLastError();
            return false;
        }

        std::vector<wchar_t> buffer(static_cast<std::size_t>(required) + 1);
        const DWORD written = ::GetFullPathNameW(
            candidate.c_str(),
            static_cast<DWORD>(buffer.size()),
            buffer.data(),
            nullptr);
        if (written == 0 || written >= buffer.size()) {
            error = ::GetLastError();
            return false;
        }

        output.assign(buffer.data(), written);
        const auto attributes = ::GetFileAttributesW(output.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            error = ::GetLastError();
            return false;
        }
        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            error = ERROR_DIRECTORY;
            return false;
        }

        const auto dot = output.find_last_of(L'.');
        const auto slash = output.find_last_of(L"\\/");
        if (dot == std::wstring::npos ||
            (slash != std::wstring::npos && dot < slash)) {
            error = ERROR_BAD_EXE_FORMAT;
            return false;
        }

        std::wstring extension = output.substr(dot);
        std::transform(extension.begin(), extension.end(), extension.begin(),
            [](wchar_t ch) { return static_cast<wchar_t>(::towlower(ch)); });
        if (extension != L".exe") {
            error = ERROR_BAD_EXE_FORMAT;
            return false;
        }

        error = ERROR_SUCCESS;
        return true;
    } catch (...) {
        error = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
}

std::wstring quote_windows_argument(std::wstring_view value) {
    std::wstring output;
    output.reserve(value.size() + 2);
    output.push_back(L'"');

    std::size_t backslashes = 0;
    for (const wchar_t ch : value) {
        if (ch == L'\\') {
            ++backslashes;
            continue;
        }

        if (ch == L'"') {
            output.append(backslashes * 2 + 1, L'\\');
            output.push_back(L'"');
            backslashes = 0;
            continue;
        }

        output.append(backslashes, L'\\');
        backslashes = 0;
        output.push_back(ch);
    }

    output.append(backslashes * 2, L'\\');
    output.push_back(L'"');
    return output;
}

std::wstring version_argument(ToolId tool) {
    switch (tool) {
    case ToolId::Metaflac: return L"--version";
    case ToolId::MkvExtract: return L"--version";
    case ToolId::MkvPropEdit: return L"--version";
    case ToolId::Mp4Box: return L"-version";
    }
    return {};
}

bool expected_tool_marker(ToolId tool, std::string_view output) noexcept {
    std::string lower(output);
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });

    switch (tool) {
    case ToolId::Metaflac: return lower.find("metaflac") != std::string::npos;
    case ToolId::MkvExtract: return lower.find("mkvextract") != std::string::npos;
    case ToolId::MkvPropEdit: return lower.find("mkvpropedit") != std::string::npos;
    case ToolId::Mp4Box:
        return lower.find("mp4box") != std::string::npos ||
               lower.find("gpac") != std::string::npos;
    }
    return false;
}

std::string extract_version(std::string_view output) {
    for (std::size_t start = 0; start < output.size(); ++start) {
        if (output[start] < '0' || output[start] > '9') continue;

        std::size_t end = start;
        bool has_separator = false;
        while (end < output.size() &&
               ((output[end] >= '0' && output[end] <= '9') ||
                output[end] == '.')) {
            has_separator = has_separator || output[end] == '.';
            ++end;
        }

        if (has_separator && end > start + 1 && output[end - 1] != '.') {
            return std::string(output.substr(start, end - start));
        }
    }
    return {};
}


bool capture_process_output(
    const std::wstring& executable,
    std::wstring_view arguments,
    std::size_t maximum_captured_output,
    ULONGLONG timeout_ms,
    std::string& output,
    std::uint32_t& exit_code,
    std::uint32_t& error,
    bool& timed_out,
    bool& truncated) noexcept {
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;

    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    HANDLE child_stdin = ::CreateFileW(
        L"NUL",
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        &security,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (child_stdin == INVALID_HANDLE_VALUE) {
        error = ::GetLastError();
        return false;
    }

    if (!::CreatePipe(&read_pipe, &write_pipe, &security, 0)) {
        error = ::GetLastError();
        ::CloseHandle(child_stdin);
        return false;
    }

    if (!::SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0)) {
        error = ::GetLastError();
        ::CloseHandle(read_pipe);
        ::CloseHandle(write_pipe);
        ::CloseHandle(child_stdin);
        return false;
    }

    SIZE_T attribute_size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    std::vector<unsigned char> attribute_storage;
    try {
        attribute_storage.resize(attribute_size);
    } catch (...) {
        error = ERROR_NOT_ENOUGH_MEMORY;
        ::CloseHandle(read_pipe);
        ::CloseHandle(write_pipe);
        ::CloseHandle(child_stdin);
        return false;
    }

    auto* attributes = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(
        attribute_storage.data());
    if (!::InitializeProcThreadAttributeList(
            attributes, 1, 0, &attribute_size)) {
        error = ::GetLastError();
        ::CloseHandle(read_pipe);
        ::CloseHandle(write_pipe);
        ::CloseHandle(child_stdin);
        return false;
    }

    HANDLE inherited_handles[] = { child_stdin, write_pipe };
    const BOOL attributes_updated = ::UpdateProcThreadAttribute(
        attributes,
        0,
        PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        inherited_handles,
        sizeof(inherited_handles),
        nullptr,
        nullptr);
    if (!attributes_updated) {
        error = ::GetLastError();
        ::DeleteProcThreadAttributeList(attributes);
        ::CloseHandle(read_pipe);
        ::CloseHandle(write_pipe);
        ::CloseHandle(child_stdin);
        return false;
    }

    HANDLE process_job = ::CreateJobObjectW(nullptr, nullptr);
    if (!process_job) {
        error = ::GetLastError();
        ::DeleteProcThreadAttributeList(attributes);
        ::CloseHandle(read_pipe);
        ::CloseHandle(write_pipe);
        ::CloseHandle(child_stdin);
        return false;
    }

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION job_limits{};
    job_limits.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!::SetInformationJobObject(
            process_job,
            JobObjectExtendedLimitInformation,
            &job_limits,
            sizeof(job_limits))) {
        error = ::GetLastError();
        ::CloseHandle(process_job);
        ::DeleteProcThreadAttributeList(attributes);
        ::CloseHandle(read_pipe);
        ::CloseHandle(write_pipe);
        ::CloseHandle(child_stdin);
        return false;
    }

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = child_stdin;
    startup.StartupInfo.hStdOutput = write_pipe;
    startup.StartupInfo.hStdError = write_pipe;
    startup.lpAttributeList = attributes;

    PROCESS_INFORMATION process{};
    std::wstring command_line =
        quote_windows_argument(executable) + L" " +
        std::wstring(arguments);

    const BOOL created = ::CreateProcessW(
        executable.c_str(),
        command_line.data(),
        nullptr,
        nullptr,
        TRUE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW |
            CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
        nullptr,
        nullptr,
        &startup.StartupInfo,
        &process);

    const DWORD create_error = created ? ERROR_SUCCESS : ::GetLastError();
    ::DeleteProcThreadAttributeList(attributes);
    ::CloseHandle(write_pipe);
    ::CloseHandle(child_stdin);

    if (!created) {
        error = create_error;
        ::CloseHandle(process_job);
        ::CloseHandle(read_pipe);
        return false;
    }

    if (!::AssignProcessToJobObject(process_job, process.hProcess)) {
        error = ::GetLastError();
        ::TerminateProcess(process.hProcess, error);
        ::WaitForSingleObject(process.hProcess, 2000);
        ::CloseHandle(process.hThread);
        ::CloseHandle(process.hProcess);
        ::CloseHandle(process_job);
        ::CloseHandle(read_pipe);
        return false;
    }

    if (::ResumeThread(process.hThread) == static_cast<DWORD>(-1)) {
        error = ::GetLastError();
        ::TerminateJobObject(process_job, error);
        ::WaitForSingleObject(process.hProcess, 2000);
        ::CloseHandle(process.hThread);
        ::CloseHandle(process.hProcess);
        ::CloseHandle(process_job);
        ::CloseHandle(read_pipe);
        return false;
    }

    const ULONGLONG started = ::GetTickCount64();
    bool process_exited = false;
    bool pipe_closed = false;

    for (;;) {
        DWORD available = 0;
        if (pipe_closed) {
            available = 0;
        } else if (::PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &available, nullptr)) {
            if (available > 0) {
                std::array<char, 4096> buffer{};
                const DWORD requested = (std::min)(
                    available, static_cast<DWORD>(buffer.size()));
                DWORD received = 0;
                if (!::ReadFile(read_pipe, buffer.data(), requested,
                                &received, nullptr)) {
                    const DWORD read_error = ::GetLastError();
                    if (read_error == ERROR_BROKEN_PIPE) {
                        pipe_closed = true;
                    } else {
                        error = read_error;
                        ::TerminateJobObject(process_job, error);
                        ::WaitForSingleObject(process.hProcess, 2000);
                        break;
                    }
                }
                if (received > 0) {
                    const std::size_t room =
                        output.size() < maximum_captured_output
                            ? maximum_captured_output - output.size() : 0;
                    const std::size_t copied = (std::min)(
                        room, static_cast<std::size_t>(received));
                    output.append(buffer.data(), copied);
                    if (copied < received) truncated = true;
                }
            }
        } else {
            const DWORD pipe_error = ::GetLastError();
            if (pipe_error == ERROR_BROKEN_PIPE) {
                pipe_closed = true;
            } else if (pipe_error != ERROR_NO_DATA) {
                error = pipe_error;
                ::TerminateJobObject(process_job, error);
                ::WaitForSingleObject(process.hProcess, 2000);
                break;
            }
        }

        const DWORD wait = ::WaitForSingleObject(process.hProcess, 25);
        if (wait == WAIT_OBJECT_0) {
            process_exited = true;

            // Drain any bytes written immediately before process exit.
            for (;;) {
                DWORD available_after_exit = 0;
                if (!::PeekNamedPipe(
                        read_pipe, nullptr, 0, nullptr,
                        &available_after_exit, nullptr) ||
                    available_after_exit == 0) {
                    break;
                }

                std::array<char, 4096> buffer{};
                const DWORD requested = (std::min)(
                    available_after_exit,
                    static_cast<DWORD>(buffer.size()));
                DWORD received = 0;
                if (!::ReadFile(read_pipe, buffer.data(), requested,
                                &received, nullptr) || received == 0) {
                    break;
                }

                const std::size_t room =
                    output.size() < maximum_captured_output
                        ? maximum_captured_output - output.size() : 0;
                const std::size_t copied = (std::min)(
                    room, static_cast<std::size_t>(received));
                output.append(buffer.data(), copied);
                if (copied < received) truncated = true;
            }
            break;
        }

        if (wait == WAIT_FAILED) {
            error = ::GetLastError();
            ::TerminateJobObject(process_job, error);
            ::WaitForSingleObject(process.hProcess, 2000);
            break;
        }

        if (::GetTickCount64() - started > timeout_ms) {
            timed_out = true;
            ::TerminateJobObject(process_job, ERROR_TIMEOUT);
            ::WaitForSingleObject(process.hProcess, 2000);
            break;
        }
    }

    if (process_exited) {
        DWORD code = 0;
        if (::GetExitCodeProcess(process.hProcess, &code)) {
            exit_code = code;
        } else {
            error = ::GetLastError();
        }
    } else if (timed_out) {
        exit_code = ERROR_TIMEOUT;
    }

    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    ::CloseHandle(process_job);
    ::CloseHandle(read_pipe);

    if (error != ERROR_SUCCESS) return false;
    return process_exited && !timed_out;
}

} // namespace

bool parse_tool_id(std::string_view value, ToolId& output) noexcept {
    if (value == "metaflac") {
        output = ToolId::Metaflac;
        return true;
    }
    if (value == "mkvextract") {
        output = ToolId::MkvExtract;
        return true;
    }
    if (value == "mkvpropedit") {
        output = ToolId::MkvPropEdit;
        return true;
    }
    if (value == "mp4box") {
        output = ToolId::Mp4Box;
        return true;
    }
    return false;
}

std::string_view tool_id_name(ToolId value) noexcept {
    switch (value) {
    case ToolId::Metaflac: return "metaflac";
    case ToolId::MkvExtract: return "mkvextract";
    case ToolId::MkvPropEdit: return "mkvpropedit";
    case ToolId::Mp4Box: return "mp4box";
    }
    return "unknown";
}

ToolVerificationResult verify_tool_executable(
    ToolId tool,
    std::wstring_view executable_path) noexcept {
    ToolVerificationResult result{};
    std::wstring normalized_path;

    if (!normalize_executable_path(
            executable_path, normalized_path, result.win32_error)) {
        result.error_code = "TOOL_PATH_INVALID";
        result.diagnostic =
            "The configured executable path is invalid or inaccessible.";
        return result;
    }

    result.normalized_executable_path = normalized_path;
    const auto architecture = inspect_pe_architecture(normalized_path);
    if (!architecture.success) {
        result.error_code = "TOOL_ARCHITECTURE_UNSUPPORTED";
        result.win32_error = architecture.error;
        result.diagnostic =
            "The executable is not a supported Windows binary for this system.";
        return result;
    }

    std::string raw_output;
    bool timed_out = false;
    const auto version_argument_text =
        quote_windows_argument(version_argument(tool));
    if (!capture_process_output(
            normalized_path,
            version_argument_text,
            kMaximumCapturedOutput,
            kVersionProbeTimeoutMs,
            raw_output,
            result.exit_code,
            result.win32_error,
            timed_out,
            result.output_truncated)) {
        result.error_code = timed_out
            ? "TOOL_VERSION_TIMEOUT" : "TOOL_PROCESS_START_FAILED";
        result.has_exit_code = timed_out;
        result.diagnostic = timed_out
            ? "The read-only version probe exceeded its time limit."
            : "The configured executable could not be started.";
        return result;
    }

    result.has_exit_code = true;
    result.architecture = architecture.name;

    if (result.exit_code != 0) {
        result.error_code = "TOOL_VERSION_PROBE_FAILED";
        result.diagnostic = "The version probe returned a non-zero exit code.";
        return result;
    }

    if (!expected_tool_marker(tool, raw_output)) {
        result.error_code = "TOOL_IDENTITY_MISMATCH";
        result.diagnostic =
            "The executable did not identify itself as the selected tool.";
        return result;
    }

    result.version = extract_version(raw_output);
    if (result.version.empty()) {
        result.error_code = "TOOL_VERSION_UNRECOGNIZED";
        result.diagnostic =
            "The executable response did not contain a recognizable version.";
        return result;
    }

    result.success = true;
    result.diagnostic = "The executable returned a valid version response.";
    result.error_code.clear();
    return result;
}


FlacCuesheetExportResult export_flac_cuesheet(
    std::wstring_view verified_metaflac_path,
    std::wstring_view playlist_resolved_flac_path) noexcept {
    FlacCuesheetExportResult result{};

    if (verified_metaflac_path.empty() ||
        !is_absolute_windows_path(verified_metaflac_path) ||
        playlist_resolved_flac_path.empty() ||
        !is_absolute_windows_path(playlist_resolved_flac_path)) {
        result.error_code = "FLAC_CUESHEET_PATH_INVALID";
        result.diagnostic = "The verified tool or playlist-resolved FLAC path is invalid.";
        return result;
    }

    const auto separator = playlist_resolved_flac_path.find_last_of(L"\\/");
    const auto dot = playlist_resolved_flac_path.find_last_of(L'.');
    const auto extension = dot == std::wstring_view::npos
        ? std::wstring_view{}
        : playlist_resolved_flac_path.substr(dot);
    const bool is_flac_extension = extension.size() == 5
        && extension[0] == L'.'
        && ::towlower(extension[1]) == L'f'
        && ::towlower(extension[2]) == L'l'
        && ::towlower(extension[3]) == L'a'
        && ::towlower(extension[4]) == L'c';
    if (dot == std::wstring_view::npos ||
        (separator != std::wstring_view::npos && dot < separator) ||
        !is_flac_extension) {
        result.error_code = "UNSUPPORTED_MEDIA_TYPE";
        result.diagnostic = "CUESHEET export is available only for FLAC playlist items.";
        return result;
    }

    try {
        const std::wstring executable(verified_metaflac_path);
        const std::wstring media_path(playlist_resolved_flac_path);
        const std::wstring arguments =
            L"--no-utf8-convert --export-cuesheet-to=- " +
            quote_windows_argument(media_path);

        bool timed_out = false;
        if (!capture_process_output(
                executable,
                arguments,
                kMaximumFlacCuesheetOutput,
                kVersionProbeTimeoutMs,
                result.cuesheet,
                result.exit_code,
                result.win32_error,
                timed_out,
                result.output_truncated)) {
            result.has_exit_code = timed_out;
            result.error_code = timed_out
                ? "FLAC_CUESHEET_EXPORT_TIMEOUT"
                : "FLAC_CUESHEET_PROCESS_FAILED";
            result.diagnostic = timed_out
                ? "The FLAC CUESHEET export exceeded its time limit."
                : "The verified metaflac process could not complete the CUESHEET export.";
            result.cuesheet.clear();
            return result;
        }

        result.has_exit_code = true;
        if (result.output_truncated) {
            result.error_code = "FLAC_CUESHEET_TOO_LARGE";
            result.diagnostic = "The exported CUESHEET exceeds the Bridge response limit.";
            result.cuesheet.clear();
            return result;
        }
        if (result.exit_code != 0) {
            result.error_code = "FLAC_CUESHEET_EXPORT_FAILED";
            result.diagnostic = "metaflac could not export a CUESHEET from the selected FLAC file.";
            result.cuesheet.clear();
            return result;
        }
        if (result.cuesheet.empty()) {
            result.error_code = "FLAC_CUESHEET_EMPTY";
            result.diagnostic = "metaflac returned an empty CUESHEET document.";
            return result;
        }

        if (::MultiByteToWideChar(
                CP_UTF8,
                MB_ERR_INVALID_CHARS,
                result.cuesheet.data(),
                static_cast<int>(result.cuesheet.size()),
                nullptr,
                0) == 0) {
            result.error_code = "FLAC_CUESHEET_ENCODING_INVALID";
            result.diagnostic = "metaflac returned CUESHEET data that is not valid UTF-8.";
            result.cuesheet.clear();
            return result;
        }

        result.success = true;
        result.diagnostic = "The embedded FLAC CUESHEET was exported successfully.";
        return result;
    } catch (...) {
        result.cuesheet.clear();
        result.error_code = "FLAC_CUESHEET_INTERNAL_ERROR";
        result.diagnostic = "The Bridge could not allocate resources for the CUESHEET export.";
        return result;
    }
}


FlacCuesheetImportResult import_flac_cuesheet_to_temporary_file(
    std::wstring_view verified_metaflac_path,
    std::wstring_view temporary_flac_path,
    std::wstring_view temporary_cuesheet_path,
    bool replace_existing_cuesheet) noexcept {
    FlacCuesheetImportResult result{};

    if (!is_absolute_windows_path(verified_metaflac_path) ||
        !is_absolute_windows_path(temporary_flac_path) ||
        !is_absolute_windows_path(temporary_cuesheet_path)) {
        result.error_code = "FLAC_CUESHEET_IMPORT_PATH_INVALID";
        result.diagnostic = "The verified tool and temporary import paths must be absolute Windows paths.";
        return result;
    }

    const auto flac_dot = temporary_flac_path.find_last_of(L'.');
    const auto flac_slash = temporary_flac_path.find_last_of(L"\\/");
    const auto flac_extension = flac_dot == std::wstring_view::npos
        ? std::wstring_view{}
        : temporary_flac_path.substr(flac_dot);
    const bool is_flac = flac_extension.size() == 5
        && ::towlower(flac_extension[0]) == L'.'
        && ::towlower(flac_extension[1]) == L'f'
        && ::towlower(flac_extension[2]) == L'l'
        && ::towlower(flac_extension[3]) == L'a'
        && ::towlower(flac_extension[4]) == L'c';

    const auto cue_dot = temporary_cuesheet_path.find_last_of(L'.');
    const auto cue_slash = temporary_cuesheet_path.find_last_of(L"\\/");
    const auto cue_extension = cue_dot == std::wstring_view::npos
        ? std::wstring_view{}
        : temporary_cuesheet_path.substr(cue_dot);
    const bool is_cue = cue_extension.size() == 4
        && ::towlower(cue_extension[0]) == L'.'
        && ::towlower(cue_extension[1]) == L'c'
        && ::towlower(cue_extension[2]) == L'u'
        && ::towlower(cue_extension[3]) == L'e';

    if (!is_flac || flac_dot < flac_slash ||
        !is_cue || cue_dot < cue_slash) {
        result.error_code = "FLAC_CUESHEET_IMPORT_PATH_INVALID";
        result.diagnostic = "The temporary input files must use .flac and .cue extensions.";
        return result;
    }

    const DWORD flac_attributes =
        ::GetFileAttributesW(std::wstring(temporary_flac_path).c_str());
    const DWORD cue_attributes =
        ::GetFileAttributesW(std::wstring(temporary_cuesheet_path).c_str());
    if (flac_attributes == INVALID_FILE_ATTRIBUTES ||
        cue_attributes == INVALID_FILE_ATTRIBUTES ||
        (flac_attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
        (cue_attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        result.error_code = "FLAC_CUESHEET_IMPORT_FILE_UNAVAILABLE";
        result.win32_error = ::GetLastError();
        result.diagnostic = "The temporary FLAC or CUE file is unavailable.";
        return result;
    }

    try {
        const std::wstring executable(verified_metaflac_path);
        const std::wstring cue_path(temporary_cuesheet_path);
        const std::wstring flac_path(temporary_flac_path);

        if (replace_existing_cuesheet) {
            const std::wstring remove_arguments =
                L"--preserve-modtime --dont-use-padding --remove --block-type=CUESHEET " +
                quote_windows_argument(flac_path);
            std::string remove_diagnostics;
            bool remove_timed_out = false;
            bool remove_truncated = false;
            if (!capture_process_output(
                    executable, remove_arguments, 8192, 30000,
                    remove_diagnostics, result.exit_code, result.win32_error,
                    remove_timed_out, remove_truncated)) {
                result.has_exit_code = remove_timed_out;
                result.error_code = remove_timed_out
                    ? "FLAC_CUESHEET_REMOVE_TIMEOUT"
                    : "FLAC_CUESHEET_REMOVE_PROCESS_FAILED";
                result.diagnostic = remove_timed_out
                    ? "The temporary FLAC CUESHEET removal exceeded its time limit."
                    : "metaflac could not remove the old CUESHEET from the temporary FLAC copy.";
                return result;
            }
            result.has_exit_code = true;
            if (result.exit_code != 0) {
                result.error_code = "FLAC_CUESHEET_REMOVE_FAILED";
                result.diagnostic = remove_truncated
                    ? "metaflac rejected removal of the old CUESHEET; diagnostic output was truncated."
                    : "metaflac rejected removal of the old CUESHEET.";
                return result;
            }
        }

        const std::wstring import_arguments =
            L"--preserve-modtime --dont-use-padding --no-cued-seekpoints --import-cuesheet-from=" +
            quote_windows_argument(cue_path) + L" " +
            quote_windows_argument(flac_path);

        std::string diagnostics;
        bool timed_out = false;
        bool truncated = false;
        if (!capture_process_output(
                executable, import_arguments, 8192, 30000,
                diagnostics, result.exit_code, result.win32_error,
                timed_out, truncated)) {
            result.has_exit_code = timed_out;
            result.error_code = timed_out
                ? "FLAC_CUESHEET_IMPORT_TIMEOUT"
                : "FLAC_CUESHEET_IMPORT_PROCESS_FAILED";
            result.diagnostic = timed_out
                ? "The native FLAC CUESHEET import exceeded its time limit."
                : "The verified metaflac process could not complete the temporary CUESHEET import.";
            return result;
        }

        result.has_exit_code = true;
        if (result.exit_code != 0) {
            result.error_code = "FLAC_CUESHEET_IMPORT_FAILED";
            result.diagnostic = truncated
                ? "metaflac rejected the temporary CUESHEET import; diagnostic output was truncated."
                : "metaflac rejected the temporary CUESHEET import.";
            return result;
        }

        result.success = true;
        result.diagnostic = truncated
            ? "The temporary CUESHEET import completed; diagnostic output was truncated."
            : "The temporary CUESHEET import completed.";
        return result;
    } catch (...) {
        result.error_code = "FLAC_CUESHEET_IMPORT_INTERNAL_ERROR";
        result.diagnostic = "The Bridge could not allocate resources for the temporary CUESHEET import.";
        return result;
    }
}

} // namespace craybridge::tools
