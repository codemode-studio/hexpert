#include "monitor.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTest>
#include <sys/stat.h>

using namespace Monitoring;

namespace {

Window makeWindow(const QString &id = QStringLiteral("win-91"),
                  const QString &app = QStringLiteral("Agents"),
                  const QString &title = QStringLiteral("Shop / Release flow"),
                  bool terminal = false) {
    QJsonObject target{
        {QStringLiteral("window_id"), id},
        {QStringLiteral("address"), QStringLiteral("0x55aa")},
        {QStringLiteral("pid"), 700},
        {QStringLiteral("class"), QStringLiteral("com.example.agents")},
        {QStringLiteral("title"), title},
    };
    return Window{target, id, app, title, terminal};
}

WindowContent makeAgentsContent(const QString &release = QStringLiteral(", Working"),
                                const QString &other = QStringLiteral(", Working"),
                                bool includeChatWorking = true) {
    QList<Row> rows{
        {0, QStringLiteral("frame"), QStringLiteral("Shop / Release flow (GitHub, AWS)")},
        {2, QStringLiteral("panel"), QStringLiteral("Shop / Release flow (GitHub, AWS)")},
        {4, QStringLiteral("document web"), QStringLiteral("Shop / Release flow (GitHub, AWS)")},
        {6, QStringLiteral("panel"), QStringLiteral("Threads")},
        {8, QStringLiteral("push button"), QStringLiteral("Working 2")},
        {8, QStringLiteral("push button"),
         QStringLiteral("Release flow (GitHub, AWS)%1, Shop").arg(release)},
        {10, QStringLiteral("label"), QStringLiteral("Release flow (GitHub, AWS)")},
        {10, QStringLiteral("push button"), QStringLiteral("Settle thread")},
        {8, QStringLiteral("push button"), QStringLiteral("Feature parity%1, Shop").arg(other)},
        {10, QStringLiteral("label"), QStringLiteral("Feature parity")},
        {6, QStringLiteral("panel"), QStringLiteral("Conversation")},
    };
    if (includeChatWorking)
        rows.append({8, QStringLiteral("label"), QStringLiteral("Working 1h 50m")});
    rows.append({8, QStringLiteral("label"),
                 QStringLiteral("Checks pass. Still working on the description, then Working again.")});
    return WindowContent{rows, true, false};
}

WatchPlan parsePlan(const QJsonObject &extra) {
    QJsonObject args{
        {QStringLiteral("window_id"), QStringLiteral("win-91")},
        {QStringLiteral("title"), QStringLiteral("Release flow finishes")},
    };
    for (auto it = extra.begin(); it != extra.end(); ++it)
        args.insert(it.key(), it.value());
    WatchRequest req;
    QString err;
    const bool ok = Engine::parseWatch(args, req, &err);
    Q_ASSERT_X(ok, "parsePlan", qPrintable(err));
    return req.plan;
}

}

class MonitorTests : public QObject {
    Q_OBJECT

    const QDateTime start = QDateTime::fromSecsSinceEpoch(1800000000, QTimeZone::utc());

    QDateTime atMinutes(double minutes) const {
        return start.addMSecs(qRound64(minutes * 60.0 * 1000.0));
    }

    Trigger workingWatch(int minutes = 5) const {
        const Window win = makeWindow(QStringLiteral("win-91"), QStringLiteral("Agents"),
                                      QStringLiteral("Agents"));
        const WindowContent content{
            {
                {0, QStringLiteral("frame"), QStringLiteral("Agents")},
                {2, QStringLiteral("push button"), QStringLiteral("(Release flow, Working)")},
            },
            true,
            false,
        };
        const WatchPlan plan{QStringLiteral("win-91"), QStringLiteral("Release flow"),
                             Sign::disappears(QStringLiteral("Working")), minutes};
        QString err;
        const auto watch = WindowWatch::create(plan, win, content, &err);
        Q_ASSERT_X(watch.has_value(), "workingWatch", qPrintable(err));
        return Trigger::fromWindow(*watch);
    }

private slots:
    void watchingAgainWhileTheNewsIsHandledSurvivesIt() {
        Engine engine;
        const auto first = engine.add(workingWatch(), "Thread", "Continue it", false, start)->id;
        const auto second = engine.add(workingWatch(), "Thread", "Continue it", false, start)->id;
        QVERIFY(first != second);
        QVERIFY(!engine.finish(first, News::happened(), Outcome::Told));
        QCOMPARE(engine.monitors().size(), 1);
        QCOMPARE(engine.monitors().first().id, second);
    }

    void relaunchChecksWatchesAtOnceAndDropsWhatWentStale() {
        Engine saved;
        const auto start = QDateTime(QDate(2026, 12, 23), QTime(9, 0), QTimeZone::utc());
        const auto at = [&start](int minutes) { return start.addSecs(minutes * 60); };
        const auto watched = saved.add(workingWatch(60), "Thread", {}, false, start)->id;
        const auto reminder = saved.add(Trigger::fromSchedule(Schedule::once(at(30))), "Call Ana", "Remind me", false, start)->id;
        const auto inbox = saved.add(Trigger::fromSchedule(Schedule::every(600)), "Inbox", "Check it", true, start)->id;
        const auto ids = [](const QList<Monitor> &monitors) {
            QStringList result;
            for (const auto &monitor : monitors)
                result.append(monitor.id);
            result.sort();
            return result;
        };

        Engine soon(saved.monitors());
        QVERIFY(soon.relaunch(at(10)).isEmpty());
        QCOMPARE(ids(soon.due(at(10))), QStringList{watched});

        Engine later(saved.monitors());
        QVERIFY(later.relaunch(at(120)).isEmpty());
        QCOMPARE(later.observe(reminder, Observation::due(), at(120)), std::optional(News::missed()));
        QVERIFY(!later.finish(reminder, News::missed(), Outcome::Told));
        QCOMPARE(ids(later.monitors()), QStringList({watched, inbox}));

        Engine nextWeek(saved.monitors());
        QCOMPARE(ids(nextWeek.relaunch(at(7 * 1440))), QStringList({watched, reminder}));
        QCOMPARE(ids(nextWeek.monitors()), QStringList{inbox});
    }

