/**
 * @file job_runner.cpp
 * @brief Implementation of the asynchronous JobRunner
 *
 * This file implements the threading logic, state management, and callback
 * dispatching for long-running operations. It uses std::thread for portability
 * and std::atomic for lock-free cancellation signaling.
 *
 * Thread Safety Model:
 * - pimpl_->state_ is protected by pimpl_->mutex_
 * - pimpl_->cancel_requested_ is atomic (lock-free)
 * - A separate lifecycle mutex serializes starting a job, cancelling and
 *   destroying the runner, so a worker thread can be joined (or detached when a
 *   callback re-enters the runner) before the member is reused.
 * - Callbacks are invoked without any lock held and on the worker thread.
 *   NOTE: The GUI layer (Qt) is responsible for marshaling these callbacks
 *   to the main thread using QMetaObject::invokeMethod or signal/slot connections.
 */

#include "bfr/job_runner.hpp"
#include <algorithm>
#include <utility>

namespace bfr::gui {

namespace {

// What the GUI shows for a failed job: the message, then the technical details.
std::string error_text(const GuiError& error) {
    return error.details.empty() ? error.message : error.message + "\n" + error.details;
}

}  // namespace

// ============================================================================
// Internal Implementation Structure
// ============================================================================

struct JobRunner::Impl {
    // State
    JobState state = JobState::Idle;
    JobType current_job_type = JobType::Scan;
    std::atomic<bool> cancel_requested{false};

    // Progress tracking
    JobProgress progress{};
    std::chrono::steady_clock::time_point start_time;

    // Result storage
    std::optional<JobResult> result;

    // Threading
    std::thread worker_thread;
    bool worker_running = false;  // true until the worker is completely done
    mutable std::mutex mutex;
    // Serializes start/cancel/destroy so worker_thread is not reused while a
    // previous worker is still joinable. Never held while waiting for the job.
    std::mutex lifecycle_mutex;
    std::condition_variable cv;

    // Callbacks
    StateChangeCallback on_state_change;
    ProgressUpdateCallback on_progress_update;
    CompletionCallback on_completion;

    // The runner is busy from the moment a job is queued until its worker has
    // published the final state. "Completing" is deliberately included: a
    // cancellation request moves the state there while the worker is still
    // unwinding, and reusing the thread in that window is what used to crash.
    bool busy_locked() const {
        return state == JobState::Running || state == JobState::Queued ||
               state == JobState::Completing;
    }

    // Includes the tail of the worker after the final state is published, when
    // completion callbacks are still running. A new job may only start, and the
    // old thread may only be joined, once this is false.
    bool active_locked() const { return busy_locked() || worker_running; }

    // Helper to update state safely
    void set_state(JobState new_state, const std::string& msg = "") {
        StateChangeCallback cb;
        {
            std::lock_guard<std::mutex> lock(mutex);
            state = new_state;
            cb = on_state_change;
        }
        cv.notify_all();
        // Called without the lock held, so a callback may call back into the
        // runner. It runs on the worker thread: a GUI must marshal to its own.
        if (cb) cb(new_state, msg);
    }

    // Helper to update progress safely
    void update_progress(uint64_t curr, uint64_t total, const std::string& msg) {
        JobProgress snapshot;
        ProgressUpdateCallback cb;
        {
            std::lock_guard<std::mutex> lock(mutex);
            progress.current = curr;
            progress.total = total;
            progress.message = msg;

            if (total > 0) {
                progress.percentage = (static_cast<double>(curr) / static_cast<double>(total)) * 100.0;
            } else {
                progress.percentage = -1.0;
            }

            const auto now = std::chrono::steady_clock::now();
            progress.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - start_time);

            // Simple ETA calculation
            if (total > 0 && curr > 0 && progress.percentage > 0) {
                double ms_per_unit = static_cast<double>(progress.elapsed.count()) / static_cast<double>(curr);
                uint64_t remaining_units = total - curr;
                long long eta_ms = static_cast<long long>(ms_per_unit * static_cast<double>(remaining_units));
                progress.eta = std::chrono::milliseconds(eta_ms);
            } else {
                progress.eta.reset();
            }

            snapshot = progress;
            cb = on_progress_update;
        }
        if (cb) cb(snapshot);
    }

