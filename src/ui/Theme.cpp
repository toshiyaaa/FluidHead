#include "ui/Theme.h"

#include <QApplication>
#include <QFile>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>

namespace fh {

void applyTheme(QApplication &app)
{
    QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));

    QPalette pal;
    const auto set = [&pal](QPalette::ColorRole role, const char *c) { pal.setColor(role, QColor(QLatin1String(c))); };
    set(QPalette::Window, "#121417");
    set(QPalette::WindowText, "#E3E2E8");
    set(QPalette::Base, "#1C1F24");
    set(QPalette::AlternateBase, "#252930");
    set(QPalette::Text, "#E3E2E8");
    set(QPalette::Button, "#2C3038");
    set(QPalette::ButtonText, "#E3E2E8");
    set(QPalette::BrightText, "#FFFFFF");
    set(QPalette::Light, "#2C3038");
    set(QPalette::Midlight, "#2C3038");
    set(QPalette::Mid, "#1C1F24");
    set(QPalette::Dark, "#121417");
    set(QPalette::Shadow, "#121417");
    set(QPalette::Highlight, "#14857A");
    set(QPalette::HighlightedText, "#FFFFFF");
    set(QPalette::Link, "#2BD1BE");
    set(QPalette::ToolTipBase, "#2C3038");
    set(QPalette::ToolTipText, "#E3E2E8");
    set(QPalette::PlaceholderText, "#8E9099");
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        pal.setColor(QPalette::Disabled, role, QColor(0x73, 0x75, 0x7E));
    QApplication::setPalette(pal);

    QFont f;
    f.setFamilies({QStringLiteral("Segoe UI"), QStringLiteral("Yu Gothic UI")});
    f.setPointSizeF(9.5);
    QApplication::setFont(f);
    QApplication::setFont(f, "QMenuBar");  // Windows gives menus their own font
    QApplication::setFont(f, "QMenu");

    QFile qss(QStringLiteral(":/theme/fluidhead.qss"));
    if (qss.open(QIODevice::ReadOnly)) app.setStyleSheet(QString::fromUtf8(qss.readAll()));
    else qWarning("theme style sheet is missing");
}

void setStyleProperty(QWidget *w, const char *name, const QVariant &value)
{
    if (w->property(name) == value) return;
    w->setProperty(name, value);
    w->style()->unpolish(w);
    w->style()->polish(w);
    w->update();
}

QWidget *makePanel(QWidget *parent, const char *role)
{
    auto *w = new QWidget(parent);
    w->setAttribute(Qt::WA_StyledBackground);
    w->setProperty("role", QString::fromLatin1(role));
    return w;
}

QLabel *makeLabel(const QString &text, const char *role, QWidget *parent)
{
    auto *l = new QLabel(text, parent);
    l->setProperty("role", QString::fromLatin1(role));
    return l;
}

QWidget *makeSection(const QString &text, QWidget *parent, QLabel **label)
{
    auto *w = new QWidget(parent);
    auto *h = new QHBoxLayout(w);
    h->setContentsMargins(0, 4, 0, 2);
    h->setSpacing(8);
    auto *l = makeLabel(text, "section", w);
    l->setFixedHeight(15);
    h->addWidget(l);
    auto *rule = new QFrame(w);
    rule->setProperty("role", QStringLiteral("rule"));
    rule->setFixedHeight(1);
    h->addWidget(rule, 1);
    w->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    if (label) *label = l;
    return w;
}

} // namespace fh
