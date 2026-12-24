#pragma once

#include <QDialog>

// About: icon, name, version and a short facts card, with Credits, License, Updates and
// Support one click away (each opens its own small dialog, like GTK's About box).
class AboutDialog : public QDialog {
    Q_OBJECT
public:
    // Which sub-dialog to open straight away. "About" opens none.
    enum Tab { About, Credits, License, Updates, Support };
    explicit AboutDialog(QWidget *parent = nullptr, Tab initial = About, bool checkNow = false);

    // Open just one sub-dialog, without the About box behind it.
    static void openUpdates(QWidget *parent);
    static void openSupport(QWidget *parent);

private:
    void showCredits();
    void showLicense();
    void showUpdates(bool checkNow);
};
