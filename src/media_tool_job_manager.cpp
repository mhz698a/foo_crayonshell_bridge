#include "media_tool_job_manager.h"

#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <memory>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace craybridge::api {
namespace {

constexpr std::size_t kWorkerCount = 2;
constexpr std::size_t kQueueCapacity = 16;
constexpr std::size_t kMaximumRetainedJobs = 128;

enum class InternalJobState {
    Queued,
    Running,
    Succeeded,
    Failed,
    Cancelled,
    Superseded
};

const char* state_name(InternalJobState state) noexcept {
    switch (state) {
    case InternalJobState::Queued: return "queued";
    case InternalJobState::Running: return "running";
    case InternalJobState::Succeeded: return "succeeded";
    case InternalJobState::Failed: return "failed";
    case InternalJobState::Cancelled: return "cancelled";
    case InternalJobState::Superseded: return "superseded";
    }
    return "failed";
}

bool is_terminal(InternalJobState state) noexcept {
    return state != InternalJobState::Queued &&
           state != InternalJobState::Running;
}

bool generate_job_id(std::string& output) noexcept {
    std::array<unsigned char, 16> bytes{};
    if (::BCryptGenRandom(
            nullptr,
            bytes.data(),
            static_cast<ULONG>(bytes.size()),
            BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        return false;
    }

    constexpr char digits[] = "0123456789abcdef";
    output.clear();
    output.reserve(bytes.size() * 2);
    for (const auto byte : bytes) {
        output.push_back(digits[(byte >> 4) & 0x0f]);
        output.push_back(digits[byte & 0x0f]);
    }
    return true;
}

} // namespace

struct MediaToolJobManager::Impl {
    struct Job {
        std::string id;
        tools::ToolId tool = tools::ToolId::Metaflac;
        std::wstring executable_path;
        InternalJobState state = InternalJobState::Queued;
        std::string phase = "queued";
        std::uint64_t sequence = 0;
        std::uint64_t tool_epoch = 0;
        tools::ToolVerificationResult result;
        bool has_result = false;
    };

    struct RegisteredTool {
        std::wstring executable_path;
        std::string version;
        std::string architecture;
        std::uint64_t epoch = 0;
    };

    mutable std::mutex mutex;
    std::condition_variable condition;
    std::unordered_map<std::string, std::shared_ptr<Job>> jobs;
    std::unordered_map<std::string, RegisteredTool> registered_tools;
    std::unordered_map<std::string, std::uint64_t> tool_epochs;
    std::deque<std::string> queue;
    std::vector<std::thread> workers;
    bool started = false;
    bool stopping = false;
    std::uint64_t next_sequence = 1;

    void prune_completed_locked() {
        while (jobs.size() >= kMaximumRetainedJobs) {
            auto oldest = jobs.end();
            for (auto it = jobs.begin(); it != jobs.end(); ++it) {
                if (!is_terminal(it->second->state)) continue;
                if (oldest == jobs.end() ||
                    it->second->sequence < oldest->second->sequence) {
                    oldest = it;
                }
            }
            if (oldest == jobs.end()) return;
            jobs.erase(oldest);
        }
    }

    void worker_loop() noexcept {
        for (;;) {
            std::shared_ptr<Job> job;
            {
                std::unique_lock<std::mutex> lock(mutex);
                condition.wait(lock, [this] {
                    return stopping || !queue.empty();
                });

                if (stopping && queue.empty()) return;
                if (queue.empty()) continue;

                const auto id = std::move(queue.front());
                queue.pop_front();
                const auto found = jobs.find(id);
                if (found == jobs.end()) continue;

                job = found->second;
                if (job->state != InternalJobState::Queued) continue;
                job->state = InternalJobState::Running;
                job->phase = "probing-version";
            }

            auto result = tools::verify_tool_executable(
                job->tool, job->executable_path);

            {
                std::lock_guard<std::mutex> lock(mutex);
                job->result = std::move(result);
                job->has_result = true;
                const auto key = std::string(tools::tool_id_name(job->tool));
                const auto epoch = tool_epochs.find(key);
                const bool current = epoch != tool_epochs.end() &&
                                     epoch->second == job->tool_epoch;

                if (!current) {
                    job->state = InternalJobState::Superseded;
                    job->phase = "superseded";
                } else if (job->result.success) {
                    job->state = InternalJobState::Succeeded;
                    job->phase = "verified";
                    registered_tools[key] = RegisteredTool{
                        job->result.normalized_executable_path,
                        job->result.version,
                        job->result.architecture,
                        job->tool_epoch
                    };
                } else {
                    job->state = InternalJobState::Failed;
                    job->phase = "failed";
                    registered_tools.erase(key);
                }
            }
        }
    }
};

MediaToolJobManager::MediaToolJobManager()
    : impl_(std::make_unique<Impl>()) {}

MediaToolJobManager::~MediaToolJobManager() {
    stop();
}

bool MediaToolJobManager::start() noexcept {
    if (!impl_) return false;

    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->started) return !impl_->stopping;
        impl_->started = true;
        impl_->stopping = false;
    }

    try {
        impl_->workers.reserve(kWorkerCount);
        for (std::size_t i = 0; i < kWorkerCount; ++i) {
            impl_->workers.emplace_back([state = impl_.get()] {
                state->worker_loop();
            });
        }
        return true;
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            impl_->stopping = true;
        }
        impl_->condition.notify_all();
        for (auto& worker : impl_->workers) {
            if (worker.joinable()) worker.join();
        }
        impl_->workers.clear();
        return false;
    }
}

