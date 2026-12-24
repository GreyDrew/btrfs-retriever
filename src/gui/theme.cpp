#include "theme.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QColor>
#include <QEasingCurve>
#include <QEvent>
#include <QFontMetrics>
#include <QIcon>
#include <QPropertyAnimation>
#include <QPalette>
#include <QStyle>
#include <QToolButton>
#include <QWidget>

namespace theme {

namespace {

const Palette kPalettes[] = {
    {"dark", "Dark", true, "#131316", "#1c1c21", "#23232a", "#2a2a30", "#e4e4e7", "#a1a1aa", "#71717a", "#18181b",
     "#017a6a", "#016558", "#ffffff", "#2dd4bf", "rgba(1,140,121,0.30)", "#10b981", "#f59e0b", "#f43f5e"},
    {"light", "Light", false, "#f7f7f8", "#ffffff", "#eeeef1", "#d4d4d8", "#18181b", "#52525b", "#8a8a93", "#f1f1f3",
     "#01796a", "#016558", "#ffffff", "#01796a", "rgba(1,121,106,0.18)", "#047857", "#b45309", "#be123c"},
    {"forest", "Forest", true, "#02211e", "#07302b", "#0e3f39", "#2c5d56", "#f4eedd", "#b9cfc8", "#6a8c85", "#052925",
     "#e8d9b5", "#f5ead0", "#02211e", "#e8d9b5", "#1d5c53", "#52e0a0", "#f2c14e", "#ff8f8f"},
};

QString g_current = "dark";

QColor c(const char *hex) { return QColor(QString::fromLatin1(hex)); }

QString qs(const char *s) { return QString::fromLatin1(s); }

QString build(const Palette &p) {
    // Placeholders: %base %surface ... are replaced below. Fonts and sizes live here too.
    QString s = QStringLiteral(R"(
* { font-family: "Segoe UI", "Noto Sans", "DejaVu Sans", sans-serif; font-size: 12px; }
QMainWindow, QWidget#centralRoot, QDialog { background-color: %base; color: %text; }
QToolTip { background-color: %surface; color: %text; border: 1px solid %border; padding: 4px 6px; }

QMenuBar { background-color: %surface; color: %muted; border-bottom: 1px solid %border; padding: 2px 6px; }
QMenuBar::item { padding: 4px 8px; background: transparent; border-radius: 4px; }
QMenuBar::item:selected { background: %elevated; color: %text; }
QMenu { background-color: %surface; color: %text; border: 1px solid %border; border-radius: 4px; }
QMenu::item { padding: 6px 24px 6px 12px; border-radius: 4px; }
QMenu::item:selected { background-color: %elevated; color: %text; }
QMenu::item:disabled { color: %disabled; }
QMenu::separator { height: 1px; background: %border; margin: 4px 0; }

QFrame#toolbar { background-color: %surface; border: none; border-bottom: 1px solid %border; }
QToolButton, QPushButton {
    background-color: transparent; color: %text; border: 1px solid %border;
    padding: 6px 14px; border-radius: 6px; min-height: 22px; font-weight: 500;
}
QToolButton:hover, QPushButton:hover { background-color: %elevated; }
QToolButton:pressed, QPushButton:pressed { background-color: %border; }
QToolButton:checked, QPushButton:checked { background-color: %selection; border-color: %accentFg; color: %text; }
QToolButton:disabled, QPushButton:disabled { color: %disabled; border-color: transparent; background: transparent; }
QToolButton#primaryBtn, QPushButton#primaryBtn, QPushButton:default {
    background-color: %accent; color: %accentText; border: 1px solid %accent; font-weight: 600;
}
QToolButton#primaryBtn:hover, QPushButton#primaryBtn:hover, QPushButton:default:hover { background-color: %accentHover; border-color: %accentHover; }
QToolButton#primaryBtn:disabled, QPushButton#primaryBtn:disabled { background-color: transparent; color: %disabled; border-color: %border; }
QToolButton#flatBtn, QToolButton#copyBtn, QPushButton#flatBtn, QPushButton#breadcrumb {
    background: transparent; border: none; color: %muted; padding: 3px 6px; min-height: 0; border-radius: 4px; text-align: left;
}
QToolButton#flatBtn:hover, QToolButton#copyBtn:hover, QPushButton#flatBtn:hover, QPushButton#breadcrumb:hover { background: %elevated; color: %text; }

QFrame#workspaceHeader { background-color: %base; border: none; border-bottom: 1px solid %border; }
QLabel#wsLabel { color: %muted; font-size: 11px; font-weight: 600; }
QLabel#wsValue { color: %text; font-weight: 500; }
QLabel#wsValueGood { color: %success; font-weight: 600; }
QLabel#dot { font-size: 8px; color: %success; }
QLabel#dot[tone="warning"] { color: %warning; }
QLabel#dot[tone="error"] { color: %error; }
QLabel[tone="success"] { color: %success; font-weight: 600; }
QLabel[tone="warning"] { color: %warning; font-weight: 600; }
QLabel[tone="error"] { color: %error; font-weight: 600; }
QLabel[tone="muted"] { color: %muted; }

QFrame#pane, QFrame#paneCenter { background-color: %base; border: none; }
QLabel#paneHeader { background-color: %surface; color: %muted; font-size: 11px; font-weight: 600; padding: 10px 16px; border-bottom: 1px solid %border; }
QLabel#logTitle { color: %muted; font-size: 11px; font-weight: 600; padding: 10px 0; background: transparent; }

QFrame#badge { background: %surface; border: 1px solid %border; border-radius: 6px; }
QFrame#badge QLabel { background: transparent; border: none; font-weight: 500; }
QFrame#searchRow, QFrame#logHeader { background-color: %surface; border: none; border-bottom: 1px solid %border; }
QFrame#hexHeader { background-color: %surface; border: none; border-top: 1px solid %border; border-bottom: 1px solid %border; }
QLabel#hexLabel { color: %muted; font-size: 11px; font-weight: 600; font-family: "Consolas", "Cascadia Mono", "DejaVu Sans Mono", monospace; }

QTreeView#scopeTree, QTreeView#manifestTree {
    background-color: %base; color: %text; border: none; outline: 0;
    font-family: "Consolas", "Cascadia Mono", "DejaVu Sans Mono", monospace;
}
QTreeView#manifestTree { alternate-background-color: %altRow; }
QTreeView::item { padding: 7px 14px; border: none; color: %text; border-left: 2px solid transparent; }
QTreeView::item:hover { background-color: %surface; }
QTreeView::item:selected { background-color: %selection; color: %text; border-left: 2px solid %accentFg; }
QHeaderView::section { background-color: %surface; color: %muted; padding: 8px 14px; border: none; border-right: 1px solid %border; border-bottom: 1px solid %border; font-weight: 600; font-size: 11px; }

QLineEdit, QComboBox, QSpinBox, QPlainTextEdit, QTextEdit { background-color: %surface; color: %text; border: 1px solid %border; padding: 5px 9px; border-radius: 6px; selection-background-color: %selection; selection-color: %text; }
QLineEdit:focus, QComboBox:focus { border-color: %accentFg; }
QComboBox QAbstractItemView { background: %surface; color: %text; border: 1px solid %border; selection-background-color: %selection; selection-color: %text; }
QComboBox::drop-down { border: none; width: 22px; }
QPlainTextEdit#hexView { background-color: %base; border: none; padding: 12px 16px; font-family: "Consolas", "Cascadia Mono", "DejaVu Sans Mono", monospace; border-radius: 0; }
QTextEdit#logView { background-color: %surface; border: none; padding: 8px 16px; font-family: "Consolas", "Cascadia Mono", "DejaVu Sans Mono", monospace; border-radius: 0; }

QFrame#statsBar, QFrame#inspectorMeta { background-color: %base; border: none; border-bottom: 1px solid %border; }
QLabel#statText, QLabel#metaKey { color: %muted; }
QLabel#metaVal { color: %text; font-family: "Consolas", "Monaco", "DejaVu Sans Mono", monospace; }
QLabel#metaVal[tone="success"] { color: %success; font-weight: 600; }
QLabel#metaVal[tone="warning"] { color: %warning; font-weight: 600; }
QLabel#metaVal[tone="error"] { color: %error; font-weight: 600; }
QLabel#metaVal[tone="muted"] { color: %muted; }

QCheckBox, QRadioButton { spacing: 8px; color: %text; background: transparent; }
QCheckBox:disabled, QRadioButton:disabled, QGroupBox:disabled { color: %disabled; }
QCheckBox::indicator, QRadioButton::indicator, QGroupBox::indicator { width: 14px; height: 14px; border: 1.5px solid %muted; background: %surface; }
QCheckBox::indicator, QGroupBox::indicator { border-radius: 4px; }
QRadioButton::indicator { border-radius: 8px; }
QCheckBox::indicator:checked, QRadioButton::indicator:checked, QGroupBox::indicator:checked { background: %accentFg; border-color: %accentFg; }
QCheckBox::indicator:disabled, QRadioButton::indicator:disabled, QGroupBox::indicator:disabled { border-color: %disabled; background: transparent; }
QGroupBox { border: 1px solid %border; border-radius: 8px; margin-top: 14px; padding: 10px; font-weight: 600; }
QGroupBox::title { subcontrol-origin: margin; left: 12px; padding: 0 6px; color: %muted; }

QListWidget { background: %base; border: 1px solid %border; border-radius: 8px; outline: 0; }
QListWidget::item { padding: 8px 10px; border-radius: 6px; margin: 2px 4px; }
QListWidget::item:hover { background: %elevated; }
QListWidget::item:selected { background: %selection; color: %text; }

QTableWidget, QTableView { background: %base; alternate-background-color: %altRow; color: %text; border: 1px solid %border; border-radius: 8px; gridline-color: transparent; selection-background-color: %selection; selection-color: %text; outline: 0; }
QTableView::item { padding: 6px 10px; border: none; }
QTabWidget::pane { border: 1px solid %border; border-radius: 8px; top: -1px; }
QTabBar::tab { background: transparent; color: %muted; padding: 8px 16px; border: none; border-bottom: 2px solid transparent; }
QTabBar::tab:selected { color: %text; border-bottom: 2px solid %accentFg; }
QTabBar::tab:hover { color: %text; }
QProgressBar { background: %surface; border: 1px solid %border; border-radius: 6px; text-align: center; color: %text; min-height: 14px; }
QProgressBar::chunk { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 %accent, stop:1 %accentFg); border-radius: 5px; }

