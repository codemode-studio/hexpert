#include "helperprocess.h"
#include "windowdriver.h"
#include "windowgesture.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

#include <sys/stat.h>
#include <unistd.h>

namespace {

struct ScopedEnv {
    struct Saved {
        QByteArray key;
        bool hadValue = false;
        QByteArray value;
    };
    QList<Saved> saved;

    void set(const char *key, const QByteArray &value) {
        remember(key);
        qputenv(key, value);
    }

    void unset(const char *key) {
        remember(key);
        qunsetenv(key);
    }

    void remember(const char *key) {
        const QByteArray k(key);
        for (const auto &s : saved) {
            if (s.key == k)
                return;
        }
        const bool exists = qEnvironmentVariableIsSet(key);
        saved.append({k, exists, exists ? qgetenv(key) : QByteArray{}});
    }

    ~ScopedEnv() {
        for (int i = saved.size() - 1; i >= 0; --i) {
            if (saved[i].hadValue)
                qputenv(saved[i].key.constData(), saved[i].value);
            else
                qunsetenv(saved[i].key.constData());
        }
    }
};

bool writeFile(const QString &path, const QByteArray &data, mode_t mode = 0644) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    if (f.write(data) != data.size())
        return false;
    f.close();
    return ::chmod(QFile::encodeName(path).constData(), mode) == 0;
}

QString sampleStamp() {
    return QStringLiteral("16x16:AA==");
}

} // namespace

class WindowGestureTest : public QObject {
    Q_OBJECT

    ScopedEnv m_baseEnv;

private:
    static QJsonObject sampleWindow(
        qint64 pid,
        const QString &cls = QStringLiteral("org.example.Canvas"),
        const QString &title = QStringLiteral("Drawing Board"),
        const QString &exe = QStringLiteral("/usr/bin/true"),
        qint64 startTime = 123456,
        const QString &stableId = QStringLiteral("18000002")) {
        QJsonObject obj{
            {"address", QStringLiteral("0x55a605f68c30")},
            {"pid", pid},
            {"class", cls},
            {"initialClass", cls},
            {"title", title},
            {"initialTitle", title},
            {"mapped", true},
            {"hidden", false},
            {"visible", true},
            {"xwayland", false},
            {"acceptsInput", true},
            {"at", QJsonArray{100, 120}},
            {"size", QJsonArray{640, 480}},
            {"executable", exe},
            {"start_time", startTime},
        };
        if (!stableId.isEmpty())
            obj.insert(QStringLiteral("stableId"), stableId);
        return obj;
    }

private slots:
    void initTestCase() {
        m_baseEnv.unset("HYPRLAND_INSTANCE_SIGNATURE");
        m_baseEnv.unset("WAYLAND_DISPLAY");
    }


