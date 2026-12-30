#include "accessibility.h"
#include "texttarget.h"

#include <QFile>
#include <QProcess>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

class AccessibilityTest : public QObject {
    Q_OBJECT

private slots:
    void dictationSurvivesAnUnreachableBusAndConnectsOnceItIsBack() {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QFile hyprctl(folder.filePath("hyprctl"));
        QVERIFY(hyprctl.open(QIODevice::WriteOnly));
        hyprctl.write("#!/bin/sh\necho '{\"address\":\"0x1\",\"pid\":4242,\"class\":\"editor\",\"initialClass\":\"editor\",\"title\":\"Notes\"}'\n");
        hyprctl.close();
        QVERIFY(hyprctl.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        const auto path = qgetenv("PATH");
        qputenv("PATH", folder.path().toUtf8() + ':' + path);
        qputenv("HYPRLAND_INSTANCE_SIGNATURE", "test");
        const auto address = "unix:path=" + folder.filePath("bus").toUtf8();
        qputenv("AT_SPI_BUS_ADDRESS", address);

        TextTarget target;
        for (int dictation = 0; dictation < 2; ++dictation) {
            QSignalSpy finished(&target, &TextTarget::finished);
            target.capture();
            target.insert("Hello");
            QVERIFY(finished.wait(5000));
            QCOMPARE(finished.first().first().toBool(), false);
        }

        QProcess bus;
        const auto stop = qScopeGuard([&bus] {
            bus.kill();
            bus.waitForFinished();
        });
        bus.start("dbus-daemon", {"--session", "--nofork", "--print-address", "--address=" + address});
        QVERIFY(bus.waitForReadyRead(5000));
        QVERIFY(Accessibility::connect());
    }
};

QTEST_GUILESS_MAIN(AccessibilityTest)
#include "accessibility_test.moc"
