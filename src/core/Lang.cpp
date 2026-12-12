#include "core/Lang.h"

namespace fh {
namespace {
Language g_language = Language::English;
}

Language language() { return g_language; }
void setLanguage(Language l) { g_language = l; }

QString L(const char *english, const char *japanese)
{
    return QString::fromUtf8(g_language == Language::Japanese ? japanese : english);
}

QString languageCode(Language l)
{
    return l == Language::Japanese ? QStringLiteral("ja") : QStringLiteral("en");
}

Language languageFromCode(const QString &code)
{
    return code == QLatin1String("ja") ? Language::Japanese : Language::English;
}

} // namespace fh
