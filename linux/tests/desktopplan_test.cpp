#include "desktopplan.h"
#include "localtask.h"
#include "localworkflow.h"
#include "router.h"
#include "settings.h"

#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

namespace {

using Directive = LocalWorkflow::Directive;

Directive runWorkflowCall(const std::function<void(LocalWorkflow::Callback)> &invoke) {
    QEventLoop loop;
    Directive result = Directive::None;
    bool done = false;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(4000);
    invoke([&](Directive d) {
        result = d;
        done = true;
        loop.quit();
    });
    if (!done)
        loop.exec();
    return done ? result : Directive::None;
}

QJsonObject makeTarget(const QString &winId, const QString &desktopId, qint64 pid,
                       const QString &title, const QString &cls = {}) {
    return {
        {QStringLiteral("window_id"), winId},
        {QStringLiteral("desktopId"), desktopId},
        {QStringLiteral("class"), cls.isEmpty() ? desktopId : cls},
        {QStringLiteral("app"), cls.isEmpty() ? desktopId : cls},
        {QStringLiteral("address"), QStringLiteral("0x100") + winId},
        {QStringLiteral("pid"), pid},
        {QStringLiteral("start_time"), qint64(9999)},
        {QStringLiteral("executable"), QStringLiteral("/usr/bin/app")},
        {QStringLiteral("title"), title},
        {QStringLiteral("active"), true},
    };
}

} // namespace

class DesktopPlanTest : public QObject {
    Q_OBJECT

private slots:
    void parsesValidEditorBatchesAndRejectsUnsafeOrUnsupported() {
        const auto textEditor = DesktopPlan::parse({
            {QStringLiteral("appId"), QStringLiteral("org.gnome.TextEditor.desktop")},
            {QStringLiteral("intent"), QStringLiteral("document")},
            {QStringLiteral("argument"), QStringLiteral("Launch team notes")},
        });
        QVERIFY(textEditor.has_value());
        QCOMPARE(textEditor->appId, QStringLiteral("org.gnome.TextEditor.desktop"));
        QCOMPARE(textEditor->steps.size(), 4);
        QCOMPARE(textEditor->steps.at(0).action, QStringLiteral("open"));
        QCOMPARE(textEditor->steps.at(1).action, QStringLiteral("new_window"));
        QCOMPARE(textEditor->steps.at(1).modifiers, (QStringList{QStringLiteral("ctrl"), QStringLiteral("shift")}));
        QCOMPARE(textEditor->steps.at(1).key, QStringLiteral("n"));
        QCOMPARE(textEditor->steps.at(2).action, QStringLiteral("type"));
        QCOMPARE(textEditor->steps.at(2).text, QStringLiteral("Launch team notes"));
        QCOMPARE(textEditor->steps.at(3).action, QStringLiteral("verify"));
        QCOMPARE(textEditor->steps.at(3).text, QStringLiteral("Launch team notes"));

        const auto gedit = DesktopPlan::parse({
            {QStringLiteral("appId"), QStringLiteral("org.gnome.gedit.desktop")},
            {QStringLiteral("intent"), QStringLiteral("document")},
            {QStringLiteral("argument"), QStringLiteral("Hello")},
        });
        QVERIFY(gedit.has_value());
        QCOMPARE(gedit->steps.at(1).modifiers, (QStringList{QStringLiteral("ctrl")}));

        // Reject invalid/unsafe/unsupported plans.
        QVERIFY(!DesktopPlan::parse({
            {QStringLiteral("appId"), QStringLiteral("org.gnome.TextEditor.desktop")},
            {QStringLiteral("intent"), QStringLiteral("document")},
            {QStringLiteral("argument"), QStringLiteral("  leading space")},
        }).has_value());
        QVERIFY(!DesktopPlan::parse({
            {QStringLiteral("appId"), QStringLiteral("org.gnome.TextEditor.desktop")},
            {QStringLiteral("intent"), QStringLiteral("document")},
            {QStringLiteral("argument"), QStringLiteral("line1\nline2")},
        }).has_value());
        QVERIFY(!DesktopPlan::parse({
            {QStringLiteral("appId"), QStringLiteral("org.gnome.TextEditor.desktop")},
            {QStringLiteral("intent"), QStringLiteral("document")},
            {QStringLiteral("argument"), QString(901, QLatin1Char('a'))},
        }).has_value());
        QVERIFY(!DesktopPlan::parse({
            {QStringLiteral("appId"), QStringLiteral("org.gnome.TextEditor.desktop")},
            {QStringLiteral("intent"), QStringLiteral("document")},
            {QStringLiteral("argument"), QStringLiteral("Hello")},
            {QStringLiteral("destination"), QStringLiteral("org.gnome.gedit.desktop")},
        }).has_value());
        QVERIFY(!DesktopPlan::parse({
            {QStringLiteral("appId"), QStringLiteral("org.gnome.TextEditor.desktop")},
            {QStringLiteral("intent"), QStringLiteral("zoom_in")},
            {QStringLiteral("argument"), QStringLiteral("2")},
        }).has_value());
        const auto zoom = DesktopPlan::parse({{"appId", "chromium.desktop"}, {"intent", "zoom_in"}, {"argument", "2"}});
        QVERIFY(zoom);
        QCOMPARE(zoom->steps.size(), 3);
        QCOMPARE(zoom->steps.last().key, "=");
        QCOMPARE(zoom->steps.last().modifiers, QStringList{"ctrl"});
        const auto calc = DesktopPlan::parse({{"appId", "omacalc.desktop"}, {"intent", "calculate"}, {"argument", "3+5"}});
        QVERIFY(calc);
        QCOMPARE(calc->steps.last().action, "verify");
        QCOMPARE(calc->steps.last().text, "8");
        QVERIFY(!DesktopPlan::parse({{"appId", "omacalc.desktop"}, {"intent", "calculate"}, {"argument", "5/0"}}));
        QVERIFY(!DesktopPlan::parse({{"appId", "chromium.desktop"}, {"intent", "zoom_in"}, {"argument", "6"}}));
        QVERIFY(!DesktopPlan::parse({
            {QStringLiteral("appId"), QStringLiteral("org.kde.kate.desktop")},
            {QStringLiteral("intent"), QStringLiteral("document")},
            {QStringLiteral("argument"), QStringLiteral("Hello")},
        }).has_value());
    }