    void pausedMonitorStaysQuietUntilResumedOrAskedToRun() {
        Engine engine;
        const auto start = QDateTime(QDate(2026, 12, 23), QTime(9, 0), QTimeZone::utc());
        const auto at = [&start](int minutes) { return start.addSecs(minutes * 60); };
        const auto ids = [&engine](const QDateTime &now) {
            QStringList out;
            for (const auto &monitor : engine.due(now))
                out.append(monitor.id);
            return out;
        };
        const auto watched = engine.add(workingWatch(), "Thread", {}, false, start)->id;
        const auto inbox = engine.add(Trigger::fromSchedule(Schedule::every(30)), "Inbox", "Check it", true, start)->id;
        const auto call = engine.add(Trigger::fromSchedule(Schedule::once(at(20))), "Call Ana", "Remind me", false, start)->id;
        for (const auto &id : {watched, inbox, call})
            engine.setPaused(id, true, at(1));
        QVERIFY(engine.relaunch(at(3000)).isEmpty());
        QVERIFY(ids(at(3000)).isEmpty());

        for (const auto &id : {watched, inbox, call})
            engine.setPaused(id, false, at(3000));
        QVERIFY(!engine.monitors()[0].paused && !engine.monitors()[1].paused && engine.monitors()[2].paused);
        QCOMPARE(ids(at(3000)), QStringList{watched});
        QCOMPARE(engine.monitors()[1].nextCheck, at(3030));

        engine.runNow(call);
        QVERIFY(ids(at(3001)).contains(call));
        QCOMPARE(engine.observe(call, Observation::due(), at(3001)), std::optional(News::due()));
        QVERIFY(!ids(at(3001)).contains(call));
        engine.finish(call, News::due(), Outcome::Done);
        QCOMPARE(engine.monitors().size(), 2);

        const QList<std::pair<Outcome, Result>> results{{Outcome::Done, Result::Succeeded}, {Outcome::Failed, Result::Failed},
            {Outcome::Stopped, Result::Stopped}, {Outcome::NothingYet, Result::Succeeded}, {Outcome::Told, Result::None}};
        for (const auto &[outcome, result] : results) {
            engine.finish(inbox, News::due(), outcome);
            QCOMPARE(engine.monitors()[1].lastResult, result);
        }
    }

    void threadDoneWhenOwnRowStopsWorking() {
        const Window win = makeWindow();
        QString err;
        const auto watch = WindowWatch::create(
            parsePlan({{QStringLiteral("item"), QStringLiteral("Release flow (GitHub, AWS)")},
                       {QStringLiteral("while_shown"), QStringLiteral("Working")}}),
            win, makeAgentsContent(), &err);
        QVERIFY2(watch.has_value(), qPrintable(err));
        QCOMPARE(watch->check(makeAgentsContent(), win), Check::Waiting);
        QCOMPARE(watch->check(makeAgentsContent(QStringLiteral(", Working"), QString{}), win),
                 Check::Waiting);
        QCOMPARE(watch->check(makeAgentsContent(QString{}, QStringLiteral(", Working"), false), win),
                 Check::Happened);
        QCOMPARE(watch->check(makeAgentsContent(QString{}),
                              win.retitled(QStringLiteral("Shop / Feature parity"))),
                 Check::Happened);
    }

    void ambiguousOrMissingWatchExplainsWhatToPass() {
        const Window win = makeWindow();
        QString err;

        QVERIFY(!WindowWatch::create(
            parsePlan({{QStringLiteral("while_shown"), QStringLiteral("Working")}}),
            win, makeAgentsContent(), &err).has_value());
        QVERIFY2(err.contains(QStringLiteral("Feature parity, Working")), qPrintable(err));
        QVERIFY(err.contains(QStringLiteral("Pass item with the name of the one to watch:")));

        QVERIFY(!WindowWatch::create(
            parsePlan({{QStringLiteral("item"), QStringLiteral("Feature parity")},
                       {QStringLiteral("while_shown"), QStringLiteral("Working")}}),
            win, makeAgentsContent(QStringLiteral(", Working"), QString{}), &err).has_value());
        QVERIFY2(err.contains(QStringLiteral("on the same row as \u201CFeature parity\u201D")),
                 qPrintable(err));

        QVERIFY(!WindowWatch::create(
            parsePlan({{QStringLiteral("item"), QStringLiteral("Checkout")},
                       {QStringLiteral("while_shown"), QStringLiteral("Working")}}),
            win, makeAgentsContent(), &err).has_value());
        QVERIFY2(err.contains(QStringLiteral("isn't in that window")), qPrintable(err));

        QVERIFY(!WindowWatch::create(
            parsePlan({{QStringLiteral("until_shown"), QStringLiteral("Checks pass")}}),
            win, makeAgentsContent(), &err).has_value());
        QVERIFY2(err.contains(QStringLiteral("is already shown")), qPrintable(err));
    }

