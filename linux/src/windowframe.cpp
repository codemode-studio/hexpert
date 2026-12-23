#include "windowframe.h"
#include "windowdriver.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>

#include <cmath>
#include <limits>
#include <vector>

namespace {

constexpr double kMinExtent = 100.0;
constexpr double kMaxCoordinate = 32768.0;
constexpr int kVerifyTolerancePx = 2;

QJsonObject fail(const QString &error) {
    return {{QStringLiteral("error"), error}};
}

bool parseExactInt(const QJsonValue &value, qint64 &out) {
    if (!value.isDouble())
        return false;
    const double raw = value.toDouble();
    if (!std::isfinite(raw) || std::trunc(raw) != raw
        || raw < -9007199254740992.0 || raw > 9007199254740992.0) {
        return false;
    }
    out = static_cast<qint64>(raw);
    return true;
}

bool parseFullscreenActive(const QJsonValue &value, bool &activeOut) {
    if (value.isBool()) {
        activeOut = value.toBool();
        return true;
    }
    qint64 mode = 0;
    if (parseExactInt(value, mode)) {
        activeOut = (mode != 0);
        return true;
    }
    return false;
}

bool parseIntPair(const QJsonValue &value, int &aOut, int &bOut) {
    if (!value.isArray())
        return false;
    const auto arr = value.toArray();
    if (arr.size() != 2)
        return false;
    qint64 a = 0;
    qint64 b = 0;
    if (!parseExactInt(arr[0], a) || !parseExactInt(arr[1], b))
        return false;
    if (a < std::numeric_limits<int>::min() || a > std::numeric_limits<int>::max()
        || b < std::numeric_limits<int>::min() || b > std::numeric_limits<int>::max()) {
        return false;
    }
    aOut = static_cast<int>(a);
    bOut = static_cast<int>(b);
    return true;
}

struct FrameRect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

bool parseRequestedFrame(const QJsonObject &arguments, FrameRect &out, QString &error) {
    auto readCoord = [&](const char *key, double &val) -> bool {
        const auto v = arguments.value(QLatin1String(key));
        if (!v.isDouble())
            return false;
        val = v.toDouble();
        return std::isfinite(val);
    };

    double rawX = 0.0;
    double rawY = 0.0;
    double rawW = 0.0;
    double rawH = 0.0;
    if (!readCoord("x", rawX) || !readCoord("y", rawY)
        || !readCoord("width", rawW) || !readCoord("height", rawH)
        || std::abs(rawX) > kMaxCoordinate || std::abs(rawY) > kMaxCoordinate
        || rawW < kMinExtent || rawW > kMaxCoordinate
        || rawH < kMinExtent || rawH > kMaxCoordinate) {
        error = QStringLiteral("Pass finite x, y, width (>= 100), and height (>= 100) coordinates.");
        return false;
    }

    const qint64 rx = std::llround(rawX);
    const qint64 ry = std::llround(rawY);
    const qint64 rw = std::llround(rawW);
    const qint64 rh = std::llround(rawH);
    if (std::abs(rx) > static_cast<qint64>(kMaxCoordinate)
        || std::abs(ry) > static_cast<qint64>(kMaxCoordinate)
        || rw < static_cast<qint64>(kMinExtent) || rw > static_cast<qint64>(kMaxCoordinate)
        || rh < static_cast<qint64>(kMinExtent) || rh > static_cast<qint64>(kMaxCoordinate)) {
        error = QStringLiteral("Pass finite x, y, width (>= 100), and height (>= 100) coordinates.");
        return false;
    }

    out.x = static_cast<int>(rx);
    out.y = static_cast<int>(ry);
    out.width = static_cast<int>(rw);
    out.height = static_cast<int>(rh);
    return true;
}

bool runHyprctl(const QStringList &args, QByteArray &out, QString &errText, int timeoutMs = 800) {
    if (qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE")) {
        errText = QStringLiteral("Hyprland session is unavailable.");
        return false;
    }
    QProcess proc;
    proc.start(QStringLiteral("hyprctl"), args);
    if (!proc.waitForFinished(timeoutMs)) {
        proc.kill();
        proc.waitForFinished(200);
        errText = QStringLiteral("Timed out contacting Hyprland.");
        return false;
    }
    out = proc.readAllStandardOutput().trimmed();
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        const auto stderrText = QString::fromUtf8(proc.readAllStandardError()).trimmed();
        errText = stderrText.isEmpty() ? QString::fromUtf8(out) : stderrText;
        if (errText.isEmpty())
            errText = QStringLiteral("Hyprland command failed.");
        return false;
    }
    return true;
}