    std::chrono::milliseconds elapsed_locked() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start_time);
    }

    // Publishes the result and the final state together, then (outside the
    // lock) runs the callbacks exactly once. Must be the last thing a worker
    // does: a callback may start a new job. The result is stored before the
    // state changes so a waiter that sees a final state always sees its result.
    void finish(JobResult res, const std::string& message) {
        StateChangeCallback state_cb;
        CompletionCallback completion_cb;
        const JobState final_state = res.final_state;
        {
            std::lock_guard<std::mutex> lock(mutex);
            result = res;
            state = final_state;
            state_cb = on_state_change;
            completion_cb = on_completion;
        }
        cv.notify_all();
        if (state_cb) state_cb(final_state, message);
        if (completion_cb) completion_cb(res);
    }
};

// ============================================================================
// Constructor/Destructor
// ============================================================================

JobRunner::JobRunner() : pimpl_(std::make_unique<Impl>()) {}

JobRunner::~JobRunner() {
    if (!pimpl_) return;
    // Ensure a worker is not left joinable (std::thread's destructor would
    // terminate the process). cancel() only moves a live job to Completing.
    cancel();
    if (pimpl_->worker_thread.joinable()) {
        if (pimpl_->worker_thread.get_id() == std::this_thread::get_id()) {
            pimpl_->worker_thread.detach();
        } else {
            pimpl_->worker_thread.join();
        }
    }
}

JobRunner::JobRunner(JobRunner&& other) noexcept : pimpl_(std::move(other.pimpl_)) {}

JobRunner& JobRunner::operator=(JobRunner&& other) noexcept {
    if (this != &other) {
        if (pimpl_) {
            cancel();
            if (pimpl_->worker_thread.joinable()) {
                if (pimpl_->worker_thread.get_id() == std::this_thread::get_id()) {
                    pimpl_->worker_thread.detach();
                } else {
                    pimpl_->worker_thread.join();
                }
            }
        }
        pimpl_ = std::move(other.pimpl_);
    }
    return *this;
}

// ============================================================================
// Callback Registration
// ============================================================================

void JobRunner::set_state_callback(StateChangeCallback cb) {
    std::lock_guard<std::mutex> lock(pimpl_->mutex);
    pimpl_->on_state_change = std::move(cb);
}

void JobRunner::set_progress_callback(ProgressUpdateCallback cb) {
    std::lock_guard<std::mutex> lock(pimpl_->mutex);
    pimpl_->on_progress_update = std::move(cb);
}

void JobRunner::set_completion_callback(CompletionCallback cb) {
    std::lock_guard<std::mutex> lock(pimpl_->mutex);
    pimpl_->on_completion = std::move(cb);
}

// ============================================================================
// Internal Job Execution Template
// ============================================================================

