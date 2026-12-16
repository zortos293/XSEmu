#include "AppSettings.h"
#include "Translation.h"

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

class TestTranslation : public QObject {
    Q_OBJECT
private slots:
    void resolveLanguage();
    void loadTsAndTranslate();
    void shippedTranslationsLoad();
    void appSettingsLanguagePersists();
};

void TestTranslation::resolveLanguage()
{
    QCOMPARE(TsTranslator::resolveLanguage(QStringLiteral("system"), QStringLiteral("es_MX")), QStringLiteral("es"));
    QCOMPARE(TsTranslator::resolveLanguage(QStringLiteral("system"), QStringLiteral("es-ES")), QStringLiteral("es"));
    QCOMPARE(TsTranslator::resolveLanguage(QStringLiteral("system"), QStringLiteral("pt_BR")), QStringLiteral("pt"));
    QCOMPARE(TsTranslator::resolveLanguage(QStringLiteral("system"), QStringLiteral("fr_FR")), QStringLiteral("fr"));
    QCOMPARE(TsTranslator::resolveLanguage(QStringLiteral("system"), QStringLiteral("de_DE")), QStringLiteral("de"));
    QCOMPARE(TsTranslator::resolveLanguage(QStringLiteral("system"), QStringLiteral("en_US")), QStringLiteral("en"));
    QCOMPARE(TsTranslator::resolveLanguage(QStringLiteral("system"), QStringLiteral("ja_JP")), QStringLiteral("en"));
    QCOMPARE(TsTranslator::resolveLanguage(QStringLiteral("es"), QStringLiteral("en_US")), QStringLiteral("es"));
    QCOMPARE(TsTranslator::resolveLanguage(QStringLiteral("en"), QStringLiteral("es_ES")), QStringLiteral("en"));
    QCOMPARE(TsTranslator::resolveLanguage(QStringLiteral("xx"), QStringLiteral("es_ES")), QStringLiteral("en"));
}

void TestTranslation::loadTsAndTranslate()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("sample.ts"));
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(R"(<?xml version="1.0" encoding="utf-8"?>
<TS version="2.1" language="es">
  <context>
    <name>SampleCtx</name>
    <message>
      <source>Play</source>
      <translation>Jugar</translation>
    </message>
    <message>
      <source>Open</source>
      <comment>file</comment>
      <translation>Abrir archivo</translation>
    </message>
    <message numerus="yes">
      <source>%n game(s)</source>
      <translation>
        <numerusform>%n juego</numerusform>
        <numerusform>%n juegos</numerusform>
      </translation>
    </message>
    <message>
      <source>Unfinished</source>
      <translation type="unfinished">Sin terminar</translation>
    </message>
  </context>
</TS>)");
    f.close();

    TsTranslator t;
    QVERIFY(t.loadTs(path));
    QVERIFY(!t.isEmpty());
    QCOMPARE(t.translate("SampleCtx", "Play"), QStringLiteral("Jugar"));
    // Fallback lookup when context differs
    QCOMPARE(t.translate("OtherCtx", "Play"), QStringLiteral("Jugar"));
    // Disambiguation
    QCOMPARE(t.translate("SampleCtx", "Open", "file"), QStringLiteral("Abrir archivo"));
    // Plural forms
    QCOMPARE(t.translate("SampleCtx", "%n game(s)", nullptr, 1), QStringLiteral("1 juego"));
    QCOMPARE(t.translate("SampleCtx", "%n game(s)", nullptr, 5), QStringLiteral("5 juegos"));
    // Unfinished entries are skipped
    QCOMPARE(t.translate("SampleCtx", "Unfinished"), QString());
}

void TestTranslation::shippedTranslationsLoad()
{
    const QDir dir(QStringLiteral(XSEMU_TRANSLATIONS_DIR));
    for (const QString& code : TsTranslator::supportedLanguageCodes()) {
        if (code == QLatin1String("en"))
            continue;
        TsTranslator t;
        const QString file = dir.filePath(QStringLiteral("xsemu_%1.ts").arg(code));
        QVERIFY2(t.loadTs(file), qPrintable(file));
        QVERIFY2(!t.isEmpty(), qPrintable(file));
    }

    TsTranslator es;
    QVERIFY(es.loadTs(dir.filePath(QStringLiteral("xsemu_es.ts"))));
    QCOMPARE(es.translate("Sidebar", "Library"), QStringLiteral("Biblioteca"));
    QCOMPARE(es.translate("Sidebar", "Settings"), QStringLiteral("Ajustes"));
    const QString defaultX = es.translate("GameOverrides", "Default (X)");
    QVERIFY(!defaultX.isEmpty());
    QVERIFY2(defaultX.size() <= 12, qPrintable(defaultX));
}

void TestTranslation::appSettingsLanguagePersists()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString ini = dir.filePath(QStringLiteral("settings.ini"));
    {
        AppSettings s(ini);
        QCOMPARE(s.language(), QStringLiteral("system"));
        QSignalSpy spy(&s, &AppSettings::changed);
        s.setLanguage(QStringLiteral("es"));
        QCOMPARE(s.language(), QStringLiteral("es"));
        QCOMPARE(spy.count(), 1);
    }
    AppSettings reloaded(ini);
    QCOMPARE(reloaded.language(), QStringLiteral("es"));
}

QTEST_MAIN(TestTranslation)
#include "tst_translation.moc"
