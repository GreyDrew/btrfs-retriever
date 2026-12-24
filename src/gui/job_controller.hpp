/**
 * @file job_controller.hpp
 * @brief Qt-friendly wrapper around JobRunner for the GUI.
 *
 * JobRunner is engine-level (no Qt). JobController adapts it to Qt signals so
 * the MainWindow can react to state changes, progress updates, and completion
 * through the standard signal/slot mechanism. It also owns the JobRunner and
 * the GuiApi pointer, so the window only has to talk to one object.
 *
 * Threading note: JobRunner invokes callbacks on the worker thread. This
 * controller re-emits them as Qt signals, which Qt automatically marshals to
 * the main thread when the connection type is Qt::AutoConnection (the default
 * for cross-thread signal/slot).
 */

#ifndef JOB_CONTROLLER_HPP
#define JOB_CONTROLLER_HPP

#include <QObject>
#include <QString>
#include <memory>
#include <string>
#include <vector>

#include "bfr/gui_api.hpp"
#include "bfr/job_runner.hpp"

class JobController : public QObject {
    Q_OBJECT

public:
    explicit JobController(QObject *parent = nullptr);
    ~JobController() override;

    // --- Api ownership ------------------------------------------------------
    // The controller takes ownership of the GuiApi. MainWindow constructs it
    // and hands it over at startup so the controller can drive all jobs.
    void setApi(std::unique_ptr<bfr::gui::GuiApi> api);
    bfr::gui::GuiApi* api() const;

    // --- Job starters -------------------------------------------------------
    // Each returns immediately; the actual work happens on a worker thread.
    // Completion is reported via the `completed` signal.

    /// Standard scan of the currently-open image into `run_directory`.
    bool startScan(const std::string &run_directory);

    /// Standard scan with a fully-specified request (root id, hash mode, etc.).
    bool startScan(const bfr::gui::ScanRequest &request);

    /// Deep recovery: sweep stale leaves, merge backup roots, rate findings.
    bool startRecover(const bfr::gui::RecoverRequest &request);

    /// Extract files from a previously-scanned run.
    bool startExtract(const std::string &run_directory,
                      const bfr::gui::ExtractionPolicy &policy,
                      const std::vector<std::string> &paths);

    /// Verify extracted files against the manifest checksums.
    bool startVerify(const std::string &run_directory,
                     const std::vector<std::string> &paths);

    /// Load an existing run directory into the UI without re-scanning.
    bool startLoadRun(const std::string &run_directory);

    // --- Control ------------------------------------------------------------
    void cancel();
    bool isRunning() const;

signals:
    /// Emitted when the job state machine transitions (Running, Completing, etc.).
    void stateChanged(bfr::gui::JobState state, const QString &message);

    /// Emitted periodically with a progress snapshot.
    void progressUpdated(const bfr::gui::JobProgress &progress);

    /// Emitted exactly once when a job reaches a terminal state.
    void completed(const bfr::gui::JobResult &result);

private slots:
    // Internal: re-emit JobRunner callbacks as Qt signals so they cross the
    // thread boundary safely.
    void onRunnerStateChanged(bfr::gui::JobState state, const std::string &message);
    void onRunnerProgressUpdated(const bfr::gui::JobProgress &progress);
    void onRunnerCompleted(const bfr::gui::JobResult &result);

private:
    std::unique_ptr<bfr::gui::GuiApi> api_;
    std::unique_ptr<bfr::gui::JobRunner> runner_;
};

#endif // JOB_CONTROLLER_HPP