void MediaToolJobManager::stop() noexcept {
    if (!impl_) return;

    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->stopping = true;

        for (const auto& id : impl_->queue) {
            const auto found = impl_->jobs.find(id);
            if (found != impl_->jobs.end() &&
                found->second->state == InternalJobState::Queued) {
                found->second->state = InternalJobState::Cancelled;
                found->second->phase = "cancelled";
            }
        }
        impl_->queue.clear();
    }

    impl_->condition.notify_all();
    for (auto& worker : impl_->workers) {
        if (worker.joinable()) worker.join();
    }
    impl_->workers.clear();
}

MediaToolJobSubmitStatus MediaToolJobManager::submit_verification(
    tools::ToolId tool,
    std::wstring executable_path,
    std::string& job_id) noexcept {
    if (!impl_) return MediaToolJobSubmitStatus::InternalError;

    std::string identifier;
    if (!generate_job_id(identifier)) {
        return MediaToolJobSubmitStatus::IdentifierFailure;
    }

    try {
        auto job = std::make_shared<Impl::Job>();
        job->id = identifier;
        job->tool = tool;
        job->executable_path = std::move(executable_path);

        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->started || impl_->stopping) {
            return MediaToolJobSubmitStatus::ServiceStopping;
        }
        if (impl_->queue.size() >= kQueueCapacity) {
            return MediaToolJobSubmitStatus::QueueFull;
        }

        impl_->prune_completed_locked();
        if (impl_->jobs.size() >= kMaximumRetainedJobs) {
            return MediaToolJobSubmitStatus::InternalError;
        }

        const auto key = std::string(tools::tool_id_name(tool));
        job->tool_epoch = ++impl_->tool_epochs[key];
        impl_->registered_tools.erase(key);
        job->sequence = impl_->next_sequence++;
        impl_->jobs.emplace(identifier, job);
        try {
            impl_->queue.push_back(identifier);
        } catch (...) {
            impl_->jobs.erase(identifier);
            throw;
        }

        job_id = identifier;
        impl_->condition.notify_one();
        return MediaToolJobSubmitStatus::Accepted;
    } catch (...) {
        return MediaToolJobSubmitStatus::InternalError;
    }
}

bool MediaToolJobManager::query(
    std::string_view job_id,
    MediaToolJobSnapshot& output) const noexcept {
    if (!impl_) return false;

    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        const auto found = impl_->jobs.find(std::string(job_id));
        if (found == impl_->jobs.end()) return false;

        const auto& job = *found->second;
        output.id = job.id;
        output.tool_id = std::string(tools::tool_id_name(job.tool));
        output.status = state_name(job.state);
        output.phase = job.phase;
        output.has_result = job.has_result;

        if (job.has_result) {
            output.success = job.result.success &&
                             job.state == InternalJobState::Succeeded;
            output.error_code = job.result.error_code;
            output.version = job.result.version;
            output.architecture = job.result.architecture;
            output.diagnostic = job.result.diagnostic;
            output.exit_code = job.result.exit_code;
            output.win32_error = job.result.win32_error;
            output.has_exit_code = job.result.has_exit_code;
            output.output_truncated = job.result.output_truncated;
        }
        return true;
    } catch (...) {
        return false;
    }
}

MediaToolJobCancelStatus MediaToolJobManager::cancel(
    std::string_view job_id) noexcept {
    if (!impl_) return MediaToolJobCancelStatus::NotFound;

    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        const auto found = impl_->jobs.find(std::string(job_id));
        if (found == impl_->jobs.end()) {
            return MediaToolJobCancelStatus::NotFound;
        }

        auto& job = *found->second;
        if (job.state == InternalJobState::Running) {
            return MediaToolJobCancelStatus::Running;
        }
        if (job.state != InternalJobState::Queued) {
            return MediaToolJobCancelStatus::AlreadyCompleted;
        }

        job.state = InternalJobState::Cancelled;
        job.phase = "cancelled";
        const auto queued = std::find(
            impl_->queue.begin(), impl_->queue.end(), job.id);
        if (queued != impl_->queue.end()) impl_->queue.erase(queued);
        return MediaToolJobCancelStatus::Cancelled;
    } catch (...) {
        return MediaToolJobCancelStatus::NotFound;
    }
}

bool MediaToolJobManager::get_verified_executable_path(
    tools::ToolId tool,
    std::wstring& output) const noexcept {
    output.clear();
    if (!impl_) return false;

    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        const auto found = impl_->registered_tools.find(
            std::string(tools::tool_id_name(tool)));
        if (found == impl_->registered_tools.end()) return false;
        output = found->second.executable_path;
        return !output.empty();
    } catch (...) {
        output.clear();
        return false;
    }
}

std::vector<VerifiedToolSnapshot> MediaToolJobManager::verified_tools() const {
    std::vector<VerifiedToolSnapshot> output;
    if (!impl_) return output;

    std::lock_guard<std::mutex> lock(impl_->mutex);
    constexpr tools::ToolId ids[] = {
        tools::ToolId::Metaflac,
        tools::ToolId::MkvExtract,
        tools::ToolId::MkvPropEdit,
        tools::ToolId::Mp4Box
    };
    output.reserve(std::size(ids));

    for (const auto id : ids) {
        VerifiedToolSnapshot snapshot{};
        snapshot.tool_id = std::string(tools::tool_id_name(id));
        const auto found = impl_->registered_tools.find(snapshot.tool_id);
        if (found != impl_->registered_tools.end()) {
            snapshot.verified = true;
            snapshot.version = found->second.version;
            snapshot.architecture = found->second.architecture;
        }
        output.push_back(std::move(snapshot));
    }
    return output;
}

} // namespace craybridge::api
