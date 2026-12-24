/**
 * @file log_viewer.cpp
 * @brief Implementation of the Log Viewer widget
 */

#include "log_viewer.hpp"

#include <QTextEdit>
#include <QVBoxLayout>
#include <QScrollBar>
#include <QFontDatabase>

LogViewer::LogViewer(QWidget *parent)
    : QWidget(parent)
{
    setupUi();
}

LogViewer::~LogViewer() = default;

void LogViewer::setupUi() {
    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);

    log_text_ = new QTextEdit(this);
    log_text_->setReadOnly(true);
    log_text_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    log_text_->setPlaceholderText("Operation logs will appear here...");
    
    layout->addWidget(log_text_);
}

void LogViewer::appendLog(const QString &message) {
    log_text_->append(message);
    // Auto-scroll to bottom
    log_text_->verticalScrollBar()->setValue(log_text_->verticalScrollBar()->maximum());
}