QString luaEscapeBytes(const QString &value) {
    const auto utf8 = value.toUtf8();
    QString out;
    out.reserve(utf8.size() * 4 + 2);
    out.append(QLatin1Char('"'));
    for (unsigned char byte : utf8) {
        if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z')
            || (byte >= '0' && byte <= '9') || byte == '_' || byte == '-' || byte == '.' || byte == ' ') {
            out.append(QLatin1Char(static_cast<char>(byte)));
        } else {
            out.append(QStringLiteral("\\%1").arg(static_cast<int>(byte), 3, 10, QLatin1Char('0')));
        }
    }
    out.append(QLatin1Char('"'));
    return out;
}

struct WindowState {
    bool floating = false;
    FrameRect frame;
    qint64 monitorId = -1;
    QString workspaceRef;
    bool hasPopTag = false;
};

bool activeMatchesPinned(const QJsonObject &active, const WindowDriver::PinnedTarget &pinned) {
    qint64 activePid = 0;
    if (!parseExactInt(active.value(QStringLiteral("pid")), activePid) || activePid != pinned.pid)
        return false;
    return active.value(QStringLiteral("address")).toString() == pinned.address
        && active.value(QStringLiteral("class")).toString() == pinned.windowClass
        && active.value(QStringLiteral("title")).toString() == pinned.title
        && (pinned.initialClass.isEmpty()
            || active.value(QStringLiteral("initialClass")).toString() == pinned.initialClass)
        && (pinned.initialTitle.isEmpty()
            || active.value(QStringLiteral("initialTitle")).toString() == pinned.initialTitle)
        && WindowDriver::extractStableId(active) == pinned.stableId;
}