    void textGoneWithTabRowOrPageIsNotNews() {
        const Window win = makeWindow();
        const WindowContent one{
            {
                {0, QStringLiteral("frame"), QStringLiteral("Build")},
                {2, QStringLiteral("document web"), QStringLiteral("Build")},
                {4, QStringLiteral("label"), QStringLiteral("In progress 4m 12s")},
            },
            true,
            false,
        };
        const WindowContent done{
            {
                {0, QStringLiteral("frame"), QStringLiteral("Build")},
                {2, QStringLiteral("document web"), QStringLiteral("Build")},
                {4, QStringLiteral("label"), QStringLiteral("Success")},
            },
            true,
            false,
        };
        QString err;
        const auto watch = WindowWatch::create(
            parsePlan({{QStringLiteral("while_shown"), QStringLiteral("In progress 3m 58s")}}),
            win, one, &err);
        QVERIFY2(watch.has_value(), qPrintable(err));
        QCOMPARE(watch->check(one, win), Check::Waiting);
        QCOMPARE(watch->check(done, win), Check::Happened);
        QCOMPARE(watch->check(done, win.retitled(QStringLiteral("Inbox"))), Check::OutOfView);
        QCOMPARE(watch->check(done, makeWindow(QStringLiteral("win-92"))), Check::OutOfView);
        QCOMPARE(watch->check(WindowContent{done.rows, false, false}, win), Check::OutOfView);
        QCOMPARE(watch->check(WindowContent{done.rows, true, true}, win), Check::OutOfView);
        QCOMPARE(watch->check(WindowContent{{}, true, false}, win), Check::OutOfView);
        QCOMPARE(watch->check(done, win.retitled(QStringLiteral("* (3) Shop / Release flow - 2 new messages"))),
                 Check::Happened);

        const auto thread = WindowWatch::create(
            parsePlan({{QStringLiteral("item"), QStringLiteral("Release flow")},
                       {QStringLiteral("while_shown"), QStringLiteral("Working")}}),
            win, makeAgentsContent(), &err);
        QVERIFY2(thread.has_value(), qPrintable(err));
        QCOMPARE(thread->check(done, win), Check::OutOfView);
    }

    void terminalAndTableRowKeepStateApartFromName() {
        const Window terminal = makeWindow(QStringLiteral("win-91"), QStringLiteral("Terminal"),
                                           QStringLiteral("\u2733 build"), true);
        const WindowContent busy{
            {
                {0, QStringLiteral("frame"), QStringLiteral("\u2733 build")},
                {2, QStringLiteral("text"),
                 QStringLiteral("$ claude\n\u273B Cooking\u2026 (12s \u00B7 esc to interrupt)\n> ")},
            },
            true,
            false,
        };
        const WindowContent idle{
            {
                {0, QStringLiteral("frame"), QStringLiteral("build")},
                {2, QStringLiteral("text"), QStringLiteral("$ claude\nAll tests pass.\n> ")},
            },
            true,
            false,
        };
        QString err;
        const auto agent = WindowWatch::create(
            parsePlan({{QStringLiteral("while_shown"), QStringLiteral("esc to interrupt")}}),
            terminal, busy, &err);
        QVERIFY2(agent.has_value(), qPrintable(err));
        QCOMPARE(agent->check(busy, terminal), Check::Waiting);
        QCOMPARE(agent->check(idle, terminal.retitled(QStringLiteral("build"))), Check::Happened);

        const auto makeChecks = [](const QString &buildState) {
            return WindowContent{
                {
                    {0, QStringLiteral("document web"), QStringLiteral("Checks")},
                    {2, QStringLiteral("table"), QString{}},
                    {4, QStringLiteral("table row"), QString{}},
                    {6, QStringLiteral("table cell"), QString{}},
                    {8, QStringLiteral("label"), QStringLiteral("build")},
                    {6, QStringLiteral("table cell"), QString{}},
                    {8, QStringLiteral("label"), buildState},
                    {4, QStringLiteral("table row"), QString{}},
                    {6, QStringLiteral("table cell"), QString{}},
                    {8, QStringLiteral("label"), QStringLiteral("lint")},
                    {6, QStringLiteral("table cell"), QString{}},
                    {8, QStringLiteral("label"), QStringLiteral("Passed")},
                },
                true,
                false,
            };
        };
        const Window win = makeWindow();
        const auto build = WindowWatch::create(
            parsePlan({{QStringLiteral("item"), QStringLiteral("build")},
                       {QStringLiteral("until_shown"), QStringLiteral("Passed")}}),
            win, makeChecks(QStringLiteral("Running")), &err);
        QVERIFY2(build.has_value(), qPrintable(err));
        QCOMPARE(build->check(makeChecks(QStringLiteral("Running")), win), Check::Waiting);
        QCOMPARE(build->check(makeChecks(QStringLiteral("Passed")), win), Check::Happened);
    }

    void unicodePercentAndPageRoleFiltering() {
        const WindowContent content{
            {
                {0, QStringLiteral("frame"), QStringLiteral("Working")},
                {1, QStringLiteral("window"), QStringLiteral("Working")},
                {2, QStringLiteral("dialog"), QStringLiteral("Working")},
                {3, QStringLiteral("document web"), QStringLiteral("Working")},
                {4, QStringLiteral("document frame"), QStringLiteral("Working")},
                {5, QStringLiteral("list item"), QStringLiteral("Caf\u0065\u0301")},
                {7, QStringLiteral("static"), QStringLiteral("Trabalhando 45%")},
                {5, QStringLiteral("list item"), QStringLiteral("Sync")},
                {7, QStringLiteral("static"), QStringLiteral("100%")},
            },
            true,
            false,
        };
        const auto pageMatches = content.places(Sign::disappears(QStringLiteral("Working")));
        QVERIFY(pageMatches.has_value());
        QVERIFY(pageMatches->isEmpty());

        const auto unicodeMatch = content.places(
            Sign::disappears(QStringLiteral("Trabalhando 12%")), QStringLiteral("Caf\u00E9"));
        QVERIFY(unicodeMatch.has_value());
        QCOMPARE(unicodeMatch->size(), 1);

        const auto percentMatch = content.places(
            Sign::appears(QStringLiteral("100%")), QStringLiteral("Sync"));
        QVERIFY(percentMatch.has_value());
        QCOMPARE(percentMatch->size(), 1);
    }

