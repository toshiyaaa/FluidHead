#pragma once
// Asked once, at the first start. English is chosen until the user picks another language.
#include "core/Lang.h"

#include <QDialog>

namespace fh {

class LanguageDialog : public QDialog {
    Q_OBJECT
public:
    explicit LanguageDialog(QWidget *parent = nullptr);
    Language chosen() const { return m_chosen; }

private:
    Language m_chosen = Language::English;
};

} // namespace fh
