#pragma once

#include <QStringList>
#include <QWidget>

class QVBoxLayout;

// Shown when nothing is open: the two ways in, and recent runs as clickable cards.
class WelcomePage : public QWidget {
    Q_OBJECT
public:
    explicit WelcomePage(QWidget *parent = nullptr);
    void setRecentRuns(const QStringList &runDirectories);

signals:
    void openImageRequested();
    void openRunRequested();
    void recentRunRequested(const QString &runDirectory);

private:
    QVBoxLayout *recent_layout_ = nullptr;
    QWidget *recent_box_ = nullptr;
};
