#pragma once
// User interface language. Every text carries both languages where it is used:
//     L("Open project", "プロジェクトを開く")
// Texts are read when a widget is built, so a change of language rebuilds the window (see main.cpp).
#include <QString>

namespace fh {

enum class Language { English, Japanese };

Language language();               // English until set
void setLanguage(Language l);

QString L(const char *english, const char *japanese);

// "en" / "ja", as stored in the settings. Anything unknown is English.
QString languageCode(Language l);
Language languageFromCode(const QString &code);

} // namespace fh