template<typename ResultType>
void JobRunner::run_job(JobType type, std::function<ResultType()> wrapped_op) {
    auto& impl = *pimpl_;

    // Only one start may enter at a time. Waiting for the job itself happens
    // without this lock; the mutex is held only to inspect/replace the thread.
    std::lock_guard<std::mutex> lifecycle(impl.lifecycle_mutex);

    {
        std::lock_guard<std::mutex> lock(impl.mutex);
        if (impl.active_locked()) return;  // busy, or previous worker not done
    }

    if (impl.worker_thread.joinable()) {
        if (impl.worker_thread.get_id() == std::this_thread::get_id()) {
            // A callback started a new job from the worker thread. The old
            // worker is about to return; let it go.
            impl.worker_thread.detach();
        } else {
            impl.worker_thread.join();
        }
    }

    {
        std::lock_guard<std::mutex> lock(impl.mutex);
        impl.state = JobState::Running;
        impl.worker_running = true;
        impl.current_job_type = type;
        impl.cancel_requested.store(false);
        impl.start_time = std::chrono::steady_clock::now();
        impl.progress = JobProgress{};
        impl.result.reset();
    }

    // Notify state change from the worker: a re-entrant state callback must not
    // run while the lifecycle mutex is held.
    try {
        impl.worker_thread = std::thread([&impl, type, op = std::move(wrapped_op)]() mutable {
            impl.set_state(JobState::Running, "Starting operation...");

            JobResult res;
            res.type = type;

            try {
                auto result_data = op();

                if (impl.cancel_requested.load()) {
                    res.final_state = JobState::Cancelled;
                    {
                        std::lock_guard<std::mutex> lock(impl.mutex);
                        res.duration = impl.elapsed_locked();
                    }
                    impl.finish(std::move(res), "Operation cancelled by user");
                } else {
                    impl.set_state(JobState::Completing, "Finalizing results...");
                    res.final_state = JobState::Completed;
                    {
                        std::lock_guard<std::mutex> lock(impl.mutex);
                        res.duration = impl.elapsed_locked();
                    }

                    if constexpr (std::is_same_v<ResultType, ScanResultSummary>) {
                        res.scan_result = result_data;
                    } else if constexpr (std::is_same_v<ResultType, ExtractionResult>) {
                        res.extraction_result = result_data;
                    } else if constexpr (std::is_same_v<ResultType, VerificationResult>) {
                        res.verification_result = result_data;
                    } else if constexpr (std::is_same_v<ResultType, RunMetadata>) {
                        res.run_metadata = result_data;
                    } else if constexpr (std::is_same_v<ResultType, RecoverySummary>) {
                        res.recovery_result = result_data;
                    }

                    impl.finish(std::move(res), "Operation completed successfully");
                }
            } catch (const std::exception& e) {
                res.final_state = JobState::Failed;
                {
                    std::lock_guard<std::mutex> lock(impl.mutex);
                    res.duration = impl.elapsed_locked();
                }
                res.error = GuiError(ErrorSeverity::Fatal, -1, e.what(), "", "job_runner");
                impl.finish(std::move(res), std::string("Error: ") + e.what());
            } catch (...) {
                res.final_state = JobState::Failed;
                {
                    std::lock_guard<std::mutex> lock(impl.mutex);
                    res.duration = impl.elapsed_locked();
                }
                res.error = GuiError(ErrorSeverity::Fatal, -1, "Unknown error", "", "job_runner");
                impl.finish(std::move(res), "Error: unknown exception");
            }

            // The thread may only be joined/reused after this point.
            {
                std::lock_guard<std::mutex> lock(impl.mutex);
                impl.worker_running = false;
            }
            impl.cv.notify_all();
        });
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(impl.mutex);
            impl.worker_running = false;
            impl.state = JobState::Failed;
        }
        impl.cv.notify_all();
    }
}

// ============================================================================
// Public Job Starters
// ============================================================================

bool JobRunner::start_scan(GuiApi& api, const std::string& run_directory) {
    ScanRequest request;
    request.run_directory = run_directory;
    return start_scan(api, request);
}

bool JobRunner::start_scan(GuiApi& api, const ScanRequest& request) {
    if (is_running()) return false;
    Impl* impl = pimpl_.get();

    std::function<ScanResultSummary()> wrapped = [&api, request, impl]() -> ScanResultSummary {
        auto res = api.scan_image(
            request,
            [impl](uint64_t curr, uint64_t total, const std::string& msg, bool& cancel) {
                impl->update_progress(curr, total, msg);
                cancel = impl->cancel_requested.load();
            },
            [](auto, const std::string&, const std::string&) {}
        );
        if (is_success(res)) {
            return get_value(res);
        }
        throw std::runtime_error(error_text(std::get<GuiError>(res)));
    };

    run_job(JobType::Scan, wrapped);
    return true;
}

bool JobRunner::start_extract(
    GuiApi& api,
    const std::string& run_directory,
    const ExtractionPolicy& policy,
    const std::vector<std::string>& paths_to_extract
) {
    if (is_running()) return false;
    Impl* impl = pimpl_.get();
    std::function<ExtractionResult()> wrapped = [&api, run_directory, policy, paths_to_extract, impl]() -> ExtractionResult {
        auto res = api.extract_files(
            run_directory, policy, paths_to_extract,
            [impl](uint64_t curr, uint64_t total, const std::string& msg, bool& cancel) {
                impl->update_progress(curr, total, msg);
                cancel = impl->cancel_requested.load();
            },
            [](auto, const std::string&, const std::string&) {}
        );
        if (is_success(res)) return get_value(res);
        throw std::runtime_error(error_text(std::get<GuiError>(res)));
    };
    run_job(JobType::Extract, wrapped);
    return true;
}

