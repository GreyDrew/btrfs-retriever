/**
 * @file job_controller.cpp
 * @brief Qt signal adapter for JobRunner.
 *
 * This file bridges the engine-level JobRunner (which uses std::function
 * callbacks on worker threads) to Qt's signal/slot mechanism. The controller
 * sets up the callbacks in its constructor to emit Qt signals, which Qt
 * automatically marshals to the main thread when the receiver is on a
 * different thread (Qt::AutoConnection).
 */

#include "job_controller.hpp"


JobController::JobController(QObject *parent)
    : QObject(parent)
    , runner_(std::make_unique<bfr::gui::JobRunner>())
{
    // Wire JobRunner callbacks to emit Qt signals.
    // These callbacks run on the worker thread; Qt will marshal the signals
    // to the main thread automatically.
    runner_->set_state_callback(
        [this](bfr::gui::JobState state, const std::string &message) {
            emit stateChanged(state, QString::fromStdString(message));
        });

    runner_->set_progress_callback(
        [this](const bfr::gui::JobProgress &progress) {
            emit progressUpdated(progress);
        });

    runner_->set_completion_callback(
        [this](const bfr::gui::JobResult &result) {
            emit completed(result);
        });
}

JobController::~JobController() = default;

void JobController::setApi(std::unique_ptr<bfr::gui::GuiApi> api) {
    api_ = std::move(api);
}

bfr::gui::GuiApi* JobController::api() const {
    return api_.get();
}

bool JobController::startScan(const std::string &run_directory) {
    if (!api_ || !runner_) return false;
    return runner_->start_scan(*api_, run_directory);
}

bool JobController::startScan(const bfr::gui::ScanRequest &request) {
    if (!api_ || !runner_) return false;
    return runner_->start_scan(*api_, request);
}

bool JobController::startRecover(const bfr::gui::RecoverRequest &request) {
    if (!api_ || !runner_) return false;
    return runner_->start_recover(*api_, request);
}

bool JobController::startExtract(const std::string &run_directory,
                                 const bfr::gui::ExtractionPolicy &policy,
                                 const std::vector<std::string> &paths) {
    if (!api_ || !runner_) return false;
    return runner_->start_extract(*api_, run_directory, policy, paths);
}

bool JobController::startVerify(const std::string &run_directory,
                                const std::vector<std::string> &paths) {
    if (!api_ || !runner_) return false;
    return runner_->start_verify(*api_, run_directory, paths);
}

bool JobController::startLoadRun(const std::string &run_directory) {
    if (!api_ || !runner_) return false;
    return runner_->start_load_run(*api_, run_directory);
}

void JobController::cancel() {
    if (runner_) {
        runner_->cancel();
    }
}

bool JobController::isRunning() const {
    return runner_ && runner_->is_running();
}

void JobController::onRunnerStateChanged(bfr::gui::JobState state, const std::string &message) {
    emit stateChanged(state, QString::fromStdString(message));
}

void JobController::onRunnerProgressUpdated(const bfr::gui::JobProgress &progress) {
    emit progressUpdated(progress);
}

void JobController::onRunnerCompleted(const bfr::gui::JobResult &result) {
    emit completed(result);
}