QFrame#card { background: %surface; border: 1px solid %border; border-radius: 10px; }
QFrame#card:hover { border-color: %accentFg; background: %elevated; }
QFrame#card QLabel { background: transparent; border: none; }
QLabel#cardTitle { font-size: 14px; font-weight: 600; }
QLabel#cardSub { color: %muted; }
QFrame#overlayPanel { background: %surface; border: 1px solid %border; border-radius: 12px; }
QFrame#overlayPanel QLabel { background: transparent; }
QLabel#overlayTitle { font-size: 15px; font-weight: 600; }
QLabel#aboutTitle { font-size: 20px; font-weight: 600; }
QLabel#aboutMuted { color: %muted; }
QLabel#welcomeTitle { font-size: 22px; font-weight: 600; }
QLabel#welcomeSub { color: %muted; font-size: 13px; }

QSpinBox::up-button, QSpinBox::down-button { width: 16px; border: none; background: transparent; }
QComboBox::down-arrow { width: 8px; height: 8px; }
QComboBox:hover, QLineEdit:hover, QSpinBox:hover { border-color: %muted; }
QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled { color: %disabled; background: transparent; }
QPushButton:focus, QToolButton:focus { border-color: %accentFg; }
QTabWidget::tab-bar { alignment: center; }
QTabBar::tab { min-width: 64px; }
QHeaderView::section:hover { background-color: %elevated; color: %text; }
QTableView::item:selected { background: %selection; color: %text; }
QTableView::item:hover { background: %elevated; }
QLabel#badgeText { background: %surface; border: 1px solid %border; border-radius: 10px; padding: 3px 12px; font-weight: 600; }
QLabel#badgeText[tone="success"] { color: %success; border-color: %success; }
QLabel#badgeText[tone="warning"] { color: %warning; border-color: %warning; }
QLabel#badgeText[tone="error"] { color: %error; border-color: %error; }
QPushButton#linkBtn { background: %surface; border: 1px solid %border; border-radius: 8px; padding: 9px 18px; min-width: 150px; }
QPushButton#linkBtn:hover { border-color: %accentFg; background: %elevated; }
QFrame#aboutCard { background: %surface; border: 1px solid %border; border-radius: 10px; }
QFrame#aboutCard QLabel { background: transparent; }
QTextEdit#licenseView, QTextEdit#notesView { background: %surface; border: 1px solid %border; border-radius: 8px; padding: 12px; }
QScrollArea { background: transparent; border: none; }
QMessageBox { background-color: %base; }
QDialogButtonBox QPushButton { min-width: 76px; }
QSplitter::handle { background-color: %border; }
QSplitter::handle:horizontal { width: 1px; }
QSplitter::handle:vertical { height: 1px; }
QSplitter::handle:hover { background-color: %accentFg; }
QStatusBar { background: %accent; color: %accentText; border-top: 1px solid %border; }
QStatusBar QLabel { color: %accentText; font-weight: 500; }