    void planClickAndHoverScalingAndBounds() {
        WindowGesture::Plan out;
        QString err;

        // 1x scale identity mapping.
        const WindowGesture::Geometry g1x{100, 50, 640, 480, 640, 480};
        QVERIFY(WindowGesture::plan(QStringLiteral("computer_click_point"),
                                    {{"x", 0}, {"y", 0}}, g1x, out, &err));
        QCOMPARE(out.operation, QStringLiteral("click"));
        QCOMPARE(out.count, 1);
        QCOMPARE(out.points, QVector<QPoint>({QPoint(0, 0)}));

        QVERIFY(WindowGesture::plan(QStringLiteral("computer_click_point"),
                                    {{"x", 639}, {"y", 479}, {"count", 3}, {"_screenshot", sampleStamp()}},
                                    g1x, out, &err));
        QCOMPARE(out.count, 3);
        QCOMPARE(out.points, QVector<QPoint>({QPoint(639, 479)}));

        // 2x HiDPI scaling.
        const WindowGesture::Geometry g2x{0, 0, 640, 480, 1280, 960};
        QVERIFY(WindowGesture::plan(QStringLiteral("computer_click_point"), {{"x", 0}, {"y", 1}}, g2x, out, &err));
        QCOMPARE(out.points, QVector<QPoint>({QPoint(0, 0)}));
        QVERIFY(WindowGesture::plan(QStringLiteral("computer_click_point"), {{"x", 2}, {"y", 3}}, g2x, out, &err));
        QCOMPARE(out.points, QVector<QPoint>({QPoint(1, 1)}));
        QVERIFY(WindowGesture::plan(QStringLiteral("computer_click_point"), {{"x", 1279}, {"y", 959}}, g2x, out, &err));
        QCOMPARE(out.points, QVector<QPoint>({QPoint(639, 479)}));

        // 1.5x fractional scaling.
        const WindowGesture::Geometry g15x{0, 0, 640, 480, 960, 720};
        int prevX = -1;
        for (int sx : {0, 1, 2, 3, 479, 480, 958, 959}) {
            QVERIFY(WindowGesture::plan(QStringLiteral("computer_hover"), {{"x", sx}, {"y", 719}}, g15x, out, &err));
            QCOMPARE(out.operation, QStringLiteral("hover"));
            QCOMPARE(out.count, 1);
            QCOMPARE(out.points.size(), 1);
            QVERIFY(out.points[0].x() >= prevX && out.points[0].x() < g15x.winW);
            QCOMPARE(out.points[0].y(), 479);
            prevX = out.points[0].x();
        }
        QCOMPARE(prevX, 639);

        // Downscaled encoded screenshot (0.5x of logical size).
        const WindowGesture::Geometry gDown{0, 0, 1600, 1200, 800, 600};
        QVERIFY(WindowGesture::plan(QStringLiteral("computer_hover"), {{"x", 0}, {"y", 0}}, gDown, out, &err));
        QCOMPARE(out.points, QVector<QPoint>({QPoint(1, 1)}));
        QVERIFY(WindowGesture::plan(QStringLiteral("computer_hover"), {{"x", 799}, {"y", 599}}, gDown, out, &err));
        QCOMPARE(out.points, QVector<QPoint>({QPoint(1599, 1199)}));

        // Reject out-of-bounds (no clipping), non-integers, bad counts, and unexpected keys.
        const QList<QPair<QString, QJsonObject>> badCases = {
            {QStringLiteral("computer_click_point"), {{"x", -1}, {"y", 0}}},
            {QStringLiteral("computer_click_point"), {{"x", 0}, {"y", -1}}},
            {QStringLiteral("computer_click_point"), {{"x", 640}, {"y", 0}}},
            {QStringLiteral("computer_click_point"), {{"x", 0}, {"y", 480}}},
            {QStringLiteral("computer_click_point"), {{"x", 10.5}, {"y", 20}}},
            {QStringLiteral("computer_click_point"), {{"x", QStringLiteral("10")}, {"y", 20}}},
            {QStringLiteral("computer_click_point"), {{"x", true}, {"y", 20}}},
            {QStringLiteral("computer_click_point"), {{"x", 10}, {"y", 20}, {"count", 0}}},
            {QStringLiteral("computer_click_point"), {{"x", 10}, {"y", 20}, {"count", 4}}},
            {QStringLiteral("computer_click_point"), {{"x", 10}, {"y", 20}, {"count", 1.5}}},
            {QStringLiteral("computer_click_point"), {{"x", 10}, {"y", 20}, {"count", QStringLiteral("2")}}},
            {QStringLiteral("computer_click_point"), {{"x", 10}, {"y", 20}, {"button", QStringLiteral("right")}}},
            {QStringLiteral("computer_click_point"), {{"x", 10}, {"y", 20}, {"window_id", QStringLiteral("18000002")}}},
            {QStringLiteral("computer_hover"), {{"x", 10}, {"y", 20}, {"count", 1}}},
            {QStringLiteral("computer_hover"), {{"x", 640}, {"y", 20}}},
            {QStringLiteral("computer_unknown"), {{"x", 10}, {"y", 20}}},
        };
        for (const auto &[tool, args] : badCases)
            QVERIFY2(!WindowGesture::plan(tool, args, g1x, out, &err), qPrintable(tool));

        // Invalid geometry rejected.
        QVERIFY(!WindowGesture::plan(QStringLiteral("computer_hover"), {{"x", 0}, {"y", 0}},
                                     {0, 0, 0, 480, 640, 480}, out, &err));
        QVERIFY(!WindowGesture::plan(QStringLiteral("computer_hover"), {{"x", 0}, {"y", 0}},
                                     {0, 0, 640, 480, 0, 480}, out, &err));
        QVERIFY(!WindowGesture::plan(QStringLiteral("computer_hover"), {{"x", 0}, {"y", 0}},
                                     {0, 0, 640, 480, 16385, 480}, out, &err));
    }

