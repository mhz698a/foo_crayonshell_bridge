#include "../src/media_tool_job_manager.h"

#include <Windows.h>
#include <iterator>

#include <chrono>
#include <iostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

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


bool wait_for_terminal(
    const craybridge::api::MediaToolJobManager& manager,
    const std::string& job_id,
    craybridge::api::MediaToolJobSnapshot& snapshot,
    std::chrono::seconds timeout = std::chrono::seconds(3)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (!manager.query(job_id, snapshot)) return false;
        if (snapshot.status != "queued" && snapshot.status != "running") {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    return manager.query(job_id, snapshot) &&
           snapshot.status != "queued" && snapshot.status != "running";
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

    const auto before_verification = manager.submit_flac_cuesheet_edit(
        L"C:\\unverified.flac",
        "FILE \\"unverified.flac\\" WAVE\\nTRACK 01 AUDIO\\nINDEX 01 00:00:00\\n",
        std::string{});
    expect(before_verification ==
               craybridge::api::MediaToolJobSubmitStatus::ToolNotVerified,
           "FLAC edit jobs must be rejected until metaflac is verified");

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

        std::string edit_job_id;
        const auto edit_submitted = manager.submit_flac_cuesheet_edit(
            executable,
            "FILE \\"fixture.flac\\" WAVE\\nTRACK 01 AUDIO\\nINDEX 01 00:00:00\\n",
            edit_job_id);
        expect(edit_submitted ==
                   craybridge::api::MediaToolJobSubmitStatus::Accepted,
               "a FLAC edit job must be accepted after metaflac verification");
        if (edit_submitted ==
            craybridge::api::MediaToolJobSubmitStatus::Accepted) {
            craybridge::api::MediaToolJobSnapshot edit_snapshot{};
            expect(wait_for_terminal(manager, edit_job_id, edit_snapshot),
                   "FLAC edit job must reach a terminal state");
            expect(edit_snapshot.operation == "edit-flac-cuesheet",
                   "FLAC edit job must expose its typed operation");
            expect(edit_snapshot.status == "failed" &&
                       edit_snapshot.error_code == "FLAC_CUESHEET_NOT_AVAILABLE",
                   "invalid FLAC fixture must fail before any import or file write");
        }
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


void test_queue_capacity_running_cancel_and_shutdown() {
    craybridge::api::MediaToolJobManager manager;
    expect(manager.start(), "manager must start for queue and shutdown test");

    const auto executable = current_executable_path();
    expect(!executable.empty(), "test executable path must be available");
    if (executable.empty()) {
        manager.stop();
        return;
    }

    expect(::SetEnvironmentVariableW(
               L"CRAYONSHELL_TEST_VERSION_DELAY_MS", L"2800") != FALSE,
           "test child-process delay must be configured");

    std::string first_job;
    std::string second_job;
    const auto first = manager.submit_verification(
        craybridge::tools::ToolId::Metaflac, executable, first_job);
    const auto second = manager.submit_verification(
        craybridge::tools::ToolId::MkvExtract, executable, second_job);

    expect(first == craybridge::api::MediaToolJobSubmitStatus::Accepted &&
               second == craybridge::api::MediaToolJobSubmitStatus::Accepted,
           "both worker slots must accept one verification job");

    bool both_running = false;
    const auto running_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < running_deadline) {
        craybridge::api::MediaToolJobSnapshot first_snapshot{};
        craybridge::api::MediaToolJobSnapshot second_snapshot{};
        if (manager.query(first_job, first_snapshot) &&
            manager.query(second_job, second_snapshot) &&
            first_snapshot.status == "running" &&
            second_snapshot.status == "running") {
            both_running = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    expect(both_running,
           "the two configured workers must run independently");

    if (both_running) {
        expect(manager.cancel(first_job) ==
                   craybridge::api::MediaToolJobCancelStatus::Running,
               "a running child process must reject queue-only cancellation");
    }

    std::vector<std::string> queued_jobs;
    queued_jobs.reserve(16);
    for (std::size_t i = 0; i < 16 && both_running; ++i) {
        std::string queued_job;
        const auto submitted = manager.submit_verification(
            craybridge::tools::ToolId::Mp4Box, executable, queued_job);
        expect(submitted == craybridge::api::MediaToolJobSubmitStatus::Accepted,
               "the manager must accept all sixteen waiting queue slots");
        if (submitted == craybridge::api::MediaToolJobSubmitStatus::Accepted) {
            queued_jobs.push_back(std::move(queued_job));
        }
    }
    expect(queued_jobs.size() == 16,
           "the waiting queue must reach its exact configured capacity");

    std::string rejected_job = "unchanged";
    if (queued_jobs.size() == 16) {
        const auto overflow = manager.submit_verification(
            craybridge::tools::ToolId::Mp4Box, executable, rejected_job);
        expect(overflow == craybridge::api::MediaToolJobSubmitStatus::QueueFull,
               "the seventeenth waiting job must be rejected as queue full");
        expect(rejected_job == "unchanged",
               "a rejected request must not receive a job identifier");

        expect(manager.cancel(queued_jobs.front()) ==
                   craybridge::api::MediaToolJobCancelStatus::Cancelled,
               "cancelling a queued item must release one queue slot");

        std::string replacement_job;
        const auto replacement = manager.submit_verification(
            craybridge::tools::ToolId::Mp4Box, executable, replacement_job);
        expect(replacement == craybridge::api::MediaToolJobSubmitStatus::Accepted,
               "a new request must be accepted after a queued slot is released");

        manager.stop();

        craybridge::api::MediaToolJobSnapshot cancelled{};
        expect(manager.query(queued_jobs.front(), cancelled) &&
                   cancelled.status == "cancelled",
               "the explicitly cancelled queue item must remain queryable");

        for (std::size_t i = 1; i < queued_jobs.size(); ++i) {
            craybridge::api::MediaToolJobSnapshot snapshot{};
            expect(manager.query(queued_jobs[i], snapshot) &&
                       snapshot.status == "cancelled",
                   "Bridge shutdown must mark every waiting verification cancelled");
        }

        if (replacement == craybridge::api::MediaToolJobSubmitStatus::Accepted) {
            craybridge::api::MediaToolJobSnapshot replacement_snapshot{};
            expect(manager.query(replacement_job, replacement_snapshot) &&
                       replacement_snapshot.status == "cancelled",
                   "Bridge shutdown must cancel the replacement waiting job");
        }
    } else {
        manager.stop();
    }

    ::SetEnvironmentVariableW(L"CRAYONSHELL_TEST_VERSION_DELAY_MS", nullptr);

    craybridge::api::MediaToolJobSnapshot first_snapshot{};
    craybridge::api::MediaToolJobSnapshot second_snapshot{};
    expect(manager.query(first_job, first_snapshot) &&
               first_snapshot.status != "queued" &&
               first_snapshot.status != "running",
           "shutdown must wait for the first running verification to finish");
    expect(manager.query(second_job, second_snapshot) &&
               second_snapshot.status != "queued" &&
               second_snapshot.status != "running",
           "shutdown must wait for the second running verification to finish");
}


void test_concurrent_verification_supersedes_older_result() {
    craybridge::api::MediaToolJobManager manager;
    expect(manager.start(), "manager must start for superseded verification test");

    const auto executable = current_executable_path();
    expect(!executable.empty(), "test executable path must be available");
    if (executable.empty()) {
        manager.stop();
        return;
    }

    expect(::SetEnvironmentVariableW(
               L"CRAYONSHELL_TEST_VERSION_DELAY_MS", L"2200") != FALSE,
           "first verification delay must be configured");

    std::string older_job;
    const auto older_submit = manager.submit_verification(
        craybridge::tools::ToolId::Metaflac, executable, older_job);
    expect(older_submit == craybridge::api::MediaToolJobSubmitStatus::Accepted,
           "first verification attempt must be accepted");

    bool older_running = false;
    const auto running_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < running_deadline) {
        craybridge::api::MediaToolJobSnapshot snapshot{};
        if (manager.query(older_job, snapshot) &&
            snapshot.status == "running") {
            older_running = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    expect(older_running,
           "first verification must enter the running state before replacement");

    // Give CreateProcess time to inherit the delayed environment. The second
    // attempt then starts without the delay and should finish first.
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    expect(::SetEnvironmentVariableW(
               L"CRAYONSHELL_TEST_VERSION_DELAY_MS", nullptr) != FALSE,
           "second verification must run without the test delay");

    std::string newer_job;
    const auto newer_submit = manager.submit_verification(
        craybridge::tools::ToolId::Metaflac, executable, newer_job);
    expect(newer_submit == craybridge::api::MediaToolJobSubmitStatus::Accepted,
           "replacement verification attempt must be accepted");

    if (newer_submit == craybridge::api::MediaToolJobSubmitStatus::Accepted) {
        craybridge::api::MediaToolJobSnapshot newer_snapshot{};
        expect(wait_for_terminal(manager, newer_job, newer_snapshot),
               "newer verification must reach a terminal state");
        expect(newer_snapshot.status == "succeeded",
               "newer verification attempt must succeed");
    }

    craybridge::api::MediaToolJobSnapshot older_snapshot{};
    expect(wait_for_terminal(
               manager, older_job, older_snapshot, std::chrono::seconds(4)),
           "older verification must eventually reach a terminal state");
    expect(older_snapshot.status == "superseded",
           "older result must not replace a newer verification attempt");

    std::wstring registered_path;
    expect(manager.get_verified_executable_path(
               craybridge::tools::ToolId::Metaflac, registered_path),
           "newer successful verification must remain registered");
    expect(registered_path == executable,
           "registered executable must belong to the accepted newer verification");

    ::SetEnvironmentVariableW(L"CRAYONSHELL_TEST_VERSION_DELAY_MS", nullptr);
    manager.stop();
}

void test_job_history_is_bounded_and_evicts_oldest_terminal_records() {
    craybridge::api::MediaToolJobManager manager;
    expect(manager.start(), "manager must start for history-retention test");

    std::vector<std::string> job_ids;
    job_ids.reserve(130);

    for (std::size_t i = 0; i < 130; ++i) {
        std::string job_id;
        const auto submitted = manager.submit_verification(
            craybridge::tools::ToolId::Metaflac, L"relative.exe", job_id);
        expect(submitted == craybridge::api::MediaToolJobSubmitStatus::Accepted,
               "sequential invalid-path jobs must be accepted");
        if (submitted != craybridge::api::MediaToolJobSubmitStatus::Accepted) {
            break;
        }

        job_ids.push_back(job_id);
        craybridge::api::MediaToolJobSnapshot snapshot{};
        expect(wait_for_terminal(manager, job_id, snapshot),
               "each history fixture job must reach a terminal state");
        expect(snapshot.status == "failed" &&
                   snapshot.error_code == "TOOL_PATH_INVALID",
               "history fixtures must fail before creating child processes");
    }

    expect(job_ids.size() == 130,
           "the history test must submit all 130 sequential jobs");

    if (job_ids.size() == 130) {
        craybridge::api::MediaToolJobSnapshot snapshot{};
        expect(!manager.query(job_ids[0], snapshot),
               "the oldest terminal job must be evicted at the history limit");
        expect(!manager.query(job_ids[1], snapshot),
               "the second-oldest terminal job must be evicted next");
        expect(manager.query(job_ids[2], snapshot),
               "newer terminal jobs must remain available after pruning");
        expect(manager.query(job_ids.back(), snapshot),
               "the latest terminal job must remain queryable");
    }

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
    test_queue_capacity_running_cancel_and_shutdown();
    test_concurrent_verification_supersedes_older_result();
    test_job_history_is_bounded_and_evicts_oldest_terminal_records();
    test_unknown_job_is_not_cancellable();

    if (g_failures != 0) {
        std::cerr << g_failures << " media tool job test(s) failed.\n";
        return 1;
    }

    std::cout << "All media tool job manager tests passed.\n";
    return 0;
}
