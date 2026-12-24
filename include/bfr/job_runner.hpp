#ifndef BFR_JOB_RUNNER_HPP
#define BFR_JOB_RUNNER_HPP

/**
 * @file job_runner.hpp
 * @brief Asynchronous job management for long-running GUI operations
 * 
 * This class provides a thread-safe way to run blocking operations (scan,
 * extract, verify, recover) in background threads while reporting progress and
 * supporting cancellation. It decouples the GUI main thread from heavy
 * I/O and computation.
 */

#include <string>
#include <functional>
#include <memory>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <optional>
#include <variant>
#include <thread>
#include "bfr/gui_api.hpp"

namespace bfr::gui {

// ============================================================================
// Job State & Types
// ============================================================================

/**
 * @brief Current state of a job
 */
enum class JobState {
    Idle,           ///< No job running
    Queued,         ///< Job created but not started
    Running,        ///< Job is actively executing
    Completing,     ///< Job finished, results being finalized
    Completed,      ///< Job finished successfully
    Cancelled,      ///< Job was cancelled by user
    Failed          ///< Job failed with error
};

/**
 * @brief Type of operation the job is performing
 */
enum class JobType {
    Scan,
    Extract,
    Verify,
    LoadRun,
    Recover         ///< Deleted-file recovery
};

/**
 * @brief Progress snapshot for UI updates
 */
struct JobProgress {
    uint64_t current;
    uint64_t total;
    double percentage;       ///< 0.0 to 100.0, or -1 if unknown
    std::string message;     ///< Human-readable status
    std::chrono::milliseconds elapsed;
    std::optional<std::chrono::milliseconds> eta; ///< Estimated time remaining
};

/**
 * @brief Complete result from a finished job
 */
struct JobResult {
    JobType type;
    JobState final_state;
    std::chrono::milliseconds duration;
    
    // Type-specific results (only one will be populated)
    std::optional<ScanResultSummary> scan_result;
    std::optional<ExtractionResult> extraction_result;
    std::optional<VerificationResult> verification_result;
    std::optional<RunMetadata> run_metadata;
    std::optional<RecoverySummary> recovery_result; ///< Set for Recover jobs
    
    // Error info if failed
    std::optional<GuiError> error;
};

// ============================================================================
// Callback Signatures
// ============================================================================

using StateChangeCallback = std::function<void(JobState new_state, const std::string& message)>;
using ProgressUpdateCallback = std::function<void(const JobProgress& progress)>;
using CompletionCallback = std::function<void(const JobResult& result)>;

// ============================================================================
// Job Runner Class
// ============================================================================

class JobRunner {
public:
    JobRunner();
    ~JobRunner();
    
    JobRunner(const JobRunner&) = delete;
    JobRunner& operator=(const JobRunner&) = delete;
    JobRunner(JobRunner&&) noexcept;
    JobRunner& operator=(JobRunner&&) noexcept;

    // ------------------------------------------------------------------------
    // Callback Registration
    // ------------------------------------------------------------------------
    void set_state_callback(StateChangeCallback cb);
    void set_progress_callback(ProgressUpdateCallback cb);
    void set_completion_callback(CompletionCallback cb);

    // ------------------------------------------------------------------------
    // Job Control
    // ------------------------------------------------------------------------
    bool start_scan(GuiApi& api, const std::string& run_directory);
    bool start_scan(GuiApi& api, const ScanRequest& request);
    
    bool start_extract(
        GuiApi& api,
        const std::string& run_directory,
        const ExtractionPolicy& policy,
        const std::vector<std::string>& paths_to_extract
    );
    
    bool start_verify(
        GuiApi& api,
        const std::string& run_directory,
        const std::vector<std::string>& paths_to_verify
    );
    
    bool start_load_run(GuiApi& api, const std::string& run_directory);
    
    /// Start a deleted-file recovery job (scans first if the run directory has no manifest)
    bool start_recover(GuiApi& api, const RecoverRequest& request);
    
    void cancel();
    bool wait_for_completion(std::chrono::milliseconds timeout = std::chrono::milliseconds(0));

    // ------------------------------------------------------------------------
    // State Queries
    // ------------------------------------------------------------------------
    JobState get_state() const;
    JobProgress get_progress() const;
    std::optional<JobResult> get_result() const;
    bool is_running() const;
    JobType get_job_type() const;
    std::chrono::milliseconds get_elapsed_time() const;

private:
    struct Impl;
    std::unique_ptr<Impl> pimpl_;
    
    template<typename ResultType>
    void run_job(JobType type, std::function<ResultType()> wrapped_op);
};

} // namespace bfr::gui

#endif // BFR_JOB_RUNNER_HPP
