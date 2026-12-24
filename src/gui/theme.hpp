#pragma once

#include <QString>
#include <QStringList>

class QWidget;

// One place that defines every colour in the GUI. Palettes are tables; the QPalette
// and the stylesheet are both built from the active table. To add a theme, add a row
// in theme.cpp. No widget should hold a colour of its own: give it an object name (or
// a "tone" property) and style it in styleSheet().
namespace theme {

struct Palette {
    const char *id;        // stored in settings
    const char *title;     // shown in the menu
    bool dark;
    const char *base;      // window background
    const char *surface;   // panels, headers
    const char *elevated;  // hover, inputs
    const char *border;
    const char *text;
    const char *muted;
    const char *disabled;
    const char *altRow;
    const char *accent;      // primary button background
    const char *accentHover;
    const char *accentText;  // text on the primary button
    const char *accentFg;    // accent used as text or an outline
    const char *selection;   // selected row background
    const char *success;
    const char *warning;
    const char *error;
};

const QStringList &ids();
const Palette &byId(const QString &id);
const Palette &current();

// Fusion style, a matching QPalette and the stylesheet. Safe to call repeatedly.
void apply(const QString &id);

// The colour of a status tone: "success", "warning", "error" or "muted".
QString toneColor(const QString &tone);

// Fades a dialog or window in over about 160 ms the first time it is shown.
void fadeIn(QWidget *window);

// Sets the "tone" property and re-polishes so QLabel[tone="..."] rules take effect.
void setTone(QWidget *widget, const QString &tone);

}  // namespace theme