QScrollBar:vertical { background: transparent; width: 10px; margin: 0; }
QScrollBar::handle:vertical { background: %border; min-height: 24px; border-radius: 5px; margin: 2px; }
QScrollBar::handle:vertical:hover { background: %muted; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 0; }
QScrollBar::handle:horizontal { background: %border; min-width: 24px; border-radius: 5px; margin: 2px; }
QScrollBar::handle:horizontal:hover { background: %muted; }
QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; }
)");
    const struct { const char *key; const char *value; } map[] = {
        {"%accentHover", p.accentHover}, {"%accentText", p.accentText}, {"%accentFg", p.accentFg},
        {"%accent", p.accent}, {"%altRow", p.altRow}, {"%base", p.base}, {"%surface", p.surface},
        {"%elevated", p.elevated}, {"%border", p.border}, {"%text", p.text}, {"%muted", p.muted},
        {"%disabled", p.disabled}, {"%selection", p.selection}, {"%success", p.success},
        {"%warning", p.warning}, {"%error", p.error},
    };
    for (const auto &m : map) s.replace(QLatin1String(m.key), qs(m.value));
    return s;
}

}  // namespace

namespace {
// Stylesheet padding, bold weight and icons are not always in a button's size hint, which
// clips two-word labels ("Open Image", "Export CSV"). On first show, widen the button to
// fit its label, measured in bold with the icon and padding included. Only ever widens.
class ButtonFitter : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject *o, QEvent *e) override {
        if (e->type() != QEvent::Show) return false;
        auto *b = qobject_cast<QAbstractButton *>(o);
        if (!b || b->property("bfrFitted").toBool()) return false;
        b->setProperty("bfrFitted", true);
        const QString name = b->objectName();
        if (name == QLatin1String("flatBtn") || name == QLatin1String("copyBtn") || name == QLatin1String("breadcrumb")) return false;
        QString text = b->text();
        text.remove(QLatin1Char('&'));
        if (text.isEmpty()) return false;
        QFont f = b->font();
        f.setBold(true);
        int need = QFontMetrics(f).horizontalAdvance(text) + 2 * 14 + 2 + 6;
        bool showsIcon = !b->icon().isNull();
        if (const auto *t = qobject_cast<QToolButton *>(b)) {
            showsIcon = showsIcon && t->toolButtonStyle() != Qt::ToolButtonTextOnly;
            if (t->popupMode() == QToolButton::MenuButtonPopup) need += 16;
        }
        if (showsIcon) need += b->iconSize().width() + 6;
        if (b->minimumWidth() < need) b->setMinimumWidth(need);
        return false;
    }
};
}  // namespace

