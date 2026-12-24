/**
 * @file main.cpp
 * @brief Entry point for the Btrfs Retriever GUI application.
 */
#include <QApplication>
#include <QCoreApplication>
#include <QCommandLineParser>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QIcon>
#include <QSettings>
#include <iostream>

#include "branding.hpp"
#include "mainwindow.hpp"
#include "theme.hpp"

int main(int argc, char *argv[]) {
    QApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);

    QApplication app(argc, argv);
    QApplication::setApplicationName(branding::kProduct);
    QApplication::setApplicationDisplayName(branding::kProduct);
    QApplication::setApplicationVersion(QStringLiteral(BTRFS_RETRIEVER_CLI_VERSION));
    QApplication::setOrganizationName(branding::kOrganization);
    QApplication::setDesktopFileName("btrfs-retriever");
    QApplication::setWindowIcon(QIcon(":/icons/icon.png"));
    if (!QFile::exists(":/icons/icon.png")) {
        // Resource missing from this build: list what the executable does contain.
        qWarning() << "icon resource :/icons/icon.png not found; embedded resources:";
        QDirIterator it(":", QDirIterator::Subdirectories);
        while (it.hasNext()) qWarning() << "  " << it.next();
    }

    // One theme table drives the palette and the stylesheet (see theme.cpp).
    theme::apply(QSettings().value("theme", "dark").toString());

    QCommandLineParser parser;
    parser.setApplicationDescription(branding::kTagline);
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption runOption("run", "Open an existing run directory", "path");
    QCommandLineOption imageOption("image", "Open an image file", "path");
    parser.addOption(runOption);
    parser.addOption(imageOption);
    parser.process(app);

    MainWindow mainWindow;
    if (parser.isSet(runOption)) {
        const QString runPath = parser.value(runOption);
        if (QDir(runPath).exists()) mainWindow.loadRun(runPath);
        else std::cerr << "Error: Run directory does not exist: " << runPath.toStdString() << std::endl;
    } else if (parser.isSet(imageOption)) {
        const QString imagePath = parser.value(imageOption);
        if (QFile::exists(imagePath)) mainWindow.openImage(imagePath);
        else std::cerr << "Error: Image file does not exist: " << imagePath.toStdString() << std::endl;
    }

    mainWindow.show();
    return app.exec();
}
