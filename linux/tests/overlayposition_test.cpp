#include "overlayposition.h"

#include <QGuiApplication>
#include <QTemporaryDir>
#include <QTest>

class OverlayPositionTest : public QObject {
    Q_OBJECT

private slots:
    void savesFreeDropAndClearsItWhenChoosingAPreset() {
        Settings settings;
        QWindow bubble;
        bubble.resize(52, 54);
        QWindow response;
        response.resize(330, 120);
        OverlayPosition placement(settings, true);
        placement.attach(&bubble, nullptr, &response);
        const auto start = placement.bubbleRect();
        placement.beginBubbleDrag(26, 27);
        placement.updateDrag(135, 181);
        QVERIFY(!settings.data().contains("launcherCenter"));
        QCOMPARE(placement.bubbleRect().topLeft(), start.topLeft() + QPointF(109, 154));
        placement.endDrag();
        const auto dropped = placement.bubbleRect();
        Settings restored;
        OverlayPosition next(restored, true);
        next.attach(&bubble, nullptr, &response);
        QCOMPARE(next.bubbleRect(), dropped);
        restored.setPosition("topCenter");
        QVERIFY(!restored.data().contains("launcherCenter"));
        QCOMPARE(next.bubbleRect(), start);
    }

    void bubbleHoldsStillWhilePanelsOpenBesideIt() {
        Settings settings;
        QWindow bubble, panel, response;
        bubble.resize(52, 54);
        panel.resize(118, 36);
        response.resize(330, 120);
        OverlayPosition placement(settings, true);
        placement.attach(&bubble, &panel, &response);
        for (const auto &preset : {"topLeft", "topCenter", "topRight", "bottomLeft", "bottomRight"}) {
            settings.setPosition(preset);
            const auto resting = placement.bubbleRect();
            panel.show();
            panel.resize(432, 300);
            QCOMPARE(placement.bubbleRect(), resting);
            QVERIFY(!placement.panelRect().intersects(resting));
            QVERIFY(!placement.replyRect().intersects(placement.panelRect()));
            QVERIFY(!placement.replyRect().intersects(resting));
            panel.resize(118, 36);
            panel.hide();
            QCOMPARE(placement.bubbleRect(), resting);
        }
    }

    void detachedReplyStaysPutAndCancelRestoresTheBubble() {
        Settings settings;
        QWindow bubble;
        bubble.resize(52, 54);
        QWindow response;
        response.resize(300, 120);
        OverlayPosition placement(settings, true);
        placement.attach(&bubble, nullptr, &response);
        const auto origin = placement.bubbleRect();
        const auto attached = placement.replyRect();
        placement.beginReplyDrag(30, 22);
        placement.updateDrag(180, 241);
        placement.endDrag();
        const auto detached = placement.replyRect();
        QVERIFY(placement.detached());
        QVERIFY(settings.data().contains("detachedAt"));
        placement.beginBubbleDrag(26, 27);
        placement.updateDrag(-100, 97);
        QCOMPARE(placement.replyRect(), detached);
        placement.cancelDrag();
        QCOMPARE(placement.bubbleRect(), origin);
        placement.beginReplyDrag(30, 22);
        const auto back = attached.topLeft() - detached.topLeft();
        placement.updateDrag(30 + back.x(), 22 + back.y());
        placement.endDrag();
        QVERIFY(!placement.detached());
        QVERIFY(!settings.data().contains("detachedAt"));
        QCOMPARE(placement.replyRect(), attached);
    }
};

int main(int argc, char **argv) {
    QTemporaryDir home;
    if (!home.isValid())
        return 1;
    for (auto key : {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"})
        qputenv(key, home.path().toUtf8());
    qunsetenv("HYPRLAND_INSTANCE_SIGNATURE");
    qputenv("PATH", home.filePath("bin").toUtf8());
    QGuiApplication app(argc, argv);
    OverlayPositionTest tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "overlayposition_test.moc"