const QStringList &ids() {
    static const QStringList list = [] {
        QStringList l;
        for (const auto &p : kPalettes) l << qs(p.id);
        return l;
    }();
    return list;
}

const Palette &byId(const QString &id) {
    for (const auto &p : kPalettes) if (qs(p.id) == id) return p;
    return kPalettes[0];
}

const Palette &current() { return byId(g_current); }

void apply(const QString &id) {
    const Palette &p = byId(id);
    g_current = qs(p.id);

    QApplication::setStyle(QStringLiteral("Fusion"));
    QPalette pal;
    pal.setColor(QPalette::Window, c(p.base));
    pal.setColor(QPalette::WindowText, c(p.text));
    pal.setColor(QPalette::Base, c(p.surface));
    pal.setColor(QPalette::AlternateBase, c(p.altRow));
    pal.setColor(QPalette::Text, c(p.text));
    pal.setColor(QPalette::Button, c(p.elevated));
    pal.setColor(QPalette::ButtonText, c(p.text));
    pal.setColor(QPalette::ToolTipBase, c(p.surface));
    pal.setColor(QPalette::ToolTipText, c(p.text));
    pal.setColor(QPalette::PlaceholderText, c(p.muted));
    pal.setColor(QPalette::Highlight, c(p.accent));
    pal.setColor(QPalette::HighlightedText, c(p.accentText));
    pal.setColor(QPalette::Link, c(p.accentFg));
    pal.setColor(QPalette::Disabled, QPalette::Text, c(p.disabled));
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, c(p.disabled));
    pal.setColor(QPalette::Disabled, QPalette::WindowText, c(p.disabled));
    qApp->setPalette(pal);
    qApp->setStyleSheet(build(p));
    static ButtonFitter *fitter = nullptr;
    if (!fitter) {
        fitter = new ButtonFitter(qApp);
        qApp->installEventFilter(fitter);
    }
}

