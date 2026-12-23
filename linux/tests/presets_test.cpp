#include "presets.h"

#include <QtTest>

class PresetsTest : public QObject {
    Q_OBJECT

private slots:
    void presetGuidesMatchTheSelectedId() {
        const auto items = Presets::all();
        QCOMPARE(items.first()["id"], "team-meeting");
        for (const QJsonValue item : items) {
            const auto guide = Presets::instructions(item["id"].toString());
            QCOMPARE(guide, item["instructions"].toString());
            QVERIFY(guide.contains("\n\n## "));
            QVERIFY(!guide.contains("\\\n"));
        }
        QVERIFY(Presets::instructions("missing").isEmpty());
    }
};

QTEST_GUILESS_MAIN(PresetsTest)
#include "presets_test.moc"
