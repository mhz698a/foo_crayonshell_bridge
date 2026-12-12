#include "../src/media_tool_job_manager.h"

#include <Windows.h>
#include <iterator>

#include <chrono>
#include <iostream>
#include <string>
#include <thread>

namespace {


std::wstring current_executable_path() {
    wchar_t buffer[32768]{};
    const DWORD length = ::GetModuleFileNameW(
        nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    return length > 0 && length < std::size(buffer)
        ? std::wstring(buffer, length)
        : std::wstring{};
}

int g_failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        ++g_failures;
        std::cerr << "FAILED: " << message << '\n';
    }
}

void test_verification_job_reports_invalid_path() {
    craybridge::api::MediaToolJobManager manager;
    expect(manager.start(), "media tool job manager must start");

    const auto tools = manager.verified_tools();
    expect(tools.size() == 4,
           "registry must expose exactly the four supported tool types");

    std::string job_id;
    const auto submitted = manager.submit_verification(
        craybridge::tools::ToolId::Metaflac,
        L"metaflac.exe",
        job_id);
    expect(submitted == craybridge::api::MediaToolJobSubmitStatus::Accepted,
           "verification request must be queued");
    expect(job_id.size() == 32,
           "verification job must return a 128-bit opaque ID");

    if (submitted == craybridge::api::MediaToolJobSubmitStatus::Accepted) {
        craybridge::api::MediaToolJobSnapshot snapshot{};
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(3);

        bool found = false;
        while (std::chrono::steady_clock::now() < deadline) {
            found = manager.query(job_id, snapshot);
            if (found && snapshot.status != "queued" &&
                snapshot.status != "running") {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        expect(found, "verification job must be queryable");
        expect(snapshot.status == "failed",
               "invalid executable path must fail without spawning a process");
        expect(snapshot.has_result,
               "terminal verification job must expose a result");
        expect(snapshot.error_code == "TOOL_PATH_INVALID",
               "verification job must preserve validation error code");
        expect(manager.cancel(job_id) ==
                   craybridge::api::MediaToolJobCancelStatus::AlreadyCompleted,
               "terminal verification job must not be cancellable");
    }

    manager.stop();
}


void test_successful_verification_registers_tool() {
    craybridge::api::MediaToolJobManager manager;
    expect(manager.start(), "media tool job manager must start for success test");

    const auto executable = current_executable_path();
    expect(!executable.empty(), "test executable path must be available");
    if (executable.empty()) {
        manager.stop();
        return;
    }

    std::string job_id;
    const auto submitted = manager.submit_verification(
        craybridge::tools::ToolId::Metaflac, executable, job_id);
    expect(submitted == craybridge::api::MediaToolJobSubmitStatus::Accepted,
           "valid process verification must be queued");

    if (submitted == craybridge::api::MediaToolJobSubmitStatus::Accepted) {
        craybridge::api::MediaToolJobSnapshot snapshot{};
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(3);
        bool found = false;
        while (std::chrono::steady_clock::now() < deadline) {
            found = manager.query(job_id, snapshot);
            if (found && snapshot.status != "queued" &&
                snapshot.status != "running") break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        expect(found && snapshot.status == "succeeded",
               "successful child verification must reach succeeded state");
        expect(snapshot.has_result && snapshot.success,
               "successful verification job must expose a positive result");
        expect(snapshot.version == "1.2.3",
               "manager must retain the version reported by the process");
        const auto verified = manager.verified_tools();
        expect(verified.size() == 4 && verified[0].verified,
               "successful verification must register the selected tool");
        std::wstring registered_path;
        expect(manager.get_verified_executable_path(
                   craybridge::tools::ToolId::Metaflac, registered_path),
               "native operation adapter must be able to resolve the verified executable");
        expect(registered_path == executable,
               "native registry must retain the normalized executable path");
        expect(!manager.get_verified_executable_path(
                   craybridge::tools::ToolId::MkvExtract, registered_path),
               "unverified tool must not expose an executable to native adapters");
    }

    manager.stop();
}

void test_invalid_tool_path_is_not_registered() {
    craybridge::api::MediaToolJobManager manager;
    expect(manager.start(), "media tool job manager must start for invalid path test");

    std::string job_id;
    const auto submitted = manager.submit_verification(
        craybridge::tools::ToolId::MkvExtract, L"mkvextract.exe", job_id);
    expect(submitted == craybridge::api::MediaToolJobSubmitStatus::Accepted,
           "invalid path verification must be queued for validation");
    if (submitted == craybridge::api::MediaToolJobSubmitStatus::Accepted) {
        craybridge::api::MediaToolJobSnapshot snapshot{};
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(3);
        bool found = false;
        while (std::chrono::steady_clock::now() < deadline) {
            found = manager.query(job_id, snapshot);
            if (found && snapshot.status != "queued" &&
                snapshot.status != "running") break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        expect(found && snapshot.status == "failed",
               "relative path must fail in the verification worker");
        expect(snapshot.error_code == "TOOL_PATH_INVALID",
               "relative path must report the expected validation error");
        const auto verified = manager.verified_tools();
        expect(verified.size() == 4 && !verified[1].verified,
               "failed verification must not register an executable");
    }

    manager.stop();
}


void test_queued_verification_can_be_cancelled() {
    craybridge::api::MediaToolJobManager manager;
    expect(manager.start(), "media tool job manager must start for queued cancellation test");

    const auto executable = current_executable_path();
    expect(!executable.empty(), "test executable path must be available");
    if (executable.empty()) {
        manager.stop();
        return;
    }

    ::SetEnvironmentVariableW(L"CRAYONSHELL_TEST_VERSION_DELAY_MS", L"1200");

    std::string first_job;
    std::string second_job;
    const auto first = manager.submit_verification(
        craybridge::tools::ToolId::Metaflac, executable, first_job);
    const auto second = manager.submit_verification(
        craybridge::tools::ToolId::MkvExtract, executable, second_job);
    expect(first == craybridge::api::MediaToolJobSubmitStatus::Accepted &&
               second == craybridge::api::MediaToolJobSubmitStatus::Accepted,
           "two verification jobs must occupy the available workers");

    bool both_running = false;
    const auto running_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < running_deadline) {
        craybridge::api::MediaToolJobSnapshot first_snapshot{};
        craybridge::api::MediaToolJobSnapshot second_snapshot{};
        const bool first_found = manager.query(first_job, first_snapshot);
        const bool second_found = manager.query(second_job, second_snapshot);
        if (first_found && second_found &&
            first_snapshot.status == "running" &&
            second_snapshot.status == "running") {
            both_running = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    expect(both_running,
           "both workers must be running before the third job is submitted");

    std::string queued_job;
    const auto third = manager.submit_verification(
        craybridge::tools::ToolId::Mp4Box, executable, queued_job);
    expect(third == craybridge::api::MediaToolJobSubmitStatus::Accepted,
           "third verification must enter the waiting queue");

    if (third == craybridge::api::MediaToolJobSubmitStatus::Accepted) {
        expect(manager.cancel(queued_job) ==
                   craybridge::api::MediaToolJobCancelStatus::Cancelled,
               "queued verification job must be cancellable");
        craybridge::api::MediaToolJobSnapshot cancelled{};
        expect(manager.query(queued_job, cancelled) &&
                   cancelled.status == "cancelled" && !cancelled.has_result,
               "cancelled queued job must not launch a process");
    }

    const auto completion_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (std::chrono::steady_clock::now() < completion_deadline) {
        craybridge::api::MediaToolJobSnapshot first_snapshot{};
        craybridge::api::MediaToolJobSnapshot second_snapshot{};
        const bool first_done = manager.query(first_job, first_snapshot) &&
            first_snapshot.status != "queued" && first_snapshot.status != "running";
        const bool second_done = manager.query(second_job, second_snapshot) &&
            second_snapshot.status != "queued" && second_snapshot.status != "running";
        if (first_done && second_done) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ::SetEnvironmentVariableW(L"CRAYONSHELL_TEST_VERSION_DELAY_MS", nullptr);
    manager.stop();
}

void test_unknown_job_is_not_cancellable() {
    craybridge::api::MediaToolJobManager manager;
    expect(manager.start(), "media tool job manager must start for cancellation test");
    expect(manager.cancel("00000000000000000000000000000000") ==
               craybridge::api::MediaToolJobCancelStatus::NotFound,
           "unknown media tool job must not be cancellable");
    manager.stop();
}

} // namespace

int run_media_tool_job_manager_tests() {
    test_verification_job_reports_invalid_path();
    test_successful_verification_registers_tool();
    test_invalid_tool_path_is_not_registered();
    test_queued_verification_can_be_cancelled();
    test_unknown_job_is_not_cancellable();

    if (g_failures != 0) {
        std::cerr << g_failures << " media tool job test(s) failed.\n";
        return 1;
    }

    std::cout << "All media tool job manager tests passed.\n";
    return 0;
}
