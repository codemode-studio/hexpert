#include "settings.h"
#include "theme.h"
#include "translator.h"
#include <QApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <sys/stat.h>

class SpeechLanguageTest : public QObject {
    Q_OBJECT
    Q_PROPERTY(Settings *preferences READ preferences CONSTANT)
    Q_PROPERTY(bool keepsListening READ no CONSTANT)
    Q_PROPERTY(bool listening READ no CONSTANT)
    Q_PROPERTY(bool transcribing READ no CONSTANT)
    Q_PROPERTY(bool dictating READ no CONSTANT)
    Q_PROPERTY(QVariantMap meeting READ meeting CONSTANT)
    Q_PROPERTY(QVariantMap setup READ setup CONSTANT)
    Q_PROPERTY(QVariantMap desktop READ desktop CONSTANT)
public:
    Settings settings;
    Settings *preferences() { return &settings; }
    bool no() const { return false; }
    QVariantMap meeting() const { return {{"active", false}}; }
    QVariantMap setup() const { return {{"missing", QStringList{}}}; }
    QVariantMap desktop() const { return {{"problem", QString{}}, {"labels", QVariantMap{}}}; }
private slots:
    void languageWorkflowMatchesMacParity() {
        QQuickStyle::setStyle("Material");
        const QDir home = QDir::home(); const QString gate = home.filePath("gate"), bin = home.filePath("bin/hex");
        QVERIFY(::mkfifo(gate.toUtf8().constData(), 0600) == 0 && home.mkpath("bin"));
        QFile hex(bin); QVERIFY(hex.open(QIODevice::WriteOnly) && hex.write("#!/bin/sh\ncase \"$*\" in\n  'model list --json') echo '{\"models\":["
            "{\"id\":\"en_only\",\"name\":\"English\",\"installed\":true,\"selected\":true,\"languages\":[\"en\"]},"
            "{\"id\":\"pt_inst\",\"name\":\"Portuguese\",\"installed\":true,\"languages\":[\"pt\"]},"
            "{\"id\":\"multi_dl\",\"name\":\"Multi\",\"installed\":false,\"downloadBytes\":500000000,\"languages\":[\"*\"],\"supportsLanguageDetection\":true},"
            "{\"id\":\"manual\",\"name\":\"Manual\",\"installed\":false,\"source\":\"manual\",\"languages\":[\"zu\"]}]}';;\n"
            "  'model install multi_dl') [ -e \"" + home.filePath("fail").toUtf8() + "\" ] && exit 1; "
            "[ -e \"" + home.filePath("wait").toUtf8() + "\" ] && read -r _ < \"" + gate.toUtf8() + "\"; "
            "/usr/bin/mkdir -p \"$HOME/models\" && echo ok > \"$HOME/models/m.gguf\";;\n  *) exit 1;;\nesac\n") > 0);
        hex.close(); QVERIFY(QFile::setPermissions(bin, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        Theme theme; Translator translator; auto &s = settings;
        QSignalSpy loaded(&s, &Settings::languagesChanged), installed(s.modelStore(), &ModelStore::installed);
        s.refreshSpeech(); QVERIFY(loaded.wait(5000));
        QStringList codes; for (const auto &v : s.languages()) codes.append(v.toMap().value("value").toString());
        QVERIFY(codes.first() == "auto" && codes.contains("en") && codes.contains("pt") && codes.contains("ja") && !codes.contains("zu"));
        QVERIFY(s.speechLanguagePlan("").value("action") == "apply" && s.speechLanguagePlan("en").value("action") == "apply");
        QVERIFY(s.applySpeechLanguage("en")); s.setSpeechLanguage("ja"); QCOMPARE(s.speechLanguage(), QStringLiteral("en"));
        QVERIFY(s.speechLanguagePlan("pt").value("action") == "switch" && s.speechLanguagePlan("pt").value("modelId") == "pt_inst");
        QVERIFY(s.speechLanguagePlan("auto").value("action") == "download" && !s.speechLanguagePlan("auto").value("size").toString().isEmpty());
        QQmlApplicationEngine engine; QSignalSpy warnings(&engine, &QQmlEngine::warnings);
        engine.rootContext()->setContextProperty("backend", this); engine.rootContext()->setContextProperty("theme", &theme); engine.rootContext()->setContextProperty("translator", &translator);
        const auto qml = QFINDTESTDATA("../src/VoicePage.qml");
        engine.loadData("import QtQuick\nimport QtQuick.Controls\nApplicationWindow{width:700;height:600;visible:true;property alias l:l;"
            "Loader{id:l;anchors.fill:parent;source:'" + QUrl::fromLocalFile(qml).toString().toUtf8() + "'}}", QUrl::fromLocalFile(qml));
        auto *loader = engine.rootObjects().first()->property("l").value<QObject *>();
        QObject *picker = nullptr, *dialog = nullptr;
        for (auto *o : loader->property("item").value<QQuickItem *>()->findChildren<QObject *>()) { if (o->property("selection") == "en") picker = o; if (o->property("plan").isValid()) dialog = o; }
        QVERIFY(picker && dialog);
        auto pick = [&](const QString &code) { const auto m = picker->property("model").toList(); for (int i = 0; i < m.size(); ++i) if (m[i].toMap()["value"] == code) { picker->setProperty("currentIndex", i); QMetaObject::invokeMethod(picker, "activated", Q_ARG(int, i)); return true; } return false; };
        QVERIFY(pick("pt") && dialog->property("opened").toBool() && picker->property("currentValue") == "en" && s.speechModel().isEmpty());
        QMetaObject::invokeMethod(dialog, "close"); QVERIFY(s.speechModel().isEmpty() && s.speechLanguage() == "en");
        QVERIFY(pick("pt")); QMetaObject::invokeMethod(dialog, "accepted"); QMetaObject::invokeMethod(dialog, "close"); QVERIFY(s.speechModel() == "pt_inst" && s.speechLanguage() == "pt");
        QVERIFY(pick("ja") && dialog->property("opened").toBool() && s.modelStore()->installing().isEmpty()); QMetaObject::invokeMethod(dialog, "close"); QVERIFY(s.speechModel() == "pt_inst" && s.speechLanguage() == "pt");
        QFile f(home.filePath("fail")), w(home.filePath("wait")), go(gate); QVERIFY(f.open(QIODevice::WriteOnly)); f.close();
        QVERIFY(s.applySpeechLanguage("ja", "multi_dl")); QTRY_VERIFY(s.modelStore()->installing().isEmpty()); QVERIFY(!s.modelStore()->problem().isEmpty() && s.speechModel() == "pt_inst" && s.speechLanguage() == "pt" && f.remove());
        QVERIFY(w.open(QIODevice::WriteOnly)); w.close(); QVERIFY(s.applySpeechLanguage("ja", "multi_dl") && s.modelStore()->installing() == "multi_dl" && s.speechLanguage() == "pt");
        s.modelStore()->cancel(); QVERIFY(s.speechModel() == "pt_inst" && s.speechLanguage() == "pt");
        QVERIFY(pick("auto")); QMetaObject::invokeMethod(dialog, "accepted"); QVERIFY(s.modelStore()->installing() == "multi_dl" && s.speechLanguage() == "pt");
        loader->setProperty("active", false); QCoreApplication::processEvents(); QVERIFY(go.open(QIODevice::WriteOnly) && go.write("ok\n") == 3); go.close();
        QVERIFY(installed.wait(5000) && s.speechModel() == "multi_dl" && s.speechLanguage() == "auto" && warnings.isEmpty());
    }
};
int main(int argc, char **argv) {
    QTemporaryDir home; if (!home.isValid()) return 1;
    for (auto k : {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"}) qputenv(k, home.path().toUtf8());
    qunsetenv("HYPRLAND_INSTANCE_SIGNATURE"); qunsetenv("DBUS_SESSION_BUS_ADDRESS"); qputenv("PATH", home.filePath("bin").toUtf8()); qputenv("QT_QPA_PLATFORM", "offscreen"); qputenv("QT_QUICK_BACKEND", "software");
    QApplication app(argc, argv); SpeechLanguageTest test; return QTest::qExec(&test, argc, argv);
}
#include "speechlanguage_test.moc"
