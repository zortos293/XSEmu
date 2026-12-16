#pragma once

#include <QHash>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QTranslator>

// Loads Qt Linguist .ts XML files embedded in Qt resources without requiring external .qm build tools.
class TsTranslator : public QTranslator {
    Q_OBJECT
public:
    explicit TsTranslator(QObject* parent = nullptr);

    bool loadTs(const QString& filePath);
    bool loadLanguage(const QString& languageCode);

    QString translate(const char* context, const char* sourceText,
                      const char* disambiguation = nullptr, int n = -1) const override;
    bool isEmpty() const override;

    // Resolves "system" (or empty) against systemLocaleName (e.g. "es_MX" -> "es").
    static QString resolveLanguage(const QString& settingValue, const QString& systemLocaleName = {});
    static QStringList supportedLanguageCodes();

private:
    struct Key {
        QString context;
        QString source;
        QString comment;
        bool operator==(const Key& o) const
        {
            return context == o.context && source == o.source && comment == o.comment;
        }
    };
    struct Entry {
        QString single;
        QStringList numerusForms;
    };
    friend size_t qHash(const Key& k, size_t seed) noexcept
    {
        return qHashMulti(seed, k.context, k.source, k.comment);
    }

    static QString formatEntry(const Entry& e, int n);

    QHash<Key, Entry> m_entries;
    QHash<QString, Entry> m_fallback;
};