bool inspectWindowState(const QJsonObject &active, const WindowDriver::PinnedTarget &pinned,
                        WindowState &out, QString &error) {
    if (!WindowDriver::isSafeWindowMetadata(active, &error))
        return false;
    if (!activeMatchesPinned(active, pinned)) {
        error = QStringLiteral("Active target window changed.");
        return false;
    }

    const auto floatingVal = active.value(QStringLiteral("floating"));
    if (!floatingVal.isBool()) {
        error = QStringLiteral("Target window floating state is unavailable.");
        return false;
    }

    const auto pinnedVal = active.value(QStringLiteral("pinned"));
    if (!pinnedVal.isBool()) {
        error = QStringLiteral("Target window pinned state is unavailable.");
        return false;
    }
    if (pinnedVal.toBool()) {
        error = QStringLiteral("Pinned windows cannot be moved or resized.");
        return false;
    }

    if (active.contains(QStringLiteral("pinFullscreened"))) {
        const auto pinFsVal = active.value(QStringLiteral("pinFullscreened"));
        if (!pinFsVal.isBool() || pinFsVal.toBool()) {
            error = QStringLiteral("Pinned or fullscreen windows cannot be moved or resized.");
            return false;
        }
    }

    bool fsInternal = false;
    if (!active.contains(QStringLiteral("fullscreen"))
        || !parseFullscreenActive(active.value(QStringLiteral("fullscreen")), fsInternal)) {
        error = QStringLiteral("Target window fullscreen state is unavailable.");
        return false;
    }
    if (fsInternal) {
        error = QStringLiteral("Fullscreen or maximized windows cannot be moved or resized.");
        return false;
    }

    if (active.contains(QStringLiteral("fullscreenClient"))) {
        bool fsClient = false;
        if (!parseFullscreenActive(active.value(QStringLiteral("fullscreenClient")), fsClient) || fsClient) {
            error = QStringLiteral("Fullscreen or maximized windows cannot be moved or resized.");
            return false;
        }
    }

    if (active.contains(QStringLiteral("grouped"))) {
        const auto groupedVal = active.value(QStringLiteral("grouped"));
        if (!groupedVal.isArray() || !groupedVal.toArray().isEmpty()) {
            error = QStringLiteral("Grouped windows cannot be moved or resized.");
            return false;
        }
    }

    if (active.contains(QStringLiteral("swallowing"))) {
        const auto swallowVal = active.value(QStringLiteral("swallowing"));
        const auto swallowStr = swallowVal.toString();
        if (!swallowVal.isString() || (!swallowStr.isEmpty() && swallowStr != QStringLiteral("0x0"))) {
            error = QStringLiteral("Swallowing windows cannot be moved or resized.");
            return false;
        }
    }

    const auto wsVal = active.value(QStringLiteral("workspace"));
    if (!wsVal.isObject()) {
        error = QStringLiteral("Target window workspace is unavailable.");
        return false;
    }
    const auto wsObj = wsVal.toObject();
    const auto wsType = wsObj.value(QStringLiteral("type")).toString();
    const auto wsName = wsObj.value(QStringLiteral("name")).toString();
    const auto wsAddr = wsObj.value(QStringLiteral("address")).toString();
    qint64 wsId = 0;
    const bool hasWsId = wsObj.contains(QStringLiteral("id")) && parseExactInt(wsObj.value(QStringLiteral("id")), wsId);
    if (wsType == QStringLiteral("special") || wsName.startsWith(QStringLiteral("special:"))
        || wsAddr.startsWith(QStringLiteral("special:")) || (hasWsId && wsId < 0)) {
        error = QStringLiteral("Windows on special workspaces cannot be moved or resized.");
        return false;
    }

    QString wsRef = wsAddr;
    if (wsRef.isEmpty())
        wsRef = wsName;
    if (wsRef.isEmpty() && hasWsId && wsId > 0)
        wsRef = QString::number(wsId);

    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    if (!parseIntPair(active.value(QStringLiteral("at")), x, y)
        || !parseIntPair(active.value(QStringLiteral("size")), w, h)
        || w <= 0 || h <= 0) {
        error = QStringLiteral("Target window geometry is unavailable.");
        return false;
    }

    qint64 monId = -1;
    if (!parseExactInt(active.value(QStringLiteral("monitor")), monId) || monId < 0) {
        error = QStringLiteral("Target window monitor is unavailable.");
        return false;
    }

    bool hasPop = false;
    if (active.contains(QStringLiteral("tags")) && active.value(QStringLiteral("tags")).isArray()) {
        for (const auto &tag : active.value(QStringLiteral("tags")).toArray()) {
            if (tag.toString() == QStringLiteral("pop"))
                hasPop = true;
        }
    }

    out.floating = floatingVal.toBool();
    out.frame = {x, y, w, h};
    out.monitorId = monId;
    out.workspaceRef = wsRef;
    out.hasPopTag = hasPop;
    return true;
}

struct UsableMonitor {
    qint64 id = -1;
    QString name;
    qint64 usableLeft = 0;
    qint64 usableTop = 0;
    qint64 usableRight = 0;
    qint64 usableBottom = 0;
    bool hasSpecialWorkspace = false;

    bool contains(const FrameRect &r) const {
        return r.x >= usableLeft && r.y >= usableTop
            && (static_cast<qint64>(r.x) + r.width) <= usableRight
            && (static_cast<qint64>(r.y) + r.height) <= usableBottom;
    }
};