    void planDragInterpolationAndWaypoints() {
        WindowGesture::Plan out;
        QString err;

        // Short 1-pixel drag -> 2 exact endpoints.
        const WindowGesture::Geometry g1x{0, 0, 640, 480, 640, 480};
        QVERIFY(WindowGesture::plan(QStringLiteral("computer_drag"),
                                    {{"from_x", 10}, {"from_y", 20}, {"to_x", 11}, {"to_y", 20}},
                                    g1x, out, &err));
        QCOMPARE(out.operation, QStringLiteral("drag"));
        QCOMPARE(out.count, 1);
        QCOMPARE(out.points, QVector<QPoint>({QPoint(10, 20), QPoint(11, 20)}));

        // Medium drag -> concise continuous monotonic path.
        QVERIFY(WindowGesture::plan(QStringLiteral("computer_drag"),
                                    {{"from_x", 0}, {"from_y", 0}, {"to_x", 200}, {"to_y", 100}, {"via", QJsonArray{}}},
                                    g1x, out, &err));
        QVERIFY(out.points.size() >= 2 && out.points.size() <= 64);
        QCOMPARE(out.points.front(), QPoint(0, 0));
        QCOMPARE(out.points.back(), QPoint(200, 100));
        for (int i = 1; i < out.points.size(); ++i) {
            QVERIFY(out.points[i].x() >= out.points[i - 1].x());
            QVERIFY(out.points[i].y() >= out.points[i - 1].y());
            QVERIFY(out.points[i] != out.points[i - 1]);
            QVERIFY(out.points[i].x() >= 0 && out.points[i].x() < g1x.winW);
            QVERIFY(out.points[i].y() >= 0 && out.points[i].y() < g1x.winH);
        }

        // Very long drag capped cleanly at 64 points reaching exact endpoints.
        const WindowGesture::Geometry gLarge{0, 0, 4000, 3000, 4000, 3000};
        QVERIFY(WindowGesture::plan(QStringLiteral("computer_drag"),
                                    {{"from_x", 0}, {"from_y", 0}, {"to_x", 3999}, {"to_y", 2999}},
                                    gLarge, out, &err));
        QCOMPARE(out.points.size(), 64);
        QCOMPARE(out.points.front(), QPoint(0, 0));
        QCOMPARE(out.points.back(), QPoint(3999, 2999));

        // Maximum 12 waypoints across long spans: stays <= 64 points and visits every waypoint in order.
        QJsonArray twelveVia;
        QVector<QPoint> expectedAnchors = {QPoint(10, 10)};
        for (int i = 0; i < 12; ++i) {
            const int vx = (i % 2 == 0) ? 3500 : 100;
            const int vy = 100 + i * 220;
            twelveVia.append(QJsonObject{{"x", vx}, {"y", vy}});
            expectedAnchors.append(QPoint(vx, vy));
        }
        expectedAnchors.append(QPoint(3900, 2900));
        QVERIFY(WindowGesture::plan(QStringLiteral("computer_drag"),
                                    {{"from_x", 10}, {"from_y", 10}, {"to_x", 3900}, {"to_y", 2900}, {"via", twelveVia}},
                                    gLarge, out, &err));
        QVERIFY(out.points.size() >= expectedAnchors.size() && out.points.size() <= 64);
        QCOMPARE(out.points.front(), expectedAnchors.front());
        QCOMPARE(out.points.back(), expectedAnchors.back());
        int cursor = 0;
        for (const auto &pt : out.points) {
            QVERIFY(pt.x() >= 0 && pt.x() < gLarge.winW);
            QVERIFY(pt.y() >= 0 && pt.y() < gLarge.winH);
            if (cursor < expectedAnchors.size() && pt == expectedAnchors[cursor])
                ++cursor;
        }
        QCOMPARE(cursor, expectedAnchors.size());

        // Closed loop drag with distinct via waypoint succeeds.
        QVERIFY(WindowGesture::plan(QStringLiteral("computer_drag"),
                                    {{"from_x", 10}, {"from_y", 10}, {"to_x", 10}, {"to_y", 10},
                                     {"via", QJsonArray{QJsonObject{{"x", 50}, {"y", 10}}}}},
                                    g1x, out, &err));
        QVERIFY(out.points.size() >= 3 && out.points.size() <= 64);
        QCOMPARE(out.points.front(), QPoint(10, 10));
        QCOMPARE(out.points.back(), QPoint(10, 10));
        QVERIFY(out.points.contains(QPoint(50, 10)));

        // 13 waypoints rejected.
        QJsonArray thirteenVia = twelveVia;
        thirteenVia.append(QJsonObject{{"x", 200}, {"y", 200}});
        QVERIFY(!WindowGesture::plan(QStringLiteral("computer_drag"),
                                     {{"from_x", 10}, {"from_y", 10}, {"to_x", 300}, {"to_y", 300}, {"via", thirteenVia}},
                                     gLarge, out, &err));

        // Zero-distance drag rejected (both 1x exact same and 2x colliding logical pixels).
        QVERIFY(!WindowGesture::plan(QStringLiteral("computer_drag"),
                                     {{"from_x", 10}, {"from_y", 10}, {"to_x", 10}, {"to_y", 10}},
                                     g1x, out, &err));
        const WindowGesture::Geometry g2x{0, 0, 640, 480, 1280, 960};
        QVERIFY(!WindowGesture::plan(QStringLiteral("computer_drag"),
                                     {{"from_x", 0}, {"from_y", 0}, {"to_x", 1}, {"to_y", 0}},
                                     g2x, out, &err));

        // Invalid via payloads and out-of-bounds endpoints rejected.
        const QList<QJsonObject> badDrags = {
            {{"from_x", 10}, {"from_y", 10}, {"to_x", 640}, {"to_y", 10}},
            {{"from_x", -1}, {"from_y", 10}, {"to_x", 20}, {"to_y", 10}},
            {{"from_x", 10}, {"from_y", 10}, {"to_x", 20}, {"to_y", 20}, {"via", QStringLiteral("bad")}},
            {{"from_x", 10}, {"from_y", 10}, {"to_x", 20}, {"to_y", 20}, {"via", QJsonArray{123}}},
            {{"from_x", 10}, {"from_y", 10}, {"to_x", 20}, {"to_y", 20}, {"via", QJsonArray{QJsonObject{{"x", 15}}}}},
            {{"from_x", 10}, {"from_y", 10}, {"to_x", 20}, {"to_y", 20},
             {"via", QJsonArray{QJsonObject{{"x", 15}, {"y", 15}, {"z", 1}}}}},
            {{"from_x", 10}, {"from_y", 10}, {"to_x", 20}, {"to_y", 20},
             {"via", QJsonArray{QJsonObject{{"x", 640}, {"y", 15}}}}},
            {{"from_x", 10}, {"from_y", 10}, {"to_x", 20}, {"to_y", 20},
             {"via", QJsonArray{QJsonObject{{"x", 15.5}, {"y", 15}}}}},
            {{"from_x", 10}, {"from_y", 10}, {"to_x", 20}, {"to_y", 20}, {"button", QStringLiteral("left")}},
        };
        for (const auto &bad : badDrags)
            QVERIFY2(!WindowGesture::plan(QStringLiteral("computer_drag"), bad, g1x, out, &err),
                     qPrintable(QJsonDocument(bad).toJson(QJsonDocument::Compact)));
    }