    void changeIsToldOnceAfterSecondLookAndOnlyWhenItHolds() {
        Engine engine;
        QString err;
        const auto added = engine.add(workingWatch(), QStringLiteral("Done"), QString{}, false, start, &err);
        QVERIFY2(added.has_value(), qPrintable(err));
        const QString id = added->id;

        QVERIFY(engine.due(atMinutes(4.9)).isEmpty());
        const auto dueAt5 = engine.due(atMinutes(5));
        QCOMPARE(dueAt5.size(), 1);
        QCOMPARE(dueAt5.first().id, id);

        QVERIFY(!engine.observe(id, Observation::window(Check::Waiting), atMinutes(5)).has_value());
        QVERIFY(!engine.observe(id, Observation::window(Check::Happened, QStringLiteral("a")),
                                atMinutes(10)).has_value());
        QCOMPARE(engine.due(atMinutes(10.2)).size(), 1);
        QVERIFY(!engine.observe(id, Observation::window(Check::Waiting), atMinutes(10.2)).has_value());
        QVERIFY(!engine.observe(id, Observation::window(Check::Happened, QStringLiteral("b")),
                                atMinutes(15.2)).has_value());

        const auto news = engine.observe(id, Observation::window(Check::Happened, QStringLiteral("c")),
                                         atMinutes(15.4));
        QCOMPARE(news, std::optional<News>(News::happened(QStringLiteral("c"))));
        const auto last = engine.finish(id, *news, Outcome::Told);
        QVERIFY(!last.has_value());
        QVERIFY(engine.monitors().isEmpty());
    }

    void repeatingWatchWaitsForWorkToStartAgainBeforeTellingAgain() {
        Engine engine;
        QString err;
        const auto added = engine.add(workingWatch(1), QStringLiteral("Done"), QString{}, true, start, &err);
        QVERIFY2(added.has_value(), qPrintable(err));
        const QString id = added->id;

        QList<int> told;
        for (int minute = 1; minute <= 12; ++minute) {
            const Check check = (minute == 1 || (minute >= 4 && minute <= 6))
                ? Check::Waiting
                : Check::Happened;
            for (double offset : {0.0, 0.2}) {
                if (const auto news = engine.observe(id, Observation::window(check),
                                                     atMinutes(double(minute) + offset))) {
                    told.append(minute);
                    engine.finish(id, *news, Outcome::Told);
                }
            }
        }
        QCOMPARE(told, (QList<int>{2, 7}));
        QCOMPARE(engine.monitors().size(), 1);
    }

    void promptWatchStaysWithItsThreadAndEndsWithTheWork() {
        const auto window = makeWindow();
        const auto thread = [](const QStringList &buttons) {
            WindowContent content{{{0, QStringLiteral("frame"), QStringLiteral("QA plan")}}, true, false};
            for (const auto &button : buttons)
                content.rows.append({2, QStringLiteral("push button"), button});
            return content;
        };
        QJsonObject args{{"window_id", "win-91"}, {"title", "QA"}, {"while_shown", "Claude is responding"}, {"until_shown", "Allow once"}};
        WatchRequest request;
        QString err;
        QVERIFY(!Engine::parseWatch(args, request, &err));
        QCOMPARE(err, QStringLiteral("Pass task with while_shown and until_shown."));
        args["task"] = "Allow Jira edits once";
        QVERIFY2(Engine::parseWatch(args, request, &err), qPrintable(err));
        QVERIFY(request.repeats);

        const auto asking = thread({"Claude is responding", "Allow once"});
        QVERIFY(!WindowWatch::create(request.plan, window, thread({"Allow once"}), &err));
        const auto watch = WindowWatch::create(request.plan, window, asking, &err);
        QVERIFY2(watch.has_value(), qPrintable(err));
        const auto other = window.retitled("Another thread");
        QCOMPARE(watch->check(asking, window), Check::Happened);
        QCOMPARE(watch->check(thread({"Claude is responding"}), window), Check::Waiting);
        QCOMPARE(watch->check(thread({"Allow once"}), window), Check::Happened);
        QCOMPARE(watch->check(thread({"Send"}), window), Check::Ended);
        QCOMPARE(watch->check(asking, other), Check::OutOfView);
        QCOMPARE(watch->check(thread({"Send"}), other), Check::OutOfView);

        const auto prompts = [&](Engine &engine) {
            return engine.add(Trigger::fromWindow(*watch), request.title, request.task, request.repeats, start)->id;
        };
        const auto wake = [&](Engine &engine, const QString &id, double minute) {
            engine.observe(id, Observation::window(Check::Happened), atMinutes(minute));
            return engine.observe(id, Observation::window(Check::Happened), atMinutes(minute + 0.2));
        };
        Engine engine;
        auto id = prompts(engine);
        // The second prompt came up before Hexpert ever saw the first one gone.
        for (const double minute : {1.0, 2.0}) {
            QCOMPARE(wake(engine, id, minute), std::optional(News::happened()));
            QVERIFY(!engine.finish(id, News::happened(), Outcome::NothingYet));
        }
        for (int minute = 3; minute <= 30; ++minute) {
            engine.observe(id, Observation::window(Check::Waiting), atMinutes(minute));
            QCOMPARE(wake(engine, id, minute + 0.5), std::optional(News::happened()));
            QVERIFY(!engine.finish(id, News::happened(), Outcome::Done));
        }
        for (const auto &[outcome, left] : {std::pair{Outcome::NothingYet, 1}, std::pair{Outcome::Done, 0}}) {
            QVERIFY(!engine.observe(id, Observation::window(Check::Ended, "a"), atMinutes(40)));
            QCOMPARE(engine.observe(id, Observation::window(Check::Ended, "b"), atMinutes(40.2)), std::optional(News::finished("b")));
            QCOMPARE(Engine::message(engine.monitors().first(), News::finished()),
                     QStringLiteral("QA: “Claude is responding” is no longer shown in Agents."));
            QVERIFY(!engine.finish(id, News::finished(), outcome));
            QCOMPARE(engine.monitors().size(), left);
        }

        id = prompts(engine);
        QVERIFY(wake(engine, id, 1));
        engine.finish(id, News::happened(), Outcome::Stopped);
        QVERIFY(!wake(engine, id, 2));
        engine.observe(id, Observation::window(Check::Waiting), atMinutes(3));
        QVERIFY(wake(engine, id, 4));
        engine.remove(id);

        id = prompts(engine);
        for (int i = 1; i <= 10; ++i) {
            QVERIFY(wake(engine, id, 1));
            QCOMPARE(engine.finish(id, News::happened(), Outcome::Told), i < 10 ? std::nullopt : std::optional(News::gaveUp()));
        }
        QVERIFY(engine.monitors().isEmpty());

        QTemporaryDir dir;
        id = prompts(engine);
        QVERIFY(save(dir.filePath("monitors.json"), engine.monitors()));
        QCOMPARE(load(dir.filePath("monitors.json")), engine.monitors());
    }

