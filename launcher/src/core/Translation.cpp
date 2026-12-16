#include "Translation.h"

#include <QFile>
#include <QLocale>
#include <QXmlStreamReader>

TsTranslator::TsTranslator(QObject* parent)
    : QTranslator(parent)
{
}

bool TsTranslator::loadLanguage(const QString& languageCode)
{
    if (languageCode.isEmpty() || languageCode == QLatin1String("en"))
        return false;
    return loadTs(QStringLiteral(":/i18n/xsemu_") + languageCode + QStringLiteral(".ts"));
}

bool TsTranslator::loadTs(const QString& filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return false;

    m_entries.clear();
    m_fallback.clear();

    QXmlStreamReader xml(&file);
    QString currentContext;

    while (!xml.atEnd()) {
        xml.readNext();
        if (!xml.isStartElement())
            continue;

        if (xml.name() == QLatin1String("context")) {
            currentContext.clear();
            while (!(xml.isEndElement() && xml.name() == QLatin1String("context")) && !xml.atEnd()) {
                xml.readNext();
                if (!xml.isStartElement())
                    continue;
                if (xml.name() == QLatin1String("name")) {
                    currentContext = xml.readElementText();
                } else if (xml.name() == QLatin1String("message")) {
                    QString source;
                    QString comment;
                    Entry entry;
                    bool obsolete = false;

                    while (!(xml.isEndElement() && xml.name() == QLatin1String("message")) && !xml.atEnd()) {
                        xml.readNext();
                        if (!xml.isStartElement())
                            continue;
                        if (xml.name() == QLatin1String("source")) {
                            source = xml.readElementText();
                        } else if (xml.name() == QLatin1String("comment") || xml.name() == QLatin1String("extracomment")) {
                            if (xml.name() == QLatin1String("comment"))
                                comment = xml.readElementText();
                            else
                                xml.skipCurrentElement();
                        } else if (xml.name() == QLatin1String("translation")) {
                            const QStringView type = xml.attributes().value(QLatin1String("type"));
                            if (type == QLatin1String("vanished") || type == QLatin1String("obsolete") ||
                                type == QLatin1String("unfinished"))
                                obsolete = true;

                            QString textAccum;
                            while (!(xml.isEndElement() && xml.name() == QLatin1String("translation")) && !xml.atEnd()) {
                                xml.readNext();
                                if (xml.isStartElement() && xml.name() == QLatin1String("numerusform")) {
                                    const QString form = xml.readElementText();
                                    if (!form.isEmpty())
                                        entry.numerusForms.append(form);
                                } else if (xml.isCharacters()) {
                                    textAccum += xml.text();
                                }
                            }
                            if (entry.numerusForms.isEmpty())
                                entry.single = textAccum;
                        } else {
                            xml.skipCurrentElement();
                        }
                    }

                    const bool hasTranslation = !entry.single.isEmpty() || !entry.numerusForms.isEmpty();
                    if (!obsolete && !source.isEmpty() && hasTranslation) {
                        m_entries.insert({currentContext, source, comment}, entry);
                        if (comment.isEmpty() && !m_fallback.contains(source))
                            m_fallback.insert(source, entry);
                    }
                }
            }
        }
    }

    return !xml.hasError() && !m_entries.isEmpty();
}

QString TsTranslator::formatEntry(const Entry& e, int n)
{
    QString out;
    if (!e.numerusForms.isEmpty()) {
        const int idx = (n == 1 || e.numerusForms.size() == 1) ? 0 : 1;
        out = e.numerusForms.at(qBound(0, idx, e.numerusForms.size() - 1));
    } else {
        out = e.single;
    }
    if (n >= 0)
        out.replace(QLatin1String("%n"), QString::number(n));
    return out;
}

QString TsTranslator::translate(const char* context, const char* sourceText,
                                const char* disambiguation, int n) const
{
    if (!sourceText || !*sourceText)
        return {};
    const QString ctx = QString::fromUtf8(context ? context : "");
    const QString src = QString::fromUtf8(sourceText);
    const QString cmt = QString::fromUtf8(disambiguation ? disambiguation : "");

    auto it = m_entries.constFind({ctx, src, cmt});
    if (it != m_entries.constEnd())
        return formatEntry(it.value(), n);

    if (cmt.isEmpty()) {
        auto fb = m_fallback.constFind(src);
        if (fb != m_fallback.constEnd())
            return formatEntry(fb.value(), n);
    }
    return {};
}

bool TsTranslator::isEmpty() const
{
    return m_entries.isEmpty();
}

QStringList TsTranslator::supportedLanguageCodes()
{
    return {
        QStringLiteral("en"),
        QStringLiteral("es"),
        QStringLiteral("pt"),
        QStringLiteral("fr"),
        QStringLiteral("de"),
    };
}

QString TsTranslator::resolveLanguage(const QString& settingValue, const QString& systemLocaleName)
{
    QString code = settingValue.trimmed().toLower();
    if (code.isEmpty() || code == QLatin1String("system")) {
        const QString sys = systemLocaleName.isEmpty() ? QLocale::system().name() : systemLocaleName;
        code = sys.section(QLatin1Char('_'), 0, 0).section(QLatin1Char('-'), 0, 0).toLower();
    }
    if (supportedLanguageCodes().contains(code))
        return code;
    return QStringLiteral("en");
}