    void performRejectsBadToolsArgsAndMetadataOffline() {
        const auto win = sampleWindow(12345);
        const auto stamp = sampleStamp();

        for (const auto &tool : {QStringLiteral("computer_click"), QStringLiteral("computer_screenshot"),
                                 QStringLiteral("computer_key"), QString{}}) {
            const auto res = WindowGesture::perform(win, tool, {{"x", 10}, {"y", 10}, {"_screenshot", stamp}});
            QVERIFY2(res.contains(QStringLiteral("error")), qPrintable(tool));
            QVERIFY(!res.value(QStringLiteral("ok")).toBool());
        }

        // Missing or malformed _screenshot stamp rejected before touching desktop.
        for (const auto &badArgs : QList<QJsonObject>{
                 {{"x", 10}, {"y", 10}},
                 {{"x", 10}, {"y", 10}, {"_screenshot", QString{}}},
                 {{"x", 10}, {"y", 10}, {"_screenshot", stamp}, {"window_id", QStringLiteral("18000002")}},
                 {{"x", 10}, {"y", 10}, {"_screenshot", stamp}, {"button", QStringLiteral("right")}},
             }) {
            const auto res = WindowGesture::perform(win, QStringLiteral("computer_click_point"), badArgs);
            QVERIFY(res.contains(QStringLiteral("error")));
        }

        // Protected apps, terminals, XWayland, self/parent PID rejected.
        for (const auto &cls : {QStringLiteral("Bitwarden"), QStringLiteral("org.keepassxc.KeePassXC"),
                                QStringLiteral("hexpert"), QStringLiteral("hyprlock")}) {
            const auto res = WindowGesture::perform(
                sampleWindow(12345, cls), QStringLiteral("computer_hover"),
                {{"x", 10}, {"y", 10}, {"_screenshot", stamp}});
            QVERIFY2(res[QStringLiteral("error")].toString().contains(QStringLiteral("Protected")),
                     qPrintable(cls + ": " + res[QStringLiteral("error")].toString()));
        }

        for (const auto &cls : {QStringLiteral("Alacritty"), QStringLiteral("com.mitchellh.ghostty"),
                                QStringLiteral("foot")}) {
            const auto res = WindowGesture::perform(
                sampleWindow(12345, cls), QStringLiteral("computer_hover"),
                {{"x", 10}, {"y", 10}, {"_screenshot", stamp}});
            QVERIFY2(res[QStringLiteral("error")].toString().contains(QStringLiteral("Terminal")),
                     qPrintable(cls + ": " + res[QStringLiteral("error")].toString()));
        }

        auto xw = sampleWindow(12345);
        xw[QStringLiteral("xwayland")] = true;
        QVERIFY(WindowGesture::perform(xw, QStringLiteral("computer_hover"),
                                       {{"x", 10}, {"y", 10}, {"_screenshot", stamp}})[QStringLiteral("error")]
                    .toString().contains(QStringLiteral("XWayland")));

        QVERIFY(WindowGesture::perform(sampleWindow(static_cast<qint64>(::getpid())), QStringLiteral("computer_hover"),
                                       {{"x", 10}, {"y", 10}, {"_screenshot", stamp}}).contains(QStringLiteral("error")));
        QVERIFY(WindowGesture::perform(sampleWindow(static_cast<qint64>(::getppid())), QStringLiteral("computer_hover"),
                                       {{"x", 10}, {"y", 10}, {"_screenshot", stamp}}).contains(QStringLiteral("error")));
    }