bool JobRunner::start_verify(
    GuiApi& api,
    const std::string& run_directory,
    const std::vector<std::string>& paths_to_verify
) {
    if (is_running()) return false;
    Impl* impl = pimpl_.get();
    std::function<VerificationResult()> wrapped = [&api, run_directory, paths_to_verify, impl]() -> VerificationResult {
        auto res = api.verify_extraction(
            run_directory, paths_to_verify,
            [impl](uint64_t curr, uint64_t total, const std::string& msg, bool& cancel) {
                impl->update_progress(curr, total, msg);
                cancel = impl->cancel_requested.load();
            },
            [](auto, const std::string&, const std::string&) {}
        );
        if (is_success(res)) return get_value(res);
        throw std::runtime_error(error_text(std::get<GuiError>(res)));
    };
    run_job(JobType::Verify, wrapped);
    return true;
}

bool JobRunner::start_load_run(GuiApi& api, const std::string& run_directory) {
    if (is_running()) return false;
    std::function<RunMetadata()> wrapped = [&api, run_directory]() -> RunMetadata {
        auto res = api.get_run_metadata(run_directory);
        if (is_success(res)) return get_value(res);
        throw std::runtime_error(error_text(std::get<GuiError>(res)));
    };
    run_job(JobType::LoadRun, wrapped);
    return true;
}

bool JobRunner::start_recover(GuiApi& api, const RecoverRequest& request) {
    if (is_running()) return false;
    Impl* impl = pimpl_.get();

    std::function<RecoverySummary()> wrapped = [&api, request, impl]() -> RecoverySummary {
        auto res = api.recover_deleted(
            request,
            [impl](uint64_t curr, uint64_t total, const std::string& msg, bool& cancel) {
                impl->update_progress(curr, total, msg);
                cancel = impl->cancel_requested.load();
            },
            [](auto, const std::string&, const std::string&) {}
        );
        if (is_success(res)) {
            return get_value(res);
        }
        throw std::runtime_error(error_text(std::get<GuiError>(res)));
    };

    run_job(JobType::Recover, wrapped);
    return true;
}

// ============================================================================
// Control & State Queries
// ============================================================================

void JobRunner::cancel() {
    if (!pimpl_) return;
    auto& impl = *pimpl_;
    std::lock_guard<std::mutex> lifecycle(impl.lifecycle_mutex);

    impl.cancel_requested.store(true);

    // Only a live job can be moved to "cancelling". If the runner is idle,
    // leave it usable instead of parking it in a busy state forever.
    bool live = false;
    {
        std::lock_guard<std::mutex> lock(impl.mutex);
        live = impl.state == JobState::Running || impl.state == JobState::Queued;
    }
    if (live) impl.set_state(JobState::Completing, "Cancelling...");
}

bool JobRunner::wait_for_completion(std::chrono::milliseconds timeout) {
    if (!pimpl_) return true;
    std::unique_lock<std::mutex> lock(pimpl_->mutex);

    const auto finished = [this] { return !pimpl_->active_locked(); };

    if (timeout.count() == 0) {
        // Wait indefinitely
        pimpl_->cv.wait(lock, finished);
        return true;
    }
    // Wait with timeout
    return pimpl_->cv.wait_for(lock, timeout, finished);
}

JobState JobRunner::get_state() const {
    if (!pimpl_) return JobState::Idle;
    std::lock_guard<std::mutex> lock(pimpl_->mutex);
    return pimpl_->state;
}

JobProgress JobRunner::get_progress() const {
    if (!pimpl_) return JobProgress{};
    std::lock_guard<std::mutex> lock(pimpl_->mutex);
    return pimpl_->progress;
}

std::optional<JobResult> JobRunner::get_result() const {
    if (!pimpl_) return std::nullopt;
    std::lock_guard<std::mutex> lock(pimpl_->mutex);
    return pimpl_->result;
}

bool JobRunner::is_running() const {
    if (!pimpl_) return false;
    std::lock_guard<std::mutex> lock(pimpl_->mutex);
    return pimpl_->active_locked();
}

JobType JobRunner::get_job_type() const {
    if (!pimpl_) return JobType::Scan;
    std::lock_guard<std::mutex> lock(pimpl_->mutex);
    return pimpl_->current_job_type;
}

std::chrono::milliseconds JobRunner::get_elapsed_time() const {
    if (!pimpl_) return std::chrono::milliseconds(0);
    std::lock_guard<std::mutex> lock(pimpl_->mutex);
    if (pimpl_->state == JobState::Idle) {
        return std::chrono::milliseconds(0);
    }
    return pimpl_->elapsed_locked();
}

} // namespace bfr::gui