    void workflowStateMachineSupervisedApprovalAndStaleBinding() {
        Settings settings;
        Router router(settings);
        LocalWorkflow wf(router);

        const auto win = makeTarget(QStringLiteral("w-abc"), QStringLiteral("org.example.Chat.desktop"), 420, QStringLiteral("Connor - Chat"));
        const QJsonObject ctrl{{QStringLiteral("id"), QStringLiteral("btn-1")}, {QStringLiteral("role"), QStringLiteral("push button")}};
        const QJsonArray steps{
            QJsonObject{{QStringLiteral("action"), QStringLiteral("click")}, {QStringLiteral("query"), QStringLiteral("Send")}},
        };

        // 1. Supervised click -> approve -> approved -> execute -> confirm (title may change) -> complete.
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.start(steps, QStringLiteral("supervised"), false, std::move(cb)); }),
                 Directive::Prepare);
        QCOMPARE(wf.next(), std::optional<int>(0));
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observe(win, ctrl, false, false, true, std::move(cb)); }),
                 Directive::Approve);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.approved(win, ctrl, false, false, true, std::move(cb)); }),
                 Directive::Execute);
        const auto winRenamed = makeTarget(QStringLiteral("w-abc"), QStringLiteral("org.example.Chat.desktop"), 420, QStringLiteral("Connor (Sent) - Chat"));
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.confirm(winRenamed, false, true, std::move(cb)); }),
                 Directive::Complete);
        QVERIFY(wf.finished());
        QVERIFY(!wf.handoff());

        // 2. Supervised click where window title changes before approval completes -> stale!
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.start(steps, QStringLiteral("supervised"), false, std::move(cb)); }),
                 Directive::Prepare);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observe(win, ctrl, false, false, true, std::move(cb)); }),
                 Directive::Approve);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.approved(winRenamed, ctrl, false, false, true, std::move(cb)); }),
                 Directive::Stale);
        QVERIFY(!wf.active());

        // 3. Supervised click declined -> deny stops workflow cleanly.
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.start(steps, QStringLiteral("supervised"), false, std::move(cb)); }),
                 Directive::Prepare);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observe(win, ctrl, false, false, true, std::move(cb)); }),
                 Directive::Approve);
        wf.deny();
        QVERIFY(!wf.active());
        QCOMPARE(wf.directive(), Directive::Stop);
    }

    void workflowSendPreflightReadbackReceiptAndSensitiveApproval() {
        Settings settings;
        Router router(settings);
        LocalWorkflow wf(router);

        const auto chatWin = makeTarget(QStringLiteral("w-chat"), QStringLiteral("org.example.Chat.desktop"), 500, QStringLiteral("Connor - Chat"));
        const QJsonObject editor{{QStringLiteral("id"), QStringLiteral("ed-1")}, {QStringLiteral("role"), QStringLiteral("text")}};
        const QJsonArray sendStep{
            QJsonObject{{QStringLiteral("action"), QStringLiteral("type")},
                        {QStringLiteral("text"), QStringLiteral("Meet at 10?")},
                        {QStringLiteral("submit"), true}},
        };

        // 1. Blocked if editor not empty or destination not verified.
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.start(sendStep, QStringLiteral("autonomous"), false, std::move(cb)); }),
                 Directive::Prepare);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observe(chatWin, editor, false, true, true, std::move(cb)); }),
                 Directive::Blocked);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.start(sendStep, QStringLiteral("autonomous"), false, std::move(cb)); }),
                 Directive::Prepare);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observe(chatWin, editor, true, false, true, std::move(cb)); }),
                 Directive::Blocked);

        // 2. Wrong draft text or lost focus on readback -> verify (never submit!).
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.start(sendStep, QStringLiteral("autonomous"), false, std::move(cb)); }),
                 Directive::Prepare);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observe(chatWin, editor, true, true, true, std::move(cb)); }),
                 Directive::Execute);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.readback(QStringLiteral("Meet at 11?"), true, true, std::move(cb)); }),
                 Directive::Verify);
        QVERIFY(!wf.active());

        // 3. Full verified send with handoff: observe -> execute -> readback -> submit -> receipt -> handoff.
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.start(sendStep, QStringLiteral("autonomous"), true, std::move(cb)); }),
                 Directive::Prepare);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observe(chatWin, editor, true, true, true, std::move(cb)); }),
                 Directive::Execute);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.readback(QStringLiteral("Meet at 10?"), true, true, std::move(cb)); }),
                 Directive::Submit);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.confirm(chatWin, true, true, std::move(cb)); }),
                 Directive::Handoff);
        QVERIFY(wf.finished());
        QVERIFY(wf.handoff());

        // 4. System Settings send in autonomous mode MUST still require approval (sensitive: true)!
        const auto settingsWin = makeTarget(QStringLiteral("w-sys"), QStringLiteral("org.gnome.Settings.desktop"), 600,
                                            QStringLiteral("Settings"), QStringLiteral("gnome-control-center"));
        QVERIFY(LocalWorkflow::isSensitiveWindow(settingsWin));
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.start(sendStep, QStringLiteral("autonomous"), false, std::move(cb)); }),
                 Directive::Prepare);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observe(settingsWin, editor, true, true, true, std::move(cb)); }),
                 Directive::Approve);
        wf.end(true);
    }

    void workflowNewWindowBatchSequenceEndToEnd() {
        Settings settings;
        Router router(settings);
        LocalWorkflow wf(router);

        const QJsonArray steps{
            QJsonObject{{QStringLiteral("action"), QStringLiteral("open")}, {QStringLiteral("app"), QStringLiteral("org.gnome.TextEditor.desktop")}},
            QJsonObject{{QStringLiteral("action"), QStringLiteral("key")}, {QStringLiteral("key"), QStringLiteral("n")},
                        {QStringLiteral("modifiers"), QJsonArray{QStringLiteral("cmd")}}},
            QJsonObject{{QStringLiteral("action"), QStringLiteral("type")}, {QStringLiteral("text"), QStringLiteral("Hello")}, {QStringLiteral("submit"), false}},
            QJsonObject{{QStringLiteral("action"), QStringLiteral("verify")}, {QStringLiteral("text"), QStringLiteral("Hello")}},
        };

        const auto win1 = makeTarget(QStringLiteral("hash-win-1"), QStringLiteral("org.gnome.TextEditor.desktop"), 777, QStringLiteral("Old.txt"));
        const auto win2 = makeTarget(QStringLiteral("hash-win-2"), QStringLiteral("org.gnome.TextEditor.desktop"), 777, QStringLiteral("Untitled Document 1"));
        const auto win2Dirty = makeTarget(QStringLiteral("hash-win-2"), QStringLiteral("org.gnome.TextEditor.desktop"), 777, QStringLiteral("*Untitled Document 1"));
        const QJsonObject editor{{QStringLiteral("id"), QStringLiteral("doc-1")}, {QStringLiteral("role"), QStringLiteral("text")}};

        // Verify NewWindow rejects confirming the SAME window_id!
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.start(steps, QStringLiteral("autonomous"), false, std::move(cb)); }), Directive::Prepare);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observeOpen(QStringLiteral("org.gnome.TextEditor.desktop"), true, std::move(cb)); }), Directive::Execute);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.confirm(win1, false, true, std::move(cb)); }), Directive::Prepare);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observe(win1, steps.at(1), false, false, true, std::move(cb)); }), Directive::Execute);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.confirm(win1, false, true, std::move(cb)); }), Directive::Verify);

        // Now full valid sequence: open -> new window (distinct numeric id) -> type (dirty title) -> verify -> complete.
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.start(steps, QStringLiteral("autonomous"), false, std::move(cb)); }), Directive::Prepare);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observeOpen(QStringLiteral("org.gnome.TextEditor.desktop"), true, std::move(cb)); }), Directive::Execute);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.confirm(win1, false, true, std::move(cb)); }), Directive::Prepare);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observe(win1, steps.at(1), false, false, true, std::move(cb)); }), Directive::Execute);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.confirm(win2, false, true, std::move(cb)); }), Directive::Prepare);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observe(win2, editor, true, false, true, std::move(cb)); }), Directive::Execute);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.confirm(win2Dirty, false, true, std::move(cb)); }), Directive::Prepare);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.observe(win2Dirty, steps.at(3), false, false, true, std::move(cb)); }), Directive::Execute);
        QCOMPARE(runWorkflowCall([&](auto cb) { wf.confirm(win2Dirty, false, true, std::move(cb)); }), Directive::Complete);
        QVERIFY(wf.finished());
    }

    void destinationAndSubmissionReceiptVerificationHelpers() {
        const QJsonObject editor{
            {QStringLiteral("id"), QStringLiteral("c1")},
            {QStringLiteral("name"), QStringLiteral("Message #connor")},
            {QStringLiteral("role"), QStringLiteral("text")},
            {QStringLiteral("editable"), true},
            {QStringLiteral("empty"), true},
            {QStringLiteral("value"), QStringLiteral("")},
        };
        const QJsonObject emptyRead{{QStringLiteral("controls"), QJsonArray{editor}}};

        // Exact word-boundary match on destination; rejects substring collisions ("alex" != "alexander").
        QVERIFY(LocalWorkflow::showsDestination(QStringLiteral("connor"), QStringLiteral("Slack"), emptyRead, editor));
        QVERIFY(LocalWorkflow::showsDestination(QStringLiteral("Project Alpha"), QStringLiteral("Project Alpha — Chat"), emptyRead, {}));
        QVERIFY(!LocalWorkflow::showsDestination(QStringLiteral("alex"), QStringLiteral("Alexander — Chat"), emptyRead, {}));
        QVERIFY(!LocalWorkflow::showsDestination(QStringLiteral("connor"), QStringLiteral("General — Chat"), {}, {}));

        // Submission receipt: requires non-truncated, cleared editor, destination visible, and text persisted.
        const QJsonObject beforeEditor{
            {QStringLiteral("id"), QStringLiteral("c1")},
            {QStringLiteral("name"), QStringLiteral("Message #connor")},
            {QStringLiteral("role"), QStringLiteral("text")},
            {QStringLiteral("editable"), true},
            {QStringLiteral("empty"), false},
            {QStringLiteral("value"), QStringLiteral("Meet at 10?")},
        };
        const QJsonObject beforeRead{
            {QStringLiteral("truncated"), false},
            {QStringLiteral("controls"), QJsonArray{beforeEditor}},
            {QStringLiteral("text"), QStringLiteral("Connor\nMeet at 10?")},
        };
        const QJsonObject afterSubmitted{
            {QStringLiteral("truncated"), false},
            {QStringLiteral("controls"), QJsonArray{editor}},
            {QStringLiteral("text"), QStringLiteral("Connor\nYou: Meet at 10?")},
        };
        const QJsonObject afterDeletedWithoutSending{
            {QStringLiteral("truncated"), false},
            {QStringLiteral("controls"), QJsonArray{editor}},
            {QStringLiteral("text"), QStringLiteral("Connor")},
        };
        const QJsonObject afterTruncated{
            {QStringLiteral("truncated"), true},
            {QStringLiteral("controls"), QJsonArray{editor}},
            {QStringLiteral("text"), QStringLiteral("Connor\nYou: Meet at 10?")},
        };

        QVERIFY(LocalWorkflow::showsSubmission(
            QStringLiteral("Meet at 10?"), QStringLiteral("c1"), QStringLiteral("Message #connor"),
            QStringLiteral("text"), QStringLiteral("connor"), QStringLiteral("Connor — Slack"),
            beforeRead, afterSubmitted));
        QVERIFY(!LocalWorkflow::showsSubmission(
            QStringLiteral("Meet at 10?"), QStringLiteral("c1"), QStringLiteral("Message #connor"),
            QStringLiteral("text"), QStringLiteral("connor"), QStringLiteral("Connor — Slack"),
            beforeRead, afterDeletedWithoutSending));
        QVERIFY(!LocalWorkflow::showsSubmission(
            QStringLiteral("Meet at 10?"), QStringLiteral("c1"), QStringLiteral("Message #connor"),
            QStringLiteral("text"), QStringLiteral("connor"), QStringLiteral("Connor — Slack"),
            beforeRead, afterTruncated));
        QVERIFY(!LocalWorkflow::showsSubmission(
            QStringLiteral("Meet at 10?"), QStringLiteral("c1"), QStringLiteral("Message #connor"),
            QStringLiteral("text"), QStringLiteral("mia"), QStringLiteral("Connor — Slack"),
            beforeRead, afterSubmitted));

        // Expected output helper for verify step.
        const QJsonObject typedRead{
            {QStringLiteral("controls"), QJsonArray{QJsonObject{
                {QStringLiteral("id"), QStringLiteral("doc1")},
                {QStringLiteral("visible"), true},
                {QStringLiteral("value"), QStringLiteral("Launch team\n")},
            }}},
            {QStringLiteral("text"), QStringLiteral("Launch team")},
        };
        QVERIFY(LocalWorkflow::hasExpectedOutput(typedRead, QStringLiteral("Launch team"), QStringLiteral("doc1")));
        QVERIFY(!LocalWorkflow::hasExpectedOutput(typedRead, QStringLiteral("Other"), QStringLiteral("doc1")));
        QVERIFY(LocalWorkflow::hasExpectedOutput(typedRead, QStringLiteral("Launch team")));
    }
};

int main(int argc, char **argv) {
    QTemporaryDir home;
    if (!home.isValid())
        return 1;
    qputenv("HOME", home.path().toUtf8());
    qputenv("XDG_CONFIG_HOME", home.filePath(QStringLiteral(".config")).toUtf8());
    qputenv("XDG_DATA_HOME", home.filePath(QStringLiteral(".local/share")).toUtf8());
    qputenv("XDG_DATA_DIRS", home.filePath(QStringLiteral(".local/share")).toUtf8());
    qputenv("XDG_CACHE_HOME", home.filePath(QStringLiteral(".cache")).toUtf8());
    qputenv("XDG_RUNTIME_DIR", home.filePath(QStringLiteral("run")).toUtf8());
    QDir().mkpath(home.filePath(QStringLiteral("run")));
    qunsetenv("HYPRLAND_INSTANCE_SIGNATURE");
    qunsetenv("QT_QPA_PLATFORMTHEME");
    qputenv("GIO_USE_VFS", "local");
    qunsetenv("DBUS_SESSION_BUS_ADDRESS");
    QApplication app(argc, argv);
    DesktopPlanTest tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "desktopplan_test.moc"