bool fetchUsableMonitors(std::vector<UsableMonitor> &out, QString &error) {
    out.clear();
    QByteArray raw;
    if (!runHyprctl({QStringLiteral("-j"), QStringLiteral("monitors")}, raw, error, 600))
        return false;
    const auto doc = QJsonDocument::fromJson(raw);
    if (!doc.isArray()) {
        error = QStringLiteral("Could not inspect Hyprland monitors.");
        return false;
    }

    for (const auto &item : doc.array()) {
        if (!item.isObject())
            continue;
        const auto obj = item.toObject();
        if (obj.value(QStringLiteral("disabled")).isBool() && obj.value(QStringLiteral("disabled")).toBool())
            continue;
        if (obj.value(QStringLiteral("dpmsStatus")).isBool() && !obj.value(QStringLiteral("dpmsStatus")).toBool())
            continue;
        const auto mirrorOf = obj.value(QStringLiteral("mirrorOf")).toString();
        if (!mirrorOf.isEmpty() && mirrorOf != QStringLiteral("none"))
            continue;

        qint64 id = -1;
        qint64 monX = 0;
        qint64 monY = 0;
        qint64 rawW = 0;
        qint64 rawH = 0;
        const auto name = obj.value(QStringLiteral("name")).toString();
        if (!parseExactInt(obj.value(QStringLiteral("id")), id) || id < 0
            || name.isEmpty()
            || !parseExactInt(obj.value(QStringLiteral("x")), monX)
            || !parseExactInt(obj.value(QStringLiteral("y")), monY)
            || !parseExactInt(obj.value(QStringLiteral("width")), rawW) || rawW <= 0
            || !parseExactInt(obj.value(QStringLiteral("height")), rawH) || rawH <= 0) {
            continue;
        }

        const auto scaleVal = obj.value(QStringLiteral("scale"));
        if (!scaleVal.isDouble())
            continue;
        const double scale = scaleVal.toDouble();
        if (!std::isfinite(scale) || scale < 0.1 || scale > 10.0)
            continue;

        qint64 transform = 0;
        if (obj.contains(QStringLiteral("transform"))) {
            if (!parseExactInt(obj.value(QStringLiteral("transform")), transform) || transform < 0 || transform > 7)
                continue;
        }

        qint64 resLeft = 0;
        qint64 resTop = 0;
        qint64 resRight = 0;
        qint64 resBottom = 0;
        if (obj.contains(QStringLiteral("reserved"))) {
            const auto resVal = obj.value(QStringLiteral("reserved"));
            if (!resVal.isArray() || resVal.toArray().size() != 4)
                continue;
            const auto resArr = resVal.toArray();
            if (!parseExactInt(resArr[0], resLeft) || resLeft < 0
                || !parseExactInt(resArr[1], resTop) || resTop < 0
                || !parseExactInt(resArr[2], resRight) || resRight < 0
                || !parseExactInt(resArr[3], resBottom) || resBottom < 0) {
                continue;
            }
        }

        // Matches Hyprland CMonitor: odd transforms swap axes before dividing by scale.
        const double xfmdW = (transform % 2 == 1) ? static_cast<double>(rawH) : static_cast<double>(rawW);
        const double xfmdH = (transform % 2 == 1) ? static_cast<double>(rawW) : static_cast<double>(rawH);
        const qint64 logicalW = std::llround(xfmdW / scale);
        const qint64 logicalH = std::llround(xfmdH / scale);

        const qint64 uLeft = monX + resLeft;
        const qint64 uTop = monY + resTop;
        const qint64 uRight = monX + logicalW - resRight;
        const qint64 uBottom = monY + logicalH - resBottom;
        if (uRight - uLeft < static_cast<qint64>(kMinExtent)
            || uBottom - uTop < static_cast<qint64>(kMinExtent)) {
            continue;
        }

        bool hasSpecial = false;
        if (obj.value(QStringLiteral("specialWorkspace")).isObject()) {
            const auto sp = obj.value(QStringLiteral("specialWorkspace")).toObject();
            qint64 spId = 0;
            const bool spHasId = sp.contains(QStringLiteral("id")) && parseExactInt(sp.value(QStringLiteral("id")), spId);
            if ((spHasId && spId != 0) || !sp.value(QStringLiteral("name")).toString().isEmpty())
                hasSpecial = true;
        }

        out.push_back({id, name, uLeft, uTop, uRight, uBottom, hasSpecial});
    }

    if (out.empty()) {
        error = QStringLiteral("No usable Hyprland monitors were found.");
        return false;
    }
    return true;
}

