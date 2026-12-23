#include "history.h"
#include "settings.h"
#include "storage.h"
#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>

namespace {
bool saveBytes(const QString &p, const QByteArray &d) { return Storage::ensureDirectory(QFileInfo(p).absolutePath()) && Storage::write(p, d); }
QString makeRec(const QString &id, qint64 s, qint64 e) {
    const auto d = History::meetingDirectory(id);
    return saveBytes(d + "/meeting.json", QJsonDocument(QJsonObject{{"id", id}, {"title", "Design Sync"}, {"startedAt", s}, {"endedAt", e}}).toJson()) ? d : QString{};
}
}

class HistoryTests : public QObject {
    Q_OBJECT
private slots:
    void init() { QDir(Storage::root()).removeRecursively(); QFile::remove(Settings::folder() + "/config.json"); }
    void mapsStructuredHistoryAndCompat() {
        Settings settings;
        QVERIFY(settings.save({{"meetingsEnabled", true}, {"agents", QJsonArray{QJsonObject{{"id", "custom"}, {"name", "My Bot"}, {"command", "bot"}}}}}));
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto r1 = QUuid::createUuid().toString(QUuid::WithoutBraces), r2 = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(!makeRec(id, 1700000000000LL, 1700000125000LL).isEmpty());
        QVERIFY(saveBytes(Storage::root() + "/history/" + id + ".jsonl",
            "{\"type\":\"request\",\"id\":\"" + r1.toUtf8() + "\",\"kind\":\"task\",\"text\":\"Summarize\",\"at\":\"2026-12-23T14:00:00Z\"}\n"
            "{\"type\":\"attempt\",\"request\":\"" + r1.toUtf8() + "\",\"agent\":\"custom\",\"outcome\":\"answered\",\"text\":\"**Done** <img src=https://x.test/a>\",\"firstWordsSeconds\":0.35,\"seconds\":1.8,\"at\":\"2026-12-23T14:00:02Z\"}\n"
            "{\"type\":\"attempt\",\"request\":\"" + r1.toUtf8() + "\",\"agent\":\"local\",\"outcome\":\"failed\",\"text\":\"\",\"error\":\"Denied\",\"seconds\":0.12,\"at\":\"2026-12-23T14:00:03Z\"}\n"
            "{\"type\":\"attempt\",\"request\":\"" + r1.toUtf8() + "\",\"agent\":\"claude\",\"outcome\":\"stopped\",\"text\":\"Part\",\"seconds\":0.9,\"at\":\"2026-12-23T14:00:04Z\"}\n"
            "{\"type\":\"request\",\"id\":\"" + r2.toUtf8() + "\",\"kind\":\"recap\",\"text\":\"Internal\",\"at\":\"2026-12-23T14:05:00Z\"}\n"
            "{\"type\":\"withdrawn\",\"request\":\"" + r2.toUtf8() + "\",\"at\":\"2026-12-23T14:05:01Z\"}\n"));
        History history(settings);
        history.refresh();
        QCOMPARE(history.entries().size(), 1);
        const auto e = history.entries().first().toMap();
        QVERIFY(e["requestCount"].toInt() == 2 && e["duration"].toString() == "2:05" && e["hasRecording"].toBool());
        QVERIFY(e["conversation"].toString().contains("Summarize") && !History::summary(id).isEmpty());
        const auto reqs = e["requests"].toList(), att = reqs[0].toMap()["attempts"].toList();
        QVERIFY(reqs[0].toMap()["heading"].toString() == "You asked" && !reqs[0].toMap()["time"].toString().isEmpty());
        QVERIFY(reqs[1].toMap()["heading"].toString() == "Recap" && reqs[1].toMap()["text"].toString().isEmpty() && reqs[1].toMap()["withdrawn"].toBool());
        QVERIFY(att[0].toMap()["name"].toString() == "My Bot" && att[0].toMap()["timing"].toString() == "350 ms first · 1.8 s total");
        QVERIFY(att[1].toMap()["name"].toString() == "On Device" && att[1].toMap()["outcomeLabel"].toString() == "Failed");
        QVERIFY(att[2].toMap()["name"].toString() == "Claude" && att[2].toMap()["outcomeLabel"].toString() == "Stopped");
        QCOMPARE(att[0].toMap()["text"].toString(), "**Done** <img src=https://x.test/a>");
    }
    void guardsRecordingFolderAndErasesOnlyAssistantDays() {
        Settings settings;
        QVERIFY(settings.save({{"rememberWork", true}, {"meetingsEnabled", true}}));
        History history(settings);
        const auto owned = QUuid::createUuid().toString(QUuid::WithoutBraces), linked = QUuid::createUuid().toString(QUuid::WithoutBraces), req = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto mDir = makeRec(owned, 1700000000000LL, 1700000060000LL);
        QTemporaryDir outside;
        const auto extFile = outside.filePath("keep.jsonl");
        QVERIFY(!mDir.isEmpty() && outside.isValid() && QFile::link(outside.path(), History::meetingDirectory(linked)));
        QVERIFY(!history.recordingFolder(owned).isEmpty() && history.recordingFolder(linked).isEmpty() && !history.openRecordingFolder(linked));
        QVERIFY(history.recordingFolder("../history").isEmpty() && history.recordingFolder("1700000000000-42").isEmpty());
        QVERIFY(settings.setValue("meetingsEnabled", false) && history.recordingFolder(owned).isEmpty() && !history.openRecordingFolder(owned));
        QVERIFY(settings.save({{"meetingsEnabled", true}, {"privateMode", true}}) && history.recordingFolder(owned).isEmpty() && settings.setValue("privateMode", false));
        const auto mLog = Storage::root() + "/history/" + owned + ".jsonl", hexLog = Storage::root() + "/history/1700000000000-42.jsonl";
        const auto routeLog = Storage::root() + "/routing/2026-12-23.jsonl", day1 = Storage::root() + "/history/assistant-2026-12-21.jsonl", day2 = Storage::root() + "/history/assistant-2026-12-22.jsonl";
        QVERIFY(saveBytes(mLog, "{\"type\":\"meeting\",\"title\":\"Keep\"}\n") && saveBytes(hexLog, "{\"type\":\"meeting\",\"title\":\"Hex\"}\n") && saveBytes(routeLog, "{}\n"));
        QVERIFY(saveBytes(day1, "{\"type\":\"request\",\"id\":\"" + req.toUtf8() + "\",\"kind\":\"task\",\"text\":\"Old\",\"at\":\"2026-12-21T10:00:00Z\"}\n"));
        QVERIFY(saveBytes(day2, "{\"type\":\"forgotten\",\"at\":\"2026-12-22T09:00:00Z\"}\n{\"type\":\"request\",\"id\":\"" + req.toUtf8() + "\",\"kind\":\"task\",\"text\":\"New\",\"at\":\"2026-12-22T10:00:00Z\"}\n"));
        QVERIFY(saveBytes(extFile, "secret") && QFile::link(extFile, Storage::root() + "/history/assistant-2026-12-23.jsonl") && history.earlierWork().size() == 1);
        history.setAnswering("assistant-2026-12-22", true); QVERIFY(!history.eraseAllAssistant()); history.setAnswering("assistant-2026-12-22", false);
        QVERIFY(settings.setValue("privateMode", true) && !history.eraseAllAssistant() && settings.setValue("privateMode", false));
        QSignalSpy erasedSpy(&history, &History::erased);
        QVERIFY(history.eraseAllAssistant() && erasedSpy.size() == 1 && erasedSpy.first().first().toString().startsWith("assistant-"));
        QVERIFY(!QFile::exists(day1) && !QFile::exists(day2) && history.earlierWork().isEmpty() && !history.eraseAllAssistant());
        QVERIFY(QFile::exists(mLog) && QFile::exists(mDir + "/meeting.json") && QFile::exists(hexLog) && QFile::exists(routeLog) && QFile::exists(extFile));
    }
};
int main(int argc, char **argv) {
    QTemporaryDir home; if (!home.isValid()) return 1;
    for (auto key : {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"}) qputenv(key, home.path().toUtf8());
    qunsetenv("DBUS_SESSION_BUS_ADDRESS"); QCoreApplication app(argc, argv); HistoryTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "history_test.moc"