QString toneColor(const QString &tone) {
    const Palette &p = current();
    if (tone == QLatin1String("success")) return qs(p.success);
    if (tone == QLatin1String("warning")) return qs(p.warning);
    if (tone == QLatin1String("error")) return qs(p.error);
    return qs(p.muted);
}


namespace {
// Fades a top-level widget in the first time it is shown.
class FadeIn : public QObject {
public:
    explicit FadeIn(QWidget *w) : QObject(w), widget_(w) {}
    bool eventFilter(QObject *o, QEvent *e) override {
        if (o == widget_ && e->type() == QEvent::Show && !done_) {
            done_ = true;
            widget_->setWindowOpacity(0.0);
            auto *a = new QPropertyAnimation(widget_, "windowOpacity", widget_);
            a->setDuration(160);
            a->setStartValue(0.0);
            a->setEndValue(1.0);
            a->setEasingCurve(QEasingCurve::OutCubic);
            a->start(QAbstractAnimation::DeleteWhenStopped);
        }
        return false;
    }
private:
    QWidget *widget_;
    bool done_ = false;
};
}  // namespace

void fadeIn(QWidget *window) {
    if (window) window->installEventFilter(new FadeIn(window));
}

void setTone(QWidget *widget, const QString &tone) {
    if (!widget) return;
    widget->setProperty("tone", tone);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

}  // namespace theme