    void watchReportsLostOnceAndStopsOnClosedBlockedOrEarlyLimit() {
        Engine engine;
        QString err;
        const auto added = engine.add(workingWatch(10), QStringLiteral("Done"), QString{}, false, start, &err);
        QVERIFY2(added.has_value(), qPrintable(err));
        const QString id = added->id;

        QList<std::optional<News>> lostSeq;
        for (int i = 1; i <= 8; ++i)
            lostSeq.append(engine.observe(id, Observation::window(Check::OutOfView), atMinutes(i * 10)));
        QCOMPARE(lostSeq.size(), 8);
        QVERIFY(!lostSeq[0].has_value());
        QVERIFY(!lostSeq[1].has_value());
        QCOMPARE(lostSeq[2], std::optional<News>(News::lost()));
        for (int i = 3; i < 8; ++i)
            QVERIFY(!lostSeq[i].has_value());

        QVERIFY(!engine.finish(id, News::lost(), Outcome::Told).has_value());
        QCOMPARE(engine.monitors().size(), 1);

        for (int i = 0; i < 9; ++i)
            QVERIFY(!engine.finish(id, News::happened(), Outcome::NothingYet).has_value());
        QCOMPARE(engine.finish(id, News::happened(), Outcome::NothingYet),
                 std::optional<News>(News::gaveUp()));
        QVERIFY(engine.monitors().isEmpty());

        const auto closed = engine.add(workingWatch(), QStringLiteral("Done"), QString{}, true, start, &err);
        QVERIFY(closed.has_value());
        QCOMPARE(engine.observe(closed->id, Observation::closed(), atMinutes(5)),
                 std::optional<News>(News::closed()));
        QVERIFY(!engine.finish(closed->id, News::closed(), Outcome::Told).has_value());
        QVERIFY(engine.monitors().isEmpty());

        const auto blocked = engine.add(workingWatch(), QStringLiteral("Done"), QString{}, true, start, &err);
        QVERIFY(blocked.has_value());
        QCOMPARE(engine.observe(blocked->id, Observation::blocked(), atMinutes(5)),
                 std::optional<News>(News::blocked()));
        QVERIFY(!engine.finish(blocked->id, News::blocked(), Outcome::Told).has_value());
        QVERIFY(engine.monitors().isEmpty());
    }

    void schedulesKeepPaceSkipMissedTimeAndEndAfterOnceOrFailures() {
        const QTimeZone sp("America/Sao_Paulo");
        QVERIFY(sp.isValid());
        const auto date = [&](int day, int hour, int minute = 0) {
            return QDateTime(QDate(2026, 12, day), QTime(hour, minute), sp);
        };

        // 23 December 2026 is a Wednesday.
        const Schedule weekdays = Schedule::daily(9, 0, {2, 3, 4, 5, 6});
        QCOMPARE(weekdays.next(date(23, 8), sp), date(23, 9));
        QCOMPARE(weekdays.next(date(25, 9), sp), date(28, 9));
        QVERIFY(!weekdays.isMissed(date(23, 9), date(23, 9, 5)));
        QVERIFY(!weekdays.isMissed(date(23, 9), date(23, 9, 10)));
        QVERIFY(weekdays.isMissed(date(23, 9), date(23, 9, 10).addSecs(1)));
        QVERIFY(weekdays.isMissed(date(23, 9), date(23, 18)));

        ScheduleRequest friday;
        QString err;
        QVERIFY2(Engine::parseSchedule(
                     QJsonObject{
                         {QStringLiteral("title"), QStringLiteral("Report")},
                         {QStringLiteral("task"), QStringLiteral("Send it")},
                         {QStringLiteral("time"), QStringLiteral("17:30")},
                         {QStringLiteral("days"), QJsonArray{QStringLiteral("friday")}},
                     },
                     date(23, 8), friday, &err, sp),
                 qPrintable(err));
        QCOMPARE(friday.schedule, Schedule::once(date(25, 17, 30)));
        QCOMPARE(friday.title, QStringLiteral("Report"));
        QCOMPARE(friday.task, QStringLiteral("Send it"));
        QVERIFY(!friday.repeats);

        Engine engine;
        const auto often = engine.add(Trigger::fromSchedule(Schedule::every(5)),
                                      QStringLiteral("Inbox"), QStringLiteral("Check it"), true, start, &err);
        const auto once = engine.add(Trigger::fromSchedule(Schedule::once(atMinutes(20))),
                                     QStringLiteral("Call Ana"), QStringLiteral("Remind me"), false, start, &err);
        QVERIFY(often.has_value());
        QVERIFY(once.has_value());

        QCOMPARE(engine.observe(often->id, Observation::due(), atMinutes(60)),
                 std::optional<News>(News::due()));
        QCOMPARE(engine.monitors().first().nextCheck, atMinutes(65));

        QCOMPARE(engine.observe(once->id, Observation::due(), atMinutes(60)),
                 std::optional<News>(News::due()));
        QCOMPARE(engine.monitors().size(), 2);

        QVERIFY(!engine.finish(once->id, News::due(), Outcome::Told).has_value());
        QVERIFY(!engine.finish(often->id, News::due(), Outcome::Failed).has_value());
        QVERIFY(!engine.finish(often->id, News::due(), Outcome::Failed).has_value());
        QCOMPARE(engine.finish(often->id, News::due(), Outcome::Failed),
                 std::optional<News>(News::gaveUp()));
        QVERIFY(engine.monitors().isEmpty());

        const auto morning = engine.add(Trigger::fromSchedule(weekdays),
                                        QStringLiteral("Briefing"), QStringLiteral("Summarize"),
                                        true, date(23, 8), &err, sp);
        QVERIFY2(morning.has_value(), qPrintable(err));
        QVERIFY(!engine.observe(morning->id, Observation::due(), date(23, 18), sp).has_value());
        QCOMPARE(engine.monitors().first().nextCheck, date(24, 9));
    }

