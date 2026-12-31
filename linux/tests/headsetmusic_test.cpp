#include "headsetmusic.h"
#include "media.h"
#include "othersound.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVirtualObject>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

namespace {
const QString microphone = "bluez_input.34:51:6F:3C:F0:34";
const QString service = "org.mpris.MediaPlayer2.test";

class Player : public QDBusVirtualObject {
public:
    QString status = "Playing";
    QStringList calls;

    QString introspect(const QString &) const override { return {}; }
    bool handleMessage(const QDBusMessage &message, const QDBusConnection &connection) override {
        if (message.member() == "GetAll")
            return connection.send(message.createReply(QVariantMap{{"Identity", "Test"}, {"PlaybackStatus", status}, {"CanGoNext", true}}));
        calls.append(message.member());
        if (message.member() == "Pause")
            status = "Paused";
        else if (message.member() == "Play")
            status = "Playing";
        return connection.send(message.createReply());
    }
};

QJsonArray audio(const QString &mode, const QString &defaultMicrophone = microphone, const QString &speakers = "bluez_output.34_51_6F_3C_F0_34.1") {
    const auto pick = [](const char *key, const QString &name) { return QJsonObject{{"key", key}, {"value", QJsonObject{{"name", name}}}}; };
    QJsonArray objects{QJsonObject{{"type", "PipeWire:Interface:Metadata"},
        {"metadata", QJsonArray{pick("default.audio.sink", speakers), pick("default.audio.source", defaultMicrophone)}}}};
    if (!mode.isEmpty())
        objects.append(QJsonObject{{"type", "PipeWire:Interface:Device"}, {"info", QJsonObject{
            {"props", QJsonObject{{"device.name", "bluez_card.34_51_6F_3C_F0_34"}}},
            {"params", QJsonObject{{"Profile", QJsonArray{QJsonObject{{"name", mode}}}}}}}}});
    return objects;
}
const auto music = audio("a2dp-sink");
const auto call = audio("headset-head-unit");
}

class HeadsetMusicTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QVERIFY(m_folder.isValid());
        const auto address = "unix:path=" + m_folder.filePath("bus");
        m_bus.start("dbus-daemon", {"--session", "--nofork", "--print-address", "--address=" + address});
        QVERIFY(m_bus.waitForReadyRead(5000));
        qputenv("DBUS_SESSION_BUS_ADDRESS", address.toUtf8());
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerVirtualObject("/org/mpris/MediaPlayer2", &m_player));
        QVERIFY(bus.registerService(service));
    }

    void init() {
        m_player.status = "Playing";
        m_player.calls.clear();
    }

    void cleanupTestCase() {
        m_bus.kill();
        m_bus.waitForFinished();
    }

    void playsAgainOnceTheHeadsetIsBackInMusicMode() {
        HeadsetMusic headset;
        headset.follow(music, {}, true, true, false);
        QCOMPARE(m_player.status, "Paused");
        headset.follow(call, {}, true, true, false);
        headset.follow(call, {}, false, true, false);
        headset.follow(music, {}, false, true, false);
        QCOMPARE(m_player.calls, QStringList{"Pause"});
        // Talking again before the music is back keeps it on hold.
        headset.follow(music, {}, true, true, false);
        QTRY_VERIFY_WITH_TIMEOUT((headset.follow(music, {}, false, true, false), !headset.holding()), 5000);
        QCOMPARE(m_player.calls, (QStringList{"Pause", "Play"}));
    }

    void leavesMusicAloneWhenTheHeadsetStaysInItsMode_data() {
        QTest::addColumn<QJsonArray>("objects");
        QTest::addColumn<QString>("chosen");
        QTest::addColumn<bool>("enabled");
        QTest::addColumn<bool>("inCall");
        QTest::newRow("another microphone") << music << "alsa_input.webcam" << true << false;
        QTest::newRow("another default microphone") << audio("a2dp-sink", "alsa_input.webcam") << QString{} << true << false;
        QTest::newRow("sound on the speakers") << audio("a2dp-sink", microphone, "alsa_output.speakers") << QString{} << true << false;
        QTest::newRow("already in call mode") << call << QString{} << true << false;
        QTest::newRow("during a call") << music << QString{} << true << true;
        QTest::newRow("turned off") << music << QString{} << false << false;
    }

    void leavesMusicAloneWhenTheHeadsetStaysInItsMode() {
        QFETCH(QJsonArray, objects);
        QFETCH(QString, chosen);
        QFETCH(bool, enabled);
        QFETCH(bool, inCall);
        HeadsetMusic headset;
        headset.follow(objects, chosen, true, enabled, inCall);
        QVERIFY(!headset.holding());
        QVERIFY(m_player.calls.isEmpty());
    }

    void staysPausedWhenTheHeadsetIsGoneOrACallStarted() {
        for (const bool inCall : {false, true}) {
            m_player.status = "Playing";
            HeadsetMusic headset;
            headset.follow(music, microphone, true, true, false);
            QVERIFY(headset.holding());
            headset.follow(inCall ? call : audio({}, "alsa_input.webcam", "alsa_output.speakers"), microphone, false, true, inCall);
            QVERIFY(!headset.holding());
        }
        QCOMPARE(m_player.calls, (QStringList{"Pause", "Pause"}));
    }

    void askingToPauseKeepsItPaused() {
        OtherSound sound;
        HeadsetMusic headset;
        headset.follow(music, {}, true, true, false);
        QCOMPARE(Media::run({{"command", "next"}, {"vague", true}}, sound, headset.players()).outcome, Media::Outcome::Done);
        QVERIFY(headset.holding());
        QCOMPARE(Media::run({{"command", "pause"}}, sound, headset.players()).outcome, Media::Outcome::Done);
        QVERIFY(!headset.holding());
    }

private:
    QTemporaryDir m_folder;
    QProcess m_bus;
    Player m_player;
};

QTEST_GUILESS_MAIN(HeadsetMusicTest)
#include "headsetmusic_test.moc"
