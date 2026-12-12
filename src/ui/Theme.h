#pragma once
// Application look (same family as VidDeck Flat) and the small building blocks it uses.
// Styling goes through the "role" property and theme/fluidhead.qss.
#include <QLabel>
#include <QString>
#include <QVariant>

class QApplication;

namespace fh {

void applyTheme(QApplication &app);

// Sets a dynamic property used by the style sheet; re-polishes the widget only if it changed.
void setStyleProperty(QWidget *w, const char *name, const QVariant &value);

QWidget *makePanel(QWidget *parent, const char *role = "panel");
QLabel *makeLabel(const QString &text, const char *role, QWidget *parent);
// Accent heading with a bar on the left and a rule to the right edge.
QWidget *makeSection(const QString &text, QWidget *parent, QLabel **label = nullptr);

} // namespace fh