QString buildIdentityAssertions(const WindowDriver::PinnedTarget &pinned, bool requireSafeState) {
    QString s = QStringLiteral(
                    "local w = hl.get_window('address:%1'); "
                    "local a = hl.get_active_window(); "
                    "assert(w and a and w == a and w.pid == %2 and w.class == %3 and w.title == %4")
                    .arg(pinned.address)
                    .arg(pinned.pid)
                    .arg(luaEscapeBytes(pinned.windowClass))
                    .arg(luaEscapeBytes(pinned.title));
    if (!pinned.initialClass.isEmpty())
        s += QStringLiteral(" and w.initial_class == %1").arg(luaEscapeBytes(pinned.initialClass));
    if (!pinned.initialTitle.isEmpty())
        s += QStringLiteral(" and w.initial_title == %1").arg(luaEscapeBytes(pinned.initialTitle));
    if (!pinned.stableId.isEmpty())
        s += QStringLiteral(" and w.stable_id == %1").arg(luaEscapeBytes(pinned.stableId));
    s += QStringLiteral(" and not w.xwayland and w.mapped and not w.hidden and w.visible and w.accepts_input");
    if (requireSafeState) {
        s += QStringLiteral(
            " and not w.pinned and not w.pin_fullscreened"
            " and (w.fullscreen == 0 or w.fullscreen == false)"
            " and (w.fullscreen_client == 0 or w.fullscreen_client == false)"
            " and w.group == nil and w.swallowing == nil"
            " and w.workspace and not w.workspace.special");
    }
    s += QStringLiteral("); ");
    return s;
}

QString buildApplyLua(const WindowDriver::PinnedTarget &pinned, const WindowState &orig,
                      const UsableMonitor &targetMon, const FrameRect &target, bool crossMonitor) {
    QString lua = buildIdentityAssertions(pinned, true);
    lua += QStringLiteral("assert(w.monitor and w.monitor.id == %1 and w.floating == %2); ")
               .arg(orig.monitorId)
               .arg(orig.floating ? QStringLiteral("true") : QStringLiteral("false"));

    if (crossMonitor) {
        lua += QStringLiteral(
                   "local tm = hl.get_monitor(%1); "
                   "assert(tm and tm.id == %2 and tm.enabled and not tm.is_mirror"
                   " and not tm.active_special_workspace and tm.active_workspace"
                   " and not tm.active_workspace.has_fullscreen); "
                   "for _, tag in ipairs(w.tags or {}) do assert(tag ~= 'pop') end; ")
                   .arg(luaEscapeBytes(targetMon.name))
                   .arg(targetMon.id);
    }

    if (crossMonitor)
        lua += QStringLiteral("local orig_ws = w.workspace.addressable_name; ");
    lua += QStringLiteral("local function rollback() if not (w and w.pid == %1) then return end; ").arg(pinned.pid);
    if (crossMonitor) {
        lua += QStringLiteral(
            "if orig_ws and orig_ws ~= '' and (not w.workspace or w.workspace.addressable_name ~= orig_ws) then "
            "hl.dispatch(hl.dsp.window.move({ workspace = orig_ws, follow = true, window = w })); "
            "end; ");
    }
    if (!orig.floating) {
        lua += QStringLiteral(
            "if w.floating then "
            "hl.dispatch(hl.dsp.window.float({ action = 'disable', window = w })); "
            "end; ");
    } else {
        lua += QStringLiteral(
                   "hl.dispatch(hl.dsp.window.resize({ x = %1, y = %2, relative = false, window = w })); "
                   "hl.dispatch(hl.dsp.window.move({ x = %3, y = %4, relative = false, window = w })); ")
                   .arg(orig.frame.width)
                   .arg(orig.frame.height)
                   .arg(orig.frame.x)
                   .arg(orig.frame.y);
    }
    lua += QStringLiteral("end; ");

    if (!orig.floating) {
        lua += QStringLiteral(
            "local rf = hl.dispatch(hl.dsp.window.float({ action = 'enable', window = w })); "
            "if (rf and rf.ok == false) or not w.floating then rollback(); error('Could not float target window.') end; ");
    }

    if (crossMonitor) {
        lua += QStringLiteral(
                   "local rm = hl.dispatch(hl.dsp.window.move({ monitor = %1, follow = true, window = w })); "
                   "if (rm and rm.ok == false) or not w.monitor or w.monitor.id ~= %2 then "
                   "rollback(); error('Could not move target window to monitor.') end; ")
                   .arg(luaEscapeBytes(targetMon.name))
                   .arg(targetMon.id);
    }

    // Resize before move because Hyprland's default floating resize translates around center by -delta/2.
    lua += QStringLiteral(
               "local rr = hl.dispatch(hl.dsp.window.resize({ x = %1, y = %2, relative = false, window = w })); "
               "if rr and rr.ok == false then rollback(); error('Could not resize target window.') end; "
               "local rp = hl.dispatch(hl.dsp.window.move({ x = %3, y = %4, relative = false, window = w })); "
               "if rp and rp.ok == false then rollback(); error('Could not move target window.') end; "
               "if hl.get_active_window() ~= w or not w.floating or not w.at or not w.size"
               " or math.abs(w.at.x - %3) > %5 or math.abs(w.at.y - %4) > %5"
               " or math.abs(w.size.x - %1) > %5 or math.abs(w.size.y - %2) > %5%6 then "
               "rollback(); error('Applied window frame did not match requested bounds.') end")
               .arg(target.width)
               .arg(target.height)
               .arg(target.x)
               .arg(target.y)
               .arg(kVerifyTolerancePx)
               .arg(crossMonitor
                        ? QStringLiteral(" or not w.monitor or w.monitor.id ~= %1").arg(targetMon.id)
                        : QString{});
    return lua;
}

