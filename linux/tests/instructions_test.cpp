#include "computerbatch.h"
#include "computeruse.h"
#include "providers.h"

#include <QRegularExpression>
#include <QtTest>

class InstructionsTest : public QObject {
    Q_OBJECT

    static QStringList desktopTools(bool batch) {
        auto tools = ComputerUse::tools({{"enabled", true}, {"allowInteraction", true}, {"autonomy", "autonomous"}}, batch).keys();
        return tools << (batch ? QStringList{"computer_batch", "ask_user", "schedule_task", "watch_window"} : QStringList{"ask_user"});
    }

private slots:
    void assistantGetsTheSharedInstructionsWithoutMacParts() {
        for (const bool batch : {true, false}) {
            const auto tools = desktopTools(batch);
            const auto text = Providers::primer({{"name", "Ana"}, {"about", "Writes {name} literally"}}, false, tools);
            QVERIFY(text.contains("at most 30 words"));
            QVERIFY(text.contains("a short \"- \" list"));
            QVERIFY(text.contains("You are Hexpert, Ana's assistant on their Linux computer."));
            QVERIFY(text.contains("# About Ana\n\nWrites {name} literally"));
            QVERIFY(!text.contains("# Quick facts"));
            QCOMPARE(text.contains("watch_window"), batch);
            QCOMPARE(text.contains("Plan the requested outcomes"), batch);
            for (const auto &mac : {"Mac", "hexpert_computer", "prepare: true", "default terminal", "exactly \"ready\""})
                QVERIFY2(!text.contains(mac), mac);
            static const QRegularExpression marker(R"(^\[[a-z_! ]+\] )", QRegularExpression::MultilineOption);
            QVERIFY(!marker.match(text).hasMatch());
            static const QRegularExpression name(R"(computer_[a-z_]+)");
            for (auto names = name.globalMatch(text); names.hasNext();) {
                const auto tool = names.next().captured();
                QVERIFY2(tools.contains(tool), qPrintable(tool));
            }
        }
    }

    void meetingsFollowTheSharedInstructionsToo() {
        const auto text = Providers::primer({{"name", ""}, {"searchMeetings", true}}, true);
        QVERIFY(text.contains("Write the exact words the user can say out loud"));
        QVERIFY(text.contains("reply with exactly \"...\""));
        QVERIFY(text.contains("search_transcripts"));
        QVERIFY(!text.contains("get_meeting_notes"));
    }
};

QTEST_GUILESS_MAIN(InstructionsTest)
#include "instructions_test.moc"