    void dailyScheduleHandlesDstSpringForwardAndFallBack() {
        const QTimeZone nyc("America/New_York");
        QVERIFY(nyc.isValid());

        // Spring forward on Sunday 2026-03-08 (02:00 EST -> 03:00 EDT).
        const Schedule nineAm = Schedule::daily(9, 0);
        const QDateTime beforeSpring(QDate(2026, 3, 7), QTime(9, 0), nyc);
        const QDateTime springNext = nineAm.next(beforeSpring, nyc);
        QCOMPARE(springNext.toTimeZone(nyc).date(), QDate(2026, 3, 8));
        QCOMPARE(springNext.toTimeZone(nyc).time(), QTime(9, 0));
        QCOMPARE(beforeSpring.secsTo(springNext), 23 * 3600);

        // Skipped wall-clock time (02:30 on spring-forward Sunday) snaps to 03:00 EDT.
        const Schedule twoThirty = Schedule::daily(2, 30);
        const QDateTime springBeforeGap(QDate(2026, 3, 8), QTime(1, 0), nyc);
        const QDateTime gapNext = twoThirty.next(springBeforeGap, nyc);
        QCOMPARE(gapNext.toTimeZone(nyc).date(), QDate(2026, 3, 8));
        QCOMPARE(gapNext.toTimeZone(nyc).time(), QTime(3, 0));
        const QDateTime afterGap = twoThirty.next(gapNext, nyc);
        QCOMPARE(afterGap.toTimeZone(nyc).date(), QDate(2026, 3, 9));
        QCOMPARE(afterGap.toTimeZone(nyc).time(), QTime(2, 30));

        // Fall back on Sunday 2026-11-01 (02:00 EDT -> 01:00 EST).
        const QDateTime beforeFall(QDate(2026, 10, 31), QTime(9, 0), nyc);
        const QDateTime fallNext = nineAm.next(beforeFall, nyc);
        QCOMPARE(fallNext.toTimeZone(nyc).date(), QDate(2026, 11, 1));
        QCOMPARE(fallNext.toTimeZone(nyc).time(), QTime(9, 0));
        QCOMPARE(beforeFall.secsTo(fallNext), 25 * 3600);

        // Ambiguous time (01:30 on fall-back Sunday) fires once at first occurrence (EDT), then next day.
        const Schedule oneThirty = Schedule::daily(1, 30);
        const QDateTime beforeFold(QDate(2026, 11, 1), QTime(0, 30), nyc);
        const QDateTime foldFirst = oneThirty.next(beforeFold, nyc);
        QCOMPARE(foldFirst.toTimeZone(nyc).date(), QDate(2026, 11, 1));
        QCOMPARE(foldFirst.toTimeZone(nyc).time(), QTime(1, 30));
        QCOMPARE(beforeFold.secsTo(foldFirst), 3600);
        const QDateTime foldNext = oneThirty.next(foldFirst, nyc);
        QCOMPARE(foldNext.toTimeZone(nyc).date(), QDate(2026, 11, 2));
        QCOMPARE(foldNext.toTimeZone(nyc).time(), QTime(1, 30));
        QCOMPARE(foldFirst.secsTo(foldNext), 25 * 3600);
    }

