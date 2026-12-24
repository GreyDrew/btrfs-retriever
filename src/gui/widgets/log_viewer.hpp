#ifndef LOG_VIEWER_HPP
#define LOG_VIEWER_HPP

/**
 * @file log_viewer.hpp
 * @brief Widget for streaming operation logs and command output
 */

#include <QWidget>
#include <QString>

class QTextEdit;
class QVBoxLayout;

class LogViewer : public QWidget {
    Q_OBJECT

public:
    explicit LogViewer(QWidget *parent = nullptr);
    ~LogViewer() override;

    /**
     * @brief Append a new line to the log
     */
    void appendLog(const QString &message);

private:
    void setupUi();

    QTextEdit *log_text_;
};

#endif // LOG_VIEWER_HPP