    void performRefusesAWindowThatMovedResizedOrHasNoStableId() {
        QTemporaryDir dir(QDir::tempPath() + QStringLiteral("/gXXXXXX"));
        QVERIFY(dir.isValid());

        QProcess sleeper;
        sleeper.start(QStringLiteral("/usr/bin/cat"));
        QVERIFY(running(sleeper));
        const auto stopSleeper = qScopeGuard([&] {
            sleeper.kill();
            sleeper.waitForFinished(2000);
        });

        const qint64 pid = sleeper.processId();
        const auto proc = WindowDriver::verifyProcess(pid);
        QVERIFY(proc.valid);

        const QString binDir = dir.filePath(QStringLiteral("bin"));
        const QString stateFile = dir.filePath(QStringLiteral("hypr-state.json"));
        const QString fakeHyprctl = binDir + QStringLiteral("/hyprctl");
        const QByteArray script = QStringLiteral(
            "#!/usr/bin/env python3\n"
            "import json, sys\n"
            "with open(%1, 'r', encoding='utf-8') as f:\n"
            "    state = json.load(f)\n"
            "args = sys.argv[1:]\n"
            "if args == ['-j', 'activewindow']:\n"
            "    print(json.dumps(state['active']))\n"
            "elif args == ['-j', 'clients']:\n"
            "    print(json.dumps(state['clients']))\n"
            "else:\n"
            "    sys.exit(1)\n")
            .arg(QString::fromUtf8(QJsonDocument(QJsonArray{stateFile}).toJson(QJsonDocument::Compact)).mid(1).chopped(1))
            .toUtf8();
        QVERIFY(writeFile(fakeHyprctl, script, 0755));

        const QString runtimeDir = dir.path();
        const QString signature = QStringLiteral("s");

        ScopedEnv env;
        env.set("PATH", (binDir + QLatin1Char(':') + qEnvironmentVariable("PATH")).toUtf8());
        env.set("XDG_RUNTIME_DIR", runtimeDir.toUtf8());
        env.set("HYPRLAND_INSTANCE_SIGNATURE", signature.toUtf8());
        env.set("WAYLAND_DISPLAY", "wayland-nonexistent-isolated");

        auto writeState = [&](const QJsonObject &activeObj) {
            const QJsonObject state{
                {"active", activeObj},
                {"clients", QJsonArray{activeObj}},
            };
            QVERIFY(writeFile(stateFile, QJsonDocument(state).toJson(QJsonDocument::Compact)));
        };

        const auto args = QJsonObject{{"x", 10}, {"y", 10}, {"_screenshot", sampleStamp()}};

        // Missing stableId fails closed.
        auto noStable = sampleWindow(pid, QStringLiteral("org.example.Canvas"), QStringLiteral("Board"),
                                     proc.executable, proc.startTime, QString{});
        writeState(noStable);
        const auto noStableRes = WindowGesture::perform(noStable, QStringLiteral("computer_click_point"), args);
        QVERIFY2(noStableRes[QStringLiteral("error")].toString().contains(QStringLiteral("stableId")),
                 qPrintable(noStableRes[QStringLiteral("error")].toString()));

        // Non-hex stableId fails closed.
        auto badStable = sampleWindow(pid, QStringLiteral("org.example.Canvas"), QStringLiteral("Board"),
                                      proc.executable, proc.startTime, QStringLiteral("hypr-nonhex"));
        writeState(badStable);
        const auto badStableRes = WindowGesture::perform(badStable, QStringLiteral("computer_click_point"), args);
        QVERIFY2(badStableRes[QStringLiteral("error")].toString().contains(QStringLiteral("stableId")),
                 qPrintable(badStableRes[QStringLiteral("error")].toString()));

        // Window position drift between snapshot and activewindow fails closed.
        auto goodWin = sampleWindow(pid, QStringLiteral("org.example.Canvas"), QStringLiteral("Board"),
                                    proc.executable, proc.startTime, QStringLiteral("18000002"));
        auto movedActive = goodWin;
        movedActive[QStringLiteral("at")] = QJsonArray{150, 120};
        writeState(movedActive);
        const auto movedRes = WindowGesture::perform(goodWin, QStringLiteral("computer_click_point"), args);
        QVERIFY2(movedRes[QStringLiteral("error")].toString().contains(QStringLiteral("moved")),
                 qPrintable(movedRes[QStringLiteral("error")].toString()));

        // Window size drift between snapshot and activewindow fails closed.
        auto resizedActive = goodWin;
        resizedActive[QStringLiteral("size")] = QJsonArray{700, 480};
        writeState(resizedActive);
        const auto resizedRes = WindowGesture::perform(goodWin, QStringLiteral("computer_click_point"), args);
        QVERIFY2(resizedRes[QStringLiteral("error")].toString().contains(QStringLiteral("resized")),
                 qPrintable(resizedRes[QStringLiteral("error")].toString()));

        // Zero active window size fails closed.
        auto zeroSize = goodWin;
        zeroSize[QStringLiteral("size")] = QJsonArray{0, 480};
        writeState(zeroSize);
        const auto zeroRes = WindowGesture::perform(zeroSize, QStringLiteral("computer_click_point"), args);
        QVERIFY(zeroRes.contains(QStringLiteral("error")));

        writeState(goodWin);
        // Valid pin & geometry still fails closed when fresh Wayland capture is unavailable.
        const auto captureFailRes = WindowGesture::perform(goodWin, QStringLiteral("computer_click_point"), args);
        QVERIFY(captureFailRes.contains(QStringLiteral("error")));
        QVERIFY(!captureFailRes.value(QStringLiteral("ok")).toBool());
    }
};

QTEST_GUILESS_MAIN(WindowGestureTest)
#include "windowgesture_test.moc"
