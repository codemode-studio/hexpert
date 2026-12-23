#include "actions.h"
#include "desktop.h"
#include "desktopplan.h"
#include "habits.h"
#include "localtask.h"
#include "localworkflow.h"
#include "router.h"
#include "settings.h"

#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <sys/stat.h>

namespace {
bool writeFile(const QString &path, const QByteArray &data, mode_t mode = 0644) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    if (f.write(data) != data.size())
        return false;
    f.close();
    return ::chmod(QFile::encodeName(path).constData(), mode) == 0;
}

template <typename Fn>
bool waitForCallback(Fn &&start, int timeoutMs = 4000) {
    QEventLoop loop;
    bool done = false;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(timeoutMs);
    start([&] {
        done = true;
        loop.quit();
    });
    if (!done)
        loop.exec();
    return done;
}
} // namespace

class LocalTaskTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        const auto shortcutsDir = QDir::home().filePath(QStringLiteral(".config/hexpert/shortcuts"));
        QVERIFY(QDir().mkpath(shortcutsDir));
        QCOMPARE(::chmod(QFile::encodeName(shortcutsDir).constData(), 0700), 0);

        const auto shortcutDesktop = shortcutsDir + QStringLiteral("/sample.desktop");
        const QByteArray entry =
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=Sample Shortcut\n"
            "Exec=/usr/bin/true\n";
        QVERIFY(writeFile(shortcutDesktop, entry, 0600));
    }

    void rejectsInvalidRequestsAndReportsLimitations() {
        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        Router router(settings);
        LocalTask task(actions, router);

        auto expectError = [&](const QString &request, const QJsonObject &decision, const QString &substr = {}) {
            QSignalSpy finished(&task, &LocalTask::finished);
            task.start(request, decision);
            QCOMPARE(finished.count(), 1);
            QVERIFY(!task.active());
            QVERIFY(!actions.busy());
            const auto args = finished.takeFirst();
            QCOMPARE(args.at(0).toString(), QString{});
            QVERIFY(!args.at(1).toString().isEmpty());
            QCOMPARE(args.at(2).toString(), QString{});
            if (!substr.isEmpty())
                QVERIFY2(args.at(1).toString().contains(substr, Qt::CaseInsensitive),
                         qPrintable(args.at(1).toString()));
        };

        expectError(QStringLiteral("   "), {{QStringLiteral("action"), QStringLiteral("click_control")},
                                            {QStringLiteral("target"), QStringLiteral("Save")}});
        expectError(QStringLiteral("do something"), {{QStringLiteral("action"), QStringLiteral("unknown_action")}});
        expectError(QStringLiteral("zoom in twice"), {{QStringLiteral("action"), QStringLiteral("desktop_batch")},
                                                      {QStringLiteral("appId"), QStringLiteral("viewer.desktop")},
                                                      {QStringLiteral("intent"), QStringLiteral("zoom_in")},
                                                      {QStringLiteral("argument"), QStringLiteral("2")}},
                    QStringLiteral("batch"));
        expectError(QStringLiteral("empty plan"), {{QStringLiteral("action"), QStringLiteral("plan")},
                                                   {QStringLiteral("localTask"), QJsonArray{}}});
        expectError(QStringLiteral("bad direction"), {{QStringLiteral("action"), QStringLiteral("scroll_window")},
                                                      {QStringLiteral("direction"), QStringLiteral("diagonal")}});
        expectError(QStringLiteral("missing submit"), {{QStringLiteral("action"), QStringLiteral("type_in_app")},
                                                       {QStringLiteral("text"), QStringLiteral("hello")}});
        expectError(QStringLiteral("newline submit"), {{QStringLiteral("action"), QStringLiteral("type_in_app")},
                                                       {QStringLiteral("text"), QStringLiteral("line1\nline2")},
                                                       {QStringLiteral("submit"), true}});
        expectError(QStringLiteral("bad modifier"), {
            {QStringLiteral("action"), QStringLiteral("plan")},
            {QStringLiteral("localTask"), QJsonArray{QJsonObject{
                {QStringLiteral("step"), QStringLiteral("hotkey")},
                {QStringLiteral("key"), QStringLiteral("tab")},
                {QStringLiteral("modifiers"), QJsonArray{QStringLiteral("cmd")}},
                {QStringLiteral("label"), QStringLiteral("Press cmd+Tab")},
            }}},
        }, QStringLiteral("modifier"));
        expectError(QStringLiteral("blocked combo"), {
            {QStringLiteral("action"), QStringLiteral("plan")},
            {QStringLiteral("localTask"), QJsonArray{QJsonObject{
                {QStringLiteral("step"), QStringLiteral("hotkey")},
                {QStringLiteral("key"), QStringLiteral("f4")},
                {QStringLiteral("modifiers"), QJsonArray{QStringLiteral("alt")}},
                {QStringLiteral("label"), QStringLiteral("Close")},
            }}},
        }, QStringLiteral("blocked"));
    }

    void desktopActionsRespectPolicyAndNeverHandoffOnFailure() {
        Settings settings;
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        Router router(settings);
        LocalTask task(actions, router);

        const QJsonObject planWithCloud{
            {QStringLiteral("action"), QStringLiteral("plan")},
            {QStringLiteral("localTask"), QJsonArray{
                QJsonObject{{QStringLiteral("step"), QStringLiteral("open_app")},
                            {QStringLiteral("appId"), QStringLiteral("chromium.desktop")},
                            {QStringLiteral("appName"), QStringLiteral("Chromium")}},
            }},
            {QStringLiteral("cloudTask"), QStringLiteral("summarize the open page")},
        };
        QSignalSpy finished(&task, &LocalTask::finished);
        task.start(QStringLiteral("open chromium and summarize"), planWithCloud);
        QCOMPARE(finished.count(), 1);
        QVERIFY(!task.active());
        const auto args = finished.takeFirst();
        QCOMPARE(args.at(0).toString(), QString{});
        QVERIFY(!args.at(1).toString().isEmpty());
        QCOMPARE(args.at(2).toString(), QString{});

        for (const QJsonObject &decision : {
                 QJsonObject{{QStringLiteral("action"), QStringLiteral("click_control")},
                             {QStringLiteral("target"), QStringLiteral("Save")}},
                 QJsonObject{{QStringLiteral("action"), QStringLiteral("open_in_app")},
                             {QStringLiteral("appId"), QStringLiteral("chromium.desktop")},
                             {QStringLiteral("appName"), QStringLiteral("Chromium")},
                             {QStringLiteral("target"), QStringLiteral("Bookmarks")}},
                 QJsonObject{{QStringLiteral("action"), QStringLiteral("scroll_window")},
                             {QStringLiteral("direction"), QStringLiteral("down")}},
                 QJsonObject{{QStringLiteral("action"), QStringLiteral("type_in_app")},
                             {QStringLiteral("text"), QStringLiteral("hello")},
                             {QStringLiteral("submit"), false}},
                 QJsonObject{{QStringLiteral("action"), QStringLiteral("desktop_batch")},
                             {QStringLiteral("appId"), QStringLiteral("org.gnome.TextEditor.desktop")},
                             {QStringLiteral("intent"), QStringLiteral("document")},
                             {QStringLiteral("argument"), QStringLiteral("Hello")},
                             {QStringLiteral("source"), QStringLiteral("systemone")},
                             {QStringLiteral("confidence"), 0.95}},
             }) {
            task.start(QStringLiteral("desktop request"), decision);
            QCOMPARE(finished.count(), 1);
            const auto res = finished.takeFirst();
            QCOMPARE(res.at(0).toString(), QString{});
            QVERIFY(!res.at(1).toString().isEmpty());
            QCOMPARE(res.at(2).toString(), QString{});
        }
    }

    void integrationSourceAndArgumentValidation() {
        Settings settings;
        QVERIFY(settings.save({{QStringLiteral("macIntegrations"), QJsonObject{
            {QStringLiteral("shortcuts"), true},
            {QStringLiteral("messages"), false},
            {QStringLiteral("contacts"), false},
        }}}));
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        Router router(settings);
        LocalTask task(actions, router);

        QSignalSpy finished(&task, &LocalTask::finished);

        // Model-originated (systemone) shortcut execution and messaging must be refused.
        for (const QJsonObject &decision : {
                 QJsonObject{{QStringLiteral("action"), QStringLiteral("integration")},
                             {QStringLiteral("tool"), QStringLiteral("run_shortcut")},
                             {QStringLiteral("target"), QStringLiteral("Sample Shortcut")},
                             {QStringLiteral("source"), QStringLiteral("systemone")}},
                 QJsonObject{{QStringLiteral("action"), QStringLiteral("integration")},
                             {QStringLiteral("tool"), QStringLiteral("send_message")},
                             {QStringLiteral("target"), QStringLiteral("+15551234567")},
                             {QStringLiteral("text"), QStringLiteral("hello")},
                             {QStringLiteral("source"), QStringLiteral("systemone")}},
                 QJsonObject{{QStringLiteral("action"), QStringLiteral("integration")},
                             {QStringLiteral("tool"), QStringLiteral("find_files")},
                             {QStringLiteral("target"), QStringLiteral("-rf")},
                             {QStringLiteral("source"), QStringLiteral("rules")}},
                 QJsonObject{{QStringLiteral("action"), QStringLiteral("integration")},
                             {QStringLiteral("tool"), QStringLiteral("draft_message")},
                             {QStringLiteral("target"), QStringLiteral("+15551234567")},
                             {QStringLiteral("text"), QStringLiteral("   ")},
                             {QStringLiteral("source"), QStringLiteral("rules")}},
                 QJsonObject{{QStringLiteral("action"), QStringLiteral("integration")},
                             {QStringLiteral("tool"), QStringLiteral("send_message")},
                             {QStringLiteral("target"), QStringLiteral("Alex")},
                             {QStringLiteral("text"), QStringLiteral("Hi")},
                             {QStringLiteral("source"), QStringLiteral("rules")}},
             }) {
            task.start(QStringLiteral("integration test"), decision);
            QCOMPARE(finished.count(), 1);
            QVERIFY(!task.active());
            QVERIFY(!actions.pending());
            const auto args = finished.takeFirst();
            QCOMPARE(args.at(0).toString(), QString{});
            QVERIFY(!args.at(1).toString().isEmpty());
            QCOMPARE(args.at(2).toString(), QString{});
        }
    }

    void shortcutApprovalDeclineCancelAndRestartSafety() {
        Settings settings;
        QVERIFY(settings.save({{QStringLiteral("macIntegrations"), QJsonObject{
            {QStringLiteral("shortcuts"), true},
        }}}));
        Desktop desktop(settings);
        Habits habits(settings);
        Actions actions(settings, desktop, habits);
        Router router(settings);
        LocalTask task(actions, router);

        const QJsonObject runShortcut{
            {QStringLiteral("action"), QStringLiteral("integration")},
            {QStringLiteral("tool"), QStringLiteral("run_shortcut")},
            {QStringLiteral("target"), QStringLiteral("Sample Shortcut")},
            {QStringLiteral("source"), QStringLiteral("rules")},
        };

        // 1. User declines approval -> emits once with error, no handoff.
        QSignalSpy finished(&task, &LocalTask::finished);
        task.start(QStringLiteral("run Sample Shortcut"), runShortcut);
        QVERIFY(task.active());
        QVERIFY(actions.pending());
        QVERIFY(actions.detail().contains(QStringLiteral("Sample Shortcut")));
        actions.decline();
        QCOMPARE(finished.count(), 1);
        QVERIFY(!task.active());
        QVERIFY(!actions.busy());
        const auto declined = finished.takeFirst();
        QCOMPARE(declined.at(0).toString(), QString{});
        QVERIFY(declined.at(1).toString().contains(QStringLiteral("declined"), Qt::CaseInsensitive));
        QCOMPARE(declined.at(2).toString(), QString{});

        // 2. Cancel while approval is pending -> emits zero finished signals and clears Actions.
        task.start(QStringLiteral("run Sample Shortcut"), runShortcut);
        QVERIFY(task.active());
        QVERIFY(actions.pending());
        task.cancel();
        QVERIFY(!task.active());
        QVERIFY(!actions.pending());
        QVERIFY(!actions.busy());
        QCOMPARE(finished.count(), 0);

        QVERIFY(settings.save({{"privateMode", true}}));
        task.start("run Sample Shortcut", runShortcut);
        QVERIFY(actions.pending());
        QVERIFY(actions.detail().isEmpty());
        actions.approve();
        QVERIFY(actions.pending());
        actions.review();
        QVERIFY(actions.detail().contains("Sample Shortcut"));
        task.cancel();

        actions.begin(QStringLiteral("provider turn"));
        QJsonObject askReply;
        actions.run("ask_user", {{"question", "Continue?"}, {"choices", QJsonArray{"Yes"}}},
                    [&](const QJsonObject &r) { askReply = r; });
        QVERIFY(actions.pending());
        QVERIFY(actions.question().isEmpty());
        QVERIFY(actions.choices().isEmpty());
        actions.review();
        QCOMPARE(actions.question(), "Continue?");
        QCOMPARE(actions.choices(), QStringList{"Yes"});
        task.cancel();
        QVERIFY(actions.pending());
        QVERIFY(askReply.isEmpty());
        actions.cancel();
        QVERIFY(settings.save({{"privateMode", false}}));

        // 4. Starting a new turn while active cancels the old one silently and emits once for the new turn.
        task.start(QStringLiteral("run Sample Shortcut"), runShortcut);
        QVERIFY(task.active());
        QVERIFY(actions.pending());
        task.start(QStringLiteral("bad action"), {{QStringLiteral("action"), QStringLiteral("unsupported")}});
        QCOMPARE(finished.count(), 1);
        QVERIFY(!task.active());
        QVERIFY(!actions.pending());
        QVERIFY(finished.takeFirst().at(1).toString().contains(QStringLiteral("supported"), Qt::CaseInsensitive));
    }

    void routerWorkflowChannelIsIsolatedFromDecideAndPick() {
        Settings settings;
        Router router(settings);

        QJsonObject workflowReply;
        QJsonObject decideReply;
        QJsonObject pickReply;
        int completed = 0;

        QVERIFY(waitForCallback([&](std::function<void()> done) {
            auto bump = [&, done = std::move(done)]() {
                if (++completed == 3)
                    done();
            };
            router.workflow({
                {QStringLiteral("workflowId"), QStringLiteral("iso-1")},
                {QStringLiteral("event"), QStringLiteral("start")},
                {QStringLiteral("mode"), QStringLiteral("autonomous")},
                {QStringLiteral("steps"), QJsonArray{QJsonObject{{QStringLiteral("action"), QStringLiteral("click")},
                                                                 {QStringLiteral("query"), QStringLiteral("Save")}}}},
                {QStringLiteral("handoff"), false},
            }, [&workflowReply, bump](QJsonObject r) {
                workflowReply = std::move(r);
                bump();
            });
            router.decide({
                {QStringLiteral("text"), QStringLiteral("stop recording")},
                {QStringLiteral("recordingActive"), true},
                {QStringLiteral("meetingsEnabled"), true},
            }, [&decideReply, bump](QJsonObject r) {
                decideReply = std::move(r);
                bump();
            });
            router.pickControl(QStringLiteral("Save"), QJsonArray{
                QJsonObject{{QStringLiteral("index"), 0}, {QStringLiteral("label"), QStringLiteral("Cancel")}, {QStringLiteral("role"), QStringLiteral("AXButton")}},
                QJsonObject{{QStringLiteral("index"), 1}, {QStringLiteral("label"), QStringLiteral("Save")}, {QStringLiteral("role"), QStringLiteral("AXButton")}},
            }, [&pickReply, bump](QJsonObject r) {
                pickReply = std::move(r);
                bump();
            });
        }));

        QCOMPARE(workflowReply.value(QStringLiteral("directive")).toString(), QStringLiteral("prepare"));
        QCOMPARE(workflowReply.value(QStringLiteral("index")).toInt(-1), 0);
        QCOMPARE(decideReply.value(QStringLiteral("action")).toString(), QStringLiteral("stop_recording"));
        QCOMPARE(pickReply.value(QStringLiteral("elementIndex")).toInt(-1), 1);

        // Cancelling decide/pick must NOT cancel an in-flight workflow request.
        QJsonObject cancelReply;
        QVERIFY(waitForCallback([&](std::function<void()> done) {
            router.workflow({
                {QStringLiteral("workflowId"), QStringLiteral("iso-1")},
                {QStringLiteral("index"), 0},
                {QStringLiteral("event"), QStringLiteral("cancel")},
            }, [&cancelReply, done = std::move(done)](QJsonObject r) {
                cancelReply = std::move(r);
                done();
            });
            router.cancel();
            router.cancelPick();
        }));
        QCOMPARE(cancelReply.value(QStringLiteral("directive")).toString(), QStringLiteral("stop"));
    }

    void batchAppsPublicApiAdvertisesOnlyVerifiedSupportedRoles() {
        const QJsonArray input{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("org.gnome.TextEditor.desktop")}, {QStringLiteral("name"), QStringLiteral("Text Editor")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("org.gnome.TextEditor.desktop")}, {QStringLiteral("name"), QStringLiteral("Duplicate")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("org.gnome.gedit.desktop")}, {QStringLiteral("name"), QStringLiteral("gedit")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("org.kde.kate.desktop")}, {QStringLiteral("name"), QStringLiteral("Kate")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("alacritty.desktop")}, {QStringLiteral("name"), QStringLiteral("Alacritty")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("bitwarden.desktop")}, {QStringLiteral("name"), QStringLiteral("Bitwarden")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("unknown.desktop")}, {QStringLiteral("name"), QStringLiteral("Unknown")}},
            QJsonObject{{"id", "omacalc.desktop"}, {"name", "Calculator"}},
        };
        const QJsonArray caps = LocalTask::batchApps(input);
        QCOMPARE(caps.size(), 3);
        QCOMPARE(caps.at(2).toObject().value("role"), QJsonValue("calculator"));
        QCOMPARE(caps.at(0).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("org.gnome.TextEditor.desktop"));
        QCOMPARE(caps.at(0).toObject().value(QStringLiteral("role")).toString(), QStringLiteral("editor"));
        QCOMPARE(caps.at(1).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("org.gnome.gedit.desktop"));
        QCOMPARE(caps.at(1).toObject().value(QStringLiteral("role")).toString(), QStringLiteral("editor"));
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
    LocalTaskTest tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "localtask_test.moc"