    void replacementLimitsAndArgumentValidation() {
        Engine engine;
        QString err;
        const auto m1 = engine.add(workingWatch(5), QStringLiteral("Release flow finishes"),
                                   QString{}, false, start, &err);
        const auto m2 = engine.add(Trigger::fromSchedule(Schedule::every(30)),
                                   QStringLiteral("Inbox"), QStringLiteral("Check it"), true, start, &err);
        const auto m3 = engine.add(workingWatch(5), QStringLiteral("Release flow finishes"),
                                   QString{}, false, start, &err);
        QVERIFY(m1.has_value() && m2.has_value() && m3.has_value());
        QCOMPARE(m1->id, QStringLiteral("m1"));
        QCOMPARE(m2->id, QStringLiteral("m2"));
        QCOMPARE(m3->id, QStringLiteral("m3"));
        QCOMPARE(engine.monitors().size(), 2);
        QCOMPARE(engine.monitors()[0].id, QStringLiteral("m2"));
        QCOMPARE(engine.monitors()[1].id, QStringLiteral("m3"));

        QVERIFY(!engine.add(Trigger::fromSchedule(Schedule::once(start)),
                            QStringLiteral("Past"), QStringLiteral("Do it"), false, start, &err).has_value());
        QCOMPARE(err, QStringLiteral("That time has already passed."));

        for (int i = 0; i < 18; ++i) {
            QVERIFY(engine.add(Trigger::fromSchedule(Schedule::every(10)),
                               QStringLiteral("Task %1").arg(i), QStringLiteral("Do"), true, start, &err).has_value());
        }
        QCOMPARE(engine.monitors().size(), Engine::kMaxMonitors);
        QVERIFY(!engine.add(Trigger::fromSchedule(Schedule::every(10)),
                            QStringLiteral("Overflow"), QStringLiteral("Do"), true, start, &err).has_value());
        QCOMPARE(err, QStringLiteral("Hexpert is already keeping up with 20 things. Stop one first."));
        // Replacing an existing watch while at capacity succeeds.
        QVERIFY2(engine.add(workingWatch(5), QStringLiteral("Replaced"), QString{}, false, start, &err).has_value(),
                 qPrintable(err));
        QCOMPARE(engine.monitors().size(), Engine::kMaxMonitors);

        WatchRequest watchReq;
        QVERIFY(!Engine::parseWatch(QJsonObject{{QStringLiteral("window_id"), 91},
                                                {QStringLiteral("title"), QStringLiteral("Bad")},
                                                {QStringLiteral("while_shown"), QStringLiteral("a")}},
                                    watchReq, &err));
        QCOMPARE(err, QStringLiteral("Pass window_id."));

        QVERIFY(!Engine::parseWatch(QJsonObject{{QStringLiteral("window_id"), QStringLiteral("w1")},
                                                {QStringLiteral("title"), QStringLiteral("Both")},
                                                {QStringLiteral("while_shown"), QStringLiteral("a")},
                                                {QStringLiteral("until_shown"), QStringLiteral("b")}},
                                    watchReq, &err));
        QCOMPARE(err, QStringLiteral("Pass task with while_shown and until_shown."));

        QVERIFY(!Engine::parseWatch(QJsonObject{{QStringLiteral("window_id"), QStringLiteral("w1")},
                                                {QStringLiteral("title"), QStringLiteral("Fast")},
                                                {QStringLiteral("while_shown"), QStringLiteral("a")},
                                                {QStringLiteral("every_minutes"), 0}},
                                    watchReq, &err));
        QCOMPARE(err, QStringLiteral("Pass every_minutes between 1 and 10080."));

        QVERIFY(Engine::parseWatch(QJsonObject{{QStringLiteral("window_id"), QStringLiteral("w1")},
                                               {QStringLiteral("title"), QString(100, QLatin1Char('x'))},
                                               {QStringLiteral("while_shown"), QStringLiteral("Working")},
                                               {QStringLiteral("keep_watching"), true}},
                                   watchReq, &err));
        QCOMPARE(watchReq.title.size(), 80);
        QCOMPARE(watchReq.plan.minutes, 1);
        QVERIFY(watchReq.repeats);

        ScheduleRequest schedReq;
        QVERIFY(!Engine::parseSchedule(QJsonObject{{QStringLiteral("title"), QStringLiteral("No task")},
                                                   {QStringLiteral("in_minutes"), 5}},
                                       start, schedReq, &err));
        QCOMPARE(err, QStringLiteral("Pass task."));

        QVERIFY(!Engine::parseSchedule(QJsonObject{{QStringLiteral("title"), QStringLiteral("Two")},
                                                   {QStringLiteral("task"), QStringLiteral("Do")},
                                                   {QStringLiteral("in_minutes"), 5},
                                                   {QStringLiteral("every_minutes"), 10}},
                                       start, schedReq, &err));
        QCOMPARE(err, QStringLiteral("Pass one of in_minutes, every_minutes or time."));

        QVERIFY(!Engine::parseSchedule(QJsonObject{{QStringLiteral("title"), QStringLiteral("Bad time")},
                                                   {QStringLiteral("task"), QStringLiteral("Do")},
                                                   {QStringLiteral("time"), QStringLiteral("24:00")}},
                                       start, schedReq, &err));
        QCOMPARE(err, QStringLiteral("Pass time as HH:MM in 24-hour time."));

        QVERIFY(!Engine::parseSchedule(QJsonObject{{QStringLiteral("title"), QStringLiteral("Bad day")},
                                                   {QStringLiteral("task"), QStringLiteral("Do")},
                                                   {QStringLiteral("time"), QStringLiteral("09:00")},
                                                   {QStringLiteral("days"), QJsonArray{QStringLiteral("funday")}}},
                                       start, schedReq, &err));
        QCOMPARE(err, QStringLiteral("Pass days as names such as monday."));
    }