QString buildRestoreLua(const WindowDriver::PinnedTarget &pinned, const WindowState &orig, bool crossMonitor) {
    QString lua = buildIdentityAssertions(pinned, false);
    if (crossMonitor && !orig.workspaceRef.isEmpty()) {
        lua += QStringLiteral(
                   "hl.dispatch(hl.dsp.window.move({ workspace = %1, follow = true, window = w })); ")
                   .arg(luaEscapeBytes(orig.workspaceRef));
    }
    if (!orig.floating) {
        lua += QStringLiteral("hl.dispatch(hl.dsp.window.float({ action = 'disable', window = w }))");
    } else {
        lua += QStringLiteral(
                   "hl.dispatch(hl.dsp.window.resize({ x = %1, y = %2, relative = false, window = w })); "
                   "hl.dispatch(hl.dsp.window.move({ x = %3, y = %4, relative = false, window = w }))")
                   .arg(orig.frame.width)
                   .arg(orig.frame.height)
                   .arg(orig.frame.x)
                   .arg(orig.frame.y);
    }
    return lua;
}

bool frameMatches(const FrameRect &actual, const FrameRect &requested) {
    return actual.width >= static_cast<int>(kMinExtent)
        && actual.height >= static_cast<int>(kMinExtent)
        && std::abs(actual.x - requested.x) <= kVerifyTolerancePx
        && std::abs(actual.y - requested.y) <= kVerifyTolerancePx
        && std::abs(actual.width - requested.width) <= kVerifyTolerancePx
        && std::abs(actual.height - requested.height) <= kVerifyTolerancePx;
}

} // namespace

