#include "ui/LanguageDialog.h"

#include "ui/Theme.h"

#include <QButtonGroup>
#include <QHBoxLayout>
#include <QPushButton>
#include <QVBoxLayout>

namespace fh {

// Shown before a language is known, so every text here is in both languages.
LanguageDialog::LanguageDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("FluidHead"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(24, 20, 24, 18);
    lay->setSpacing(10);
    lay->addWidget(makeLabel(QStringLiteral("Choose your language"), "heading", this));
    lay->addWidget(makeLabel(QStringLiteral("表示する言語を選んでください"), "heading", this));
    lay->addSpacing(6);

    auto *row = new QHBoxLayout;
    auto *group = new QButtonGroup(this);
    const auto add = [&](const QString &text, Language l) {
        auto *b = new QPushButton(text, this);
        b->setProperty("kind", QStringLiteral("transport"));
        b->setCheckable(true);
        b->setAutoDefault(false);
        b->setMinimumWidth(170);
        b->setChecked(l == m_chosen);
        group->addButton(b);
        row->addWidget(b);
        connect(b, &QPushButton::clicked, this, [this, l] { m_chosen = l; });
    };
    add(QStringLiteral("English"), Language::English);
    add(QStringLiteral("日本語"), Language::Japanese);
    lay->addLayout(row);

    lay->addWidget(makeLabel(QStringLiteral("You can change this later in the View menu.\nあとから「表示」メニューで変えられます。"), "note", this));
    lay->addSpacing(6);
    auto *bottom = new QHBoxLayout;
    bottom->addStretch();
    auto *ok = new QPushButton(QStringLiteral("OK"), this);
    ok->setMinimumWidth(100);
    ok->setDefault(true);
    connect(ok, &QPushButton::clicked, this, &QDialog::accept);
    bottom->addWidget(ok);
    lay->addLayout(bottom);
    ok->setFocus();
}

} // namespace fh