    void messagesAndSummariesMatchMacCopy() {
        Engine engine;
        QString err;
        const auto dis = engine.add(workingWatch(5), QStringLiteral("Done"), QString{}, false, start, &err);
        QVERIFY(dis.has_value());
        QCOMPARE(Engine::message(*dis, News::happened()),
                 QStringLiteral("Done: \u201CWorking\u201D is no longer shown in Agents."));
        QCOMPARE(Engine::message(*dis, News::lost()),
                 QStringLiteral("Done: it hasn't been in view in Agents for a while. Hexpert keeps checking in case it comes back."));
        QCOMPARE(Engine::message(*dis, News::closed()),
                 QStringLiteral("Done: its Agents window was closed, so Hexpert stopped watching."));
        QCOMPARE(Engine::message(*dis, News::blocked()),
                 QStringLiteral("Done: Hexpert may no longer use Agents, so it stopped watching."));
        QCOMPARE(Engine::message(*dis, News::gaveUp()),
                 QStringLiteral("Done: Hexpert stopped, because it didn't work several times in a row."));
        QVERIFY(Engine::summary(*dis, QTimeZone::utc()).startsWith(
            QStringLiteral("m1: Done (watching Agents every 5 min, next ")));

        const Window win = makeWindow();
        const auto appWatch = WindowWatch::create(
            WatchPlan{QStringLiteral("win-91"), QString{}, Sign::appears(QStringLiteral("Passed")), 2},
            win, WindowContent{{{0, QStringLiteral("label"), QStringLiteral("Running")}}, true, false}, &err);
        QVERIFY(appWatch.has_value());
        const auto appMon = engine.add(Trigger::fromWindow(*appWatch), QStringLiteral("Build"),
                                       QString{}, false, start, &err);
        QVERIFY(appMon.has_value());
        QCOMPARE(Engine::message(*appMon, News::happened()),
                 QStringLiteral("Build: \u201CPassed\u201D is now shown in Agents."));
        QVERIFY(Engine::summary(*appMon, QTimeZone::utc()).contains(
            QStringLiteral("\u201CShop / Release flow\u201D (Agents) every 2 min")));

        const auto sched = engine.add(Trigger::fromSchedule(Schedule::daily(9, 5, {2, 6})),
                                      QStringLiteral("Standup"), QStringLiteral("Prep"), true,
                                      start, &err, QTimeZone::utc());
        QVERIFY(sched.has_value());
        QCOMPARE(Engine::message(*sched, News::due()), QStringLiteral("Standup: it's time."));
        QVERIFY(Engine::summary(*sched, QTimeZone::utc()).contains(
            QStringLiteral("09:05 Monday, Friday")));
    }

    void persistencePreservesStateSets0600AndSkipsInvalidEntries() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString filePath = dir.filePath(QStringLiteral("support/monitors.json"));

        QString err;
        QVERIFY(load(filePath, &err).isEmpty());
        QVERIFY(err.isEmpty());

        Engine engine;
        const auto w = engine.add(workingWatch(10), QStringLiteral("Release flow finishes"),
                                  QStringLiteral("Tell me"), true, start, &err);
        const auto s = engine.add(Trigger::fromSchedule(Schedule::daily(8, 30, {2, 4})),
                                  QStringLiteral("Digest"), QStringLiteral("Summarize"), true,
                                  start, &err, QTimeZone::utc());
        QVERIFY(w.has_value() && s.has_value());

        // Advance engine state so confirming, armed, minutesLost, saidLost, misses are non-default.
        QVERIFY(!engine.observe(w->id, Observation::window(Check::OutOfView), atMinutes(10)).has_value());
        QVERIFY(!engine.observe(w->id, Observation::window(Check::OutOfView), atMinutes(20)).has_value());
        QCOMPARE(engine.observe(w->id, Observation::window(Check::OutOfView), atMinutes(30)),
                 std::optional<News>(News::lost()));
        QVERIFY(!engine.observe(w->id, Observation::window(Check::Happened), atMinutes(40)).has_value());
        QVERIFY(!engine.finish(s->id, News::due(), Outcome::Failed).has_value());

        engine.setPaused(s->id, true, start);

        QVERIFY2(save(filePath, engine.monitors(), &err), qPrintable(err));

        struct stat st {};
        QCOMPARE(::stat(QFile::encodeName(filePath).constData(), &st), 0);
        QCOMPARE(st.st_mode & 0777, mode_t(0600));

        const QList<Monitor> reloaded = load(filePath, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(reloaded, engine.monitors());
        QVERIFY(reloaded[0].confirming);
        QVERIFY(reloaded[0].saidLost);
        QCOMPARE(reloaded[0].trigger.window.window.target.value(QStringLiteral("address")).toString(),
                 QStringLiteral("0x55aa"));
        QCOMPARE(reloaded[1].misses, 1);
        QVERIFY(reloaded[1].paused);
        QCOMPARE(reloaded[1].lastResult, Result::Failed);

        // Inject invalid entries alongside valid ones and verify valid ones survive.
        QFile raw(filePath);
        QVERIFY(raw.open(QIODevice::ReadOnly));
        QJsonArray arr = QJsonDocument::fromJson(raw.readAll()).array();
        raw.close();
        arr.prepend(QJsonValue(42));
        arr.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("bad1")},
                               {QStringLiteral("title"), QStringLiteral("Missing trigger")}});
        arr.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("bad2")},
                               {QStringLiteral("title"), QStringLiteral("Bad weekday")},
                               {QStringLiteral("next_check"), start.toString(Qt::ISODateWithMs)},
                               {QStringLiteral("trigger"),
                                QJsonObject{{QStringLiteral("kind"), QStringLiteral("schedule")},
                                            {QStringLiteral("schedule"),
                                             QJsonObject{{QStringLiteral("kind"), QStringLiteral("daily")},
                                                         {QStringLiteral("hour"), 9},
                                                         {QStringLiteral("minute"), 0},
                                                         {QStringLiteral("weekdays"), QJsonArray{9}}}}}}});
        arr.append(arr[1]); // duplicate id of first valid entry
        QVERIFY(raw.open(QIODevice::WriteOnly | QIODevice::Truncate));
        raw.write(QJsonDocument(arr).toJson());
        raw.close();

        const QList<Monitor> filtered = load(filePath, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(filtered, engine.monitors());

        // Malformed JSON reports error and returns empty.
        QVERIFY(raw.open(QIODevice::WriteOnly | QIODevice::Truncate));
        raw.write("{not json");
        raw.close();
        QVERIFY(load(filePath, &err).isEmpty());
        QVERIFY(!err.isEmpty());
    }
};

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    MonitorTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "monitor_test.moc"