QJsonObject WindowFrame::perform(const QJsonObject &window, const QJsonObject &arguments) {
    FrameRect requested;
    QString error;
    if (!parseRequestedFrame(arguments, requested, error))
        return fail(error);

    QString argWindowId;
    if (arguments.contains(QStringLiteral("window_id"))) {
        const auto idVal = arguments.value(QStringLiteral("window_id"));
        argWindowId = idVal.toString();
        if (!idVal.isString() || argWindowId.isEmpty())
            return fail(QStringLiteral("Target window_id argument is invalid."));
        if (window.contains(QStringLiteral("window_id"))
            && window.value(QStringLiteral("window_id")).toString() != argWindowId) {
            return fail(QStringLiteral("Target window_id does not match."));
        }
    }

    WindowDriver::PinnedTarget pinned;
    const WindowDriver::PinOptions pinOptions{
        .requireProcessIdentity = true,
        .requireWaylandDisplay = false,
    };
    if (!WindowDriver::pinTarget(window, pinned, &error, pinOptions))
        return fail(error);

    if (pinned.stableId.isEmpty()
        && (pinned.samePidSameTitleCount > 1 || pinned.sameClassSameTitleCount > 1)) {
        return fail(QStringLiteral("Target window identity is ambiguous."));
    }

    const auto active = WindowDriver::activeWindow(&error);
    if (active.isEmpty())
        return fail(error.isEmpty() ? QStringLiteral("Could not verify active Hyprland window.") : error);

    if (!argWindowId.isEmpty() && argWindowId != WindowDriver::windowId(active, pinned.startTime))
        return fail(QStringLiteral("Target window_id does not match the active window."));

    WindowState origState;
    if (!inspectWindowState(active, pinned, origState, error))
        return fail(error);

    std::vector<UsableMonitor> monitors;
    if (!fetchUsableMonitors(monitors, error))
        return fail(error);

    bool currentMonitorUsable = false;
    std::vector<UsableMonitor> matching;
    for (const auto &mon : monitors) {
        if (mon.id == origState.monitorId)
            currentMonitorUsable = true;
        if (mon.contains(requested))
            matching.push_back(mon);
    }
    if (!currentMonitorUsable)
        return fail(QStringLiteral("Target window is not on an active usable monitor."));
    if (matching.empty())
        return fail(QStringLiteral("Requested frame does not fit within any usable monitor."));
    if (matching.size() > 1)
        return fail(QStringLiteral("Requested frame matches multiple monitors."));

    const auto &targetMon = matching[0];
    const bool crossMonitor = (targetMon.id != origState.monitorId);
    if (crossMonitor) {
        if (targetMon.hasSpecialWorkspace)
            return fail(QStringLiteral("Target monitor has an active special workspace."));
        if (origState.hasPopTag)
            return fail(QStringLiteral("Popped windows cannot be moved across monitors."));
        if (origState.workspaceRef.isEmpty())
            return fail(QStringLiteral("Original workspace could not be recorded for cross-monitor move."));
    }

    if (!WindowDriver::verifyCaptureAccessibility(pinned, &error))
        return fail(error);

    if (!crossMonitor
        && origState.frame.x == requested.x
        && origState.frame.y == requested.y
        && origState.frame.width == requested.width
        && origState.frame.height == requested.height) {
        return {
            {QStringLiteral("ok"), true},
            {QStringLiteral("window"), pinned.summary()},
            {QStringLiteral("frame"), QJsonObject{
                {QStringLiteral("x"), origState.frame.x},
                {QStringLiteral("y"), origState.frame.y},
                {QStringLiteral("width"), origState.frame.width},
                {QStringLiteral("height"), origState.frame.height},
            }},
            {QStringLiteral("floating"), origState.floating},
            {QStringLiteral("floated"), false},
            {QStringLiteral("monitor"), targetMon.name},
        };
    }

    const auto lua = buildApplyLua(pinned, origState, targetMon, requested, crossMonitor);
    QByteArray out;
    if (!runHyprctl({QStringLiteral("eval"), lua}, out, error, 800) || out != "ok") {
        const auto msg = !error.isEmpty() ? error : QString::fromUtf8(out);
        return fail(msg.isEmpty() ? QStringLiteral("Failed to update window frame.") : msg);
    }

    if (!WindowDriver::recheckTarget(pinned, &error))
        return fail(error);

    const auto after = WindowDriver::activeWindow(&error);
    if (after.isEmpty())
        return fail(error.isEmpty() ? QStringLiteral("Could not verify updated window frame.") : error);

    WindowState afterState;
    const bool stateOk = inspectWindowState(after, pinned, afterState, error);
    const bool geomOk = stateOk
        && afterState.floating
        && afterState.monitorId == targetMon.id
        && frameMatches(afterState.frame, requested)
        && targetMon.contains(afterState.frame);
    if (!geomOk) {
        if (activeMatchesPinned(after, pinned)) {
            QByteArray restoreOut;
            QString restoreErr;
            runHyprctl({QStringLiteral("eval"), buildRestoreLua(pinned, origState, crossMonitor)},
                       restoreOut, restoreErr, 600);
        }
        return fail(stateOk ? QStringLiteral("Applied window frame did not match requested bounds.") : error);
    }

    return {
        {QStringLiteral("ok"), true},
        {QStringLiteral("window"), pinned.summary()},
        {QStringLiteral("frame"), QJsonObject{
            {QStringLiteral("x"), afterState.frame.x},
            {QStringLiteral("y"), afterState.frame.y},
            {QStringLiteral("width"), afterState.frame.width},
            {QStringLiteral("height"), afterState.frame.height},
        }},
        {QStringLiteral("floating"), afterState.floating},
        {QStringLiteral("floated"), !origState.floating},
        {QStringLiteral("monitor"), targetMon.name},
    };
}
