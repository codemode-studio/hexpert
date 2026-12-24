#include "windowgesture.h"
#include "desktop.h"
#include "screenreader.h"
#include "virtualpointer.h"
#include "windowcapture.h"
#include "windowdriver.h"

#include <QImage>
#include <QJsonArray>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace {

constexpr int kMaxImageDim = 16384;
constexpr int kMaxWindowDim = 32768;
constexpr int kMaxWindowCoord = 32768;
constexpr int kMaxWaypoints = 12;
constexpr int kMaxDragPoints = 64;
constexpr double kDragStepPx = 20.0;
constexpr qint64 kMaxScreenshotBase64Chars = 4 * 1024 * 1024;
constexpr int kCell = 16;
constexpr int kCellTolerance = 14;

QJsonObject fail(const QString &error, bool uncertain = false) {
    QJsonObject obj{{QStringLiteral("error"), error}};
    if (uncertain)
        obj.insert(QStringLiteral("uncertain"), true);
    return obj;
}

bool setError(QString *error, const QString &msg) {
    if (error)
        *error = msg;
    return false;
}

bool parseStrictInt(const QJsonValue &value, int &out, int minVal, int maxVal) {
    if (!value.isDouble())
        return false;
    const double raw = value.toDouble();
    if (!std::isfinite(raw) || std::trunc(raw) != raw)
        return false;
    if (raw < static_cast<double>(minVal) || raw > static_cast<double>(maxVal))
        return false;
    out = static_cast<int>(raw);
    return true;
}

bool parseStrictPid(const QJsonValue &value, qint64 &out) {
    if (!value.isDouble())
        return false;
    const double raw = value.toDouble();
    if (!std::isfinite(raw) || std::trunc(raw) != raw || raw < 2.0 || raw >= 9007199254740992.0)
        return false;
    out = static_cast<qint64>(raw);
    return true;
}

bool parseExactIntPair(const QJsonValue &value, int &aOut, int &bOut, int minVal, int maxVal) {
    if (!value.isArray())
        return false;
    const auto arr = value.toArray();
    if (arr.size() != 2)
        return false;
    return parseStrictInt(arr[0], aOut, minVal, maxVal) && parseStrictInt(arr[1], bOut, minVal, maxVal);
}

bool isValidAddress(const QString &value) {
    static const QRegularExpression re(QStringLiteral(R"(\A0x[0-9a-fA-F]{1,16}\z)"));
    return re.match(value).hasMatch();
}

bool isValidStableId(const QString &value) {
    static const QRegularExpression re(QStringLiteral(R"(\A[0-9a-fA-F]{1,16}\z)"));
    return re.match(value).hasMatch();
}

bool isValidGeometry(const WindowGesture::Geometry &g, bool requireImage) {
    if (g.winW < 1 || g.winW > kMaxWindowDim || g.winH < 1 || g.winH > kMaxWindowDim)
        return false;
    if (std::abs(g.winX) > kMaxWindowCoord || std::abs(g.winY) > kMaxWindowCoord)
        return false;
    if (requireImage && (g.imageW < 1 || g.imageW > kMaxImageDim || g.imageH < 1 || g.imageH > kMaxImageDim))
        return false;
    return true;
}

struct ParsedArgs {
    QString operation;
    int count = 1;
    QVector<QPoint> rawPoints;
};

bool hasOnlyAllowedKeys(const QJsonObject &args, const std::initializer_list<const char *> &allowed) {
    for (auto it = args.begin(); it != args.end(); ++it) {
        if (it.key() == QLatin1String("_screenshot"))
            continue;
        bool matched = false;
        for (const auto *key : allowed) {
            if (it.key() == QLatin1String(key)) {
                matched = true;
                break;
            }
        }
        if (!matched)
            return false;
    }
    return true;
}

bool parseGestureArgs(const QString &tool, const QJsonObject &args, bool requireScreenshotStamp,
                      ParsedArgs &out, QString &screenshotStamp, QString *error) {
    out = {};
    screenshotStamp.clear();

    if (args.contains(QStringLiteral("_screenshot"))) {
        const auto stampVal = args.value(QStringLiteral("_screenshot"));
        if (stampVal.toString().isEmpty())
            return setError(error, QStringLiteral("Screenshot verification stamp is invalid."));
        screenshotStamp = stampVal.toString();
    } else if (requireScreenshotStamp) {
        return setError(error, QStringLiteral("Take a fresh screenshot of the target window before pointer gestures."));
    }

    if (tool == QLatin1String("computer_click_point")) {
        if (!hasOnlyAllowedKeys(args, {"x", "y", "count"}))
            return setError(error, QStringLiteral("computer_click_point received unexpected arguments."));
        int x = 0;
        int y = 0;
        if (!parseStrictInt(args.value(QStringLiteral("x")), x, 0, kMaxImageDim - 1)
            || !parseStrictInt(args.value(QStringLiteral("y")), y, 0, kMaxImageDim - 1)) {
            return setError(error, QStringLiteral("computer_click_point requires non-negative integer x and y coordinates."));
        }
        int count = 1;
        if (args.contains(QStringLiteral("count"))) {
            if (!parseStrictInt(args.value(QStringLiteral("count")), count, 1, 3))
                return setError(error, QStringLiteral("computer_click_point count must be an integer between 1 and 3."));
        }
        out.operation = QStringLiteral("click");
        out.count = count;
        out.rawPoints = {QPoint(x, y)};
        return true;
    }

    if (tool == QLatin1String("computer_hover")) {
        if (!hasOnlyAllowedKeys(args, {"x", "y"}))
            return setError(error, QStringLiteral("computer_hover received unexpected arguments."));
        int x = 0;
        int y = 0;
        if (!parseStrictInt(args.value(QStringLiteral("x")), x, 0, kMaxImageDim - 1)
            || !parseStrictInt(args.value(QStringLiteral("y")), y, 0, kMaxImageDim - 1)) {
            return setError(error, QStringLiteral("computer_hover requires non-negative integer x and y coordinates."));
        }
        out.operation = QStringLiteral("hover");
        out.count = 1;
        out.rawPoints = {QPoint(x, y)};
        return true;
    }

    if (tool == QLatin1String("computer_drag")) {
        if (!hasOnlyAllowedKeys(args, {"from_x", "from_y", "to_x", "to_y", "via"}))
            return setError(error, QStringLiteral("computer_drag received unexpected arguments."));
        int fromX = 0;
        int fromY = 0;
        int toX = 0;
        int toY = 0;
        if (!parseStrictInt(args.value(QStringLiteral("from_x")), fromX, 0, kMaxImageDim - 1)
            || !parseStrictInt(args.value(QStringLiteral("from_y")), fromY, 0, kMaxImageDim - 1)
            || !parseStrictInt(args.value(QStringLiteral("to_x")), toX, 0, kMaxImageDim - 1)
            || !parseStrictInt(args.value(QStringLiteral("to_y")), toY, 0, kMaxImageDim - 1)) {
            return setError(error, QStringLiteral("computer_drag requires non-negative integer start and end coordinates."));
        }
        QVector<QPoint> raw;
        raw.append(QPoint(fromX, fromY));
        if (args.contains(QStringLiteral("via"))) {
            const auto viaVal = args.value(QStringLiteral("via"));
            if (!viaVal.isArray())
                return setError(error, QStringLiteral("computer_drag via must be an array of waypoints."));
            const auto viaArr = viaVal.toArray();
            if (viaArr.size() > kMaxWaypoints)
                return setError(error, QStringLiteral("computer_drag supports at most 12 waypoints."));
            raw.reserve(viaArr.size() + 2);
            for (const auto &item : viaArr) {
                if (!item.isObject())
                    return setError(error, QStringLiteral("Each computer_drag waypoint must be an object with integer x and y."));
                const auto obj = item.toObject();
                if (obj.size() != 2 || !obj.contains(QStringLiteral("x")) || !obj.contains(QStringLiteral("y")))
                    return setError(error, QStringLiteral("Each computer_drag waypoint must contain only integer x and y."));
                int vx = 0;
                int vy = 0;
                if (!parseStrictInt(obj.value(QStringLiteral("x")), vx, 0, kMaxImageDim - 1)
                    || !parseStrictInt(obj.value(QStringLiteral("y")), vy, 0, kMaxImageDim - 1)) {
                    return setError(error, QStringLiteral("Each computer_drag waypoint must have non-negative integer x and y."));
                }
                raw.append(QPoint(vx, vy));
            }
        }
        raw.append(QPoint(toX, toY));
        out.operation = QStringLiteral("drag");
        out.count = 1;
        out.rawPoints = std::move(raw);
        return true;
    }

    return setError(error, QStringLiteral("Unsupported pointer gesture tool."));
}

bool mapScreenshotPoint(const QPoint &src, const WindowGesture::Geometry &g, QPoint &out) {
    if (src.x() < 0 || src.x() >= g.imageW || src.y() < 0 || src.y() >= g.imageH)
        return false;
    // Pixel-center affine mapping in integer arithmetic avoids rounding outside [0, winW/H).
    const qint64 lx = ((2LL * src.x() + 1LL) * g.winW) / (2LL * g.imageW);
    const qint64 ly = ((2LL * src.y() + 1LL) * g.winH) / (2LL * g.imageH);
    if (lx < 0 || lx >= g.winW || ly < 0 || ly >= g.winH)
        return false;
    out = QPoint(static_cast<int>(lx), static_cast<int>(ly));
    return true;
}

bool buildDragPath(const QVector<QPoint> &logicalAnchors, const WindowGesture::Geometry &g,
                   QVector<QPoint> &out, QString *error) {
    out.clear();
    QVector<QPoint> anchors;
    anchors.reserve(logicalAnchors.size());
    for (const auto &pt : logicalAnchors) {
        if (anchors.isEmpty() || anchors.back() != pt)
            anchors.append(pt);
    }
    if (anchors.size() < 2)
        return setError(error, QStringLiteral("Drag path must span at least two distinct logical points."));

    const int segments = anchors.size() - 1;
    std::vector<double> lengths(static_cast<size_t>(segments), 0.0);
    std::vector<int> steps(static_cast<size_t>(segments), 1);
    double totalLen = 0.0;
    int totalIdealSteps = 0;

    for (int i = 0; i < segments; ++i) {
        const double dx = static_cast<double>(anchors[i + 1].x() - anchors[i].x());
        const double dy = static_cast<double>(anchors[i + 1].y() - anchors[i].y());
        const double len = std::hypot(dx, dy);
        lengths[static_cast<size_t>(i)] = len;
        totalLen += len;
        const int ideal = std::max(1, static_cast<int>(std::ceil(len / kDragStepPx)));
        steps[static_cast<size_t>(i)] = ideal;
        totalIdealSteps += ideal;
    }

    constexpr int maxSteps = kMaxDragPoints - 1;
    if (totalIdealSteps > maxSteps) {
        const int extraBudget = maxSteps - segments;
        std::vector<double> remainders(static_cast<size_t>(segments), 0.0);
        int assigned = 0;
        for (int i = 0; i < segments; ++i) {
            const double exact = totalLen > 0.0 ? (static_cast<double>(extraBudget) * lengths[static_cast<size_t>(i)] / totalLen) : 0.0;
            const int extra = static_cast<int>(std::floor(exact));
            steps[static_cast<size_t>(i)] = 1 + extra;
            remainders[static_cast<size_t>(i)] = exact - static_cast<double>(extra);
            assigned += steps[static_cast<size_t>(i)];
        }
        int leftover = maxSteps - assigned;
        std::vector<int> order(static_cast<size_t>(segments));
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            return remainders[static_cast<size_t>(a)] > remainders[static_cast<size_t>(b)];
        });
        for (int idx = 0; idx < leftover && idx < segments; ++idx)
            steps[static_cast<size_t>(order[static_cast<size_t>(idx)])] += 1;
    }

    const int totalSteps = std::accumulate(steps.begin(), steps.end(), 0);
    out.reserve(std::min(kMaxDragPoints, 1 + totalSteps));
    out.append(anchors.front());

    for (int i = 0; i < segments; ++i) {
        const QPoint a = anchors[i];
        const QPoint b = anchors[i + 1];
        const int n = steps[static_cast<size_t>(i)];
        const double dx = static_cast<double>(b.x() - a.x());
        const double dy = static_cast<double>(b.y() - a.y());
        for (int s = 1; s <= n; ++s) {
            QPoint p;
            if (s == n) {
                p = b;
            } else {
                const double t = static_cast<double>(s) / static_cast<double>(n);
                p = QPoint(a.x() + static_cast<int>(std::lround(dx * t)),
                           a.y() + static_cast<int>(std::lround(dy * t)));
            }
            if (p.x() < 0 || p.x() >= g.winW || p.y() < 0 || p.y() >= g.winH)
                return setError(error, QStringLiteral("Interpolated drag point fell outside window bounds."));
            if (out.back() != p)
                out.append(p);
        }
    }

    if (out.size() < 2 || out.size() > kMaxDragPoints || out.front() != anchors.front() || out.back() != anchors.back())
        return setError(error, QStringLiteral("Could not construct a valid drag path."));
    return true;
}

bool verifyLiveTargetWithGeometry(const WindowDriver::PinnedTarget &pinned, QString &error) {
    const auto proc = WindowDriver::verifyProcess(pinned.pid, &error);
    if (!proc.valid)
        return false;
    if (proc.executable != pinned.executable || proc.startTime != pinned.startTime) {
        error = QStringLiteral("Target process changed before pointer gesture dispatch.");
        return false;
    }

    const auto active = WindowDriver::activeWindow(&error);
    if (active.isEmpty()) {
        if (error.isEmpty())
            error = QStringLiteral("Could not verify active Hyprland window.");
        return false;
    }
    if (!WindowDriver::isSafeWindowMetadata(active, &error))
        return false;

    qint64 activePid = 0;
    if (!parseStrictPid(active.value(QStringLiteral("pid")), activePid) || activePid != pinned.pid
        || active.value(QStringLiteral("address")).toString() != pinned.address
        || active.value(QStringLiteral("class")).toString() != pinned.windowClass
        || active.value(QStringLiteral("title")).toString() != pinned.title
        || (!pinned.initialClass.isEmpty()
            && active.value(QStringLiteral("initialClass")).toString() != pinned.initialClass)
        || (!pinned.initialTitle.isEmpty()
            && active.value(QStringLiteral("initialTitle")).toString() != pinned.initialTitle)
        || WindowDriver::extractStableId(active) != pinned.stableId) {
        error = QStringLiteral("Active target window changed.");
        return false;
    }

    int ax = 0;
    int ay = 0;
    int aw = 0;
    int ah = 0;
    if (!parseExactIntPair(active.value(QStringLiteral("at")), ax, ay, -kMaxWindowCoord, kMaxWindowCoord)
        || !parseExactIntPair(active.value(QStringLiteral("size")), aw, ah, 1, kMaxWindowDim)) {
        error = QStringLiteral("Target window geometry is unavailable.");
        return false;
    }
    if (ax != pinned.winX || ay != pinned.winY || aw != pinned.winW || ah != pinned.winH) {
        error = QStringLiteral("Target window moved or resized.");
        return false;
    }
    return true;
}

} // namespace

QString WindowGesture::stamp(const QJsonObject &screenshot) {
    if (screenshot.contains(QStringLiteral("error")))
        return {};
    const auto encoded = screenshot.value(QStringLiteral("image")).toString();
    if (encoded.isEmpty() || encoded.size() > kMaxScreenshotBase64Chars)
        return {};
    return stamp(QImage::fromData(QByteArray::fromBase64(encoded.toLatin1())));
}

QString WindowGesture::stamp(const QImage &image) {
    if (image.isNull() || image.width() > kMaxImageDim || image.height() > kMaxImageDim)
        return {};
    const QSize cells((image.width() + kCell - 1) / kCell, (image.height() + kCell - 1) / kCell);
    const auto small = image.convertToFormat(QImage::Format_Grayscale8)
                           .scaled(cells, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                           .convertToFormat(QImage::Format_Grayscale8);
    QByteArray levels;
    for (int y = 0; y < cells.height(); ++y)
        levels.append(reinterpret_cast<const char *>(small.constScanLine(y)), cells.width());
    return QStringLiteral("%1x%2:").arg(image.width()).arg(image.height()) + QString::fromLatin1(levels.toBase64());
}

bool WindowGesture::sameAround(const QString &before, const QString &after, const QVector<QPoint> &points) {
    const auto header = before.section(QLatin1Char(':'), 0, 0);
    if (header.isEmpty() || after.section(QLatin1Char(':'), 0, 0) != header)
        return false;
    const int columns = (header.section(QLatin1Char('x'), 0, 0).toInt() + kCell - 1) / kCell;
    const auto a = QByteArray::fromBase64(before.section(QLatin1Char(':'), 1).toLatin1());
    const auto b = QByteArray::fromBase64(after.section(QLatin1Char(':'), 1).toLatin1());
    if (columns < 1 || a.isEmpty() || a.size() != b.size())
        return false;
    const int rows = a.size() / columns;
    for (const auto &point : points)
        for (int y = std::max(0, point.y() / kCell - 1); y <= std::min(rows - 1, point.y() / kCell + 1); ++y)
            for (int x = std::max(0, point.x() / kCell - 2); x <= std::min(columns - 1, point.x() / kCell + 2); ++x)
                if (std::abs(uchar(a[y * columns + x]) - uchar(b[y * columns + x])) > kCellTolerance)
                    return false;
    return true;
}

bool WindowGesture::plan(const QString &tool, const QJsonObject &args, const Geometry &geometry,
                         Plan &out, QString *error) {
    out = {};
    if (!isValidGeometry(geometry, true))
        return setError(error, QStringLiteral("Window or screenshot geometry is invalid."));

    ParsedArgs parsed;
    QString unusedStamp;
    if (!parseGestureArgs(tool, args, false, parsed, unusedStamp, error))
        return false;

    QVector<QPoint> logicalPoints;
    logicalPoints.reserve(parsed.rawPoints.size());
    for (const auto &rawPt : parsed.rawPoints) {
        QPoint mapped;
        if (!mapScreenshotPoint(rawPt, geometry, mapped))
            return setError(error, QStringLiteral("Coordinates are outside the captured screenshot bounds."));
        logicalPoints.append(mapped);
    }

    if (parsed.operation == QLatin1String("drag")) {
        QVector<QPoint> dragPath;
        if (!buildDragPath(logicalPoints, geometry, dragPath, error))
            return false;
        out.operation = parsed.operation;
        out.count = 1;
        out.points = std::move(dragPath);
        return true;
    }

    out.operation = parsed.operation;
    out.count = parsed.count;
    out.points = std::move(logicalPoints);
    return true;
}

QJsonObject WindowGesture::perform(const QJsonObject &window, const QString &tool, const QJsonObject &args) {
    ParsedArgs parsed;
    QString expectedStamp;
    QString error;
    if (!parseGestureArgs(tool, args, true, parsed, expectedStamp, &error))
        return fail(error);

    WindowDriver::PinnedTarget pinned;
    const WindowDriver::PinOptions pinOptions{
        .requireProcessIdentity = true,
        .requireWaylandDisplay = true,
    };
    if (!WindowDriver::pinTarget(window, pinned, &error, pinOptions))
        return fail(error);

    if (!isValidAddress(pinned.address))
        return fail(QStringLiteral("Target window address is invalid."));
    if (!isValidStableId(pinned.stableId))
        return fail(QStringLiteral("Target window requires a valid Hyprland stableId."));
    if (pinned.winW < 1 || pinned.winW > kMaxWindowDim || pinned.winH < 1 || pinned.winH > kMaxWindowDim
        || std::abs(pinned.winX) > kMaxWindowCoord || std::abs(pinned.winY) > kMaxWindowCoord) {
        return fail(QStringLiteral("Target window geometry is unavailable."));
    }

    if (window.contains(QStringLiteral("at"))) {
        int wx = 0;
        int wy = 0;
        if (!parseExactIntPair(window.value(QStringLiteral("at")), wx, wy, -kMaxWindowCoord, kMaxWindowCoord)
            || wx != pinned.winX || wy != pinned.winY) {
            return fail(QStringLiteral("Target window moved since the snapshot."));
        }
    }
    if (window.contains(QStringLiteral("size"))) {
        int ww = 0;
        int wh = 0;
        if (!parseExactIntPair(window.value(QStringLiteral("size")), ww, wh, 1, kMaxWindowDim)
            || ww != pinned.winW || wh != pinned.winH) {
            return fail(QStringLiteral("Target window resized since the snapshot."));
        }
    }

    const auto fresh = WindowCapture::perform(window, QStringLiteral("computer_screenshot"), {{"near_only", true}});
    if (fresh.contains(QStringLiteral("error"))) {
        const auto captureErr = fresh.value(QStringLiteral("error")).toString();
        return fail(captureErr.isEmpty() ? QStringLiteral("Could not capture a fresh screenshot of the target window.")
                                         : captureErr);
    }

    const auto freshStamp = stamp(fresh);
    if (freshStamp.isEmpty())
        return fail(QStringLiteral("Could not verify the fresh window screenshot."));
    if (!sameAround(expectedStamp, freshStamp, parsed.rawPoints))
        return fail(QStringLiteral("That part of the window changed since the last screenshot. Take a fresh screenshot and try again."));

    int imageW = 0;
    int imageH = 0;
    if (!parseStrictInt(fresh.value(QStringLiteral("width")), imageW, 1, kMaxImageDim)
        || !parseStrictInt(fresh.value(QStringLiteral("height")), imageH, 1, kMaxImageDim)) {
        return fail(QStringLiteral("Fresh screenshot dimensions are invalid."));
    }

    if (!verifyLiveTargetWithGeometry(pinned, error))
        return fail(error);

    const Geometry geometry{
        .winX = pinned.winX,
        .winY = pinned.winY,
        .winW = pinned.winW,
        .winH = pinned.winH,
        .imageW = imageW,
        .imageH = imageH,
    };

    Plan gesturePlan;
    if (!plan(tool, args, geometry, gesturePlan, &error))
        return fail(error);

    QList<QPoint> path;
    for (const auto &point : gesturePlan.points)
        path.append(point + QPoint(pinned.winX, pinned.winY));
    const auto picture = QImage::fromData(QByteArray::fromBase64(fresh.value(QStringLiteral("image")).toString().toLatin1()));
    if (ScreenReader::asksForPassword(picture, parsed.rawPoints.first()))
        return fail(QStringLiteral("This window asks for a password. The user has to do this part."));
    const QSize patch(Desktop::patch * imageW / pinned.winW, Desktop::patch * imageH / pinned.winH);
    for (const bool start : {true, false}) {
        const auto pixel = start ? parsed.rawPoints.first() : parsed.rawPoints.last();
        if (Desktop::covered(window, start ? path.first() : path.last(),
                             picture.copy(QRect(pixel - QPoint(patch.width() / 2, patch.height() / 2), patch))))
            return fail(QStringLiteral("Something is covering that spot. Choose another point."));
        if (path.size() == 1)
            break;
    }
    VirtualPointer pointer;
    const bool done = gesturePlan.operation == QLatin1String("drag") ? pointer.drag(path)
        : gesturePlan.operation == QLatin1String("hover") ? pointer.hover(path.first())
                                                          : pointer.click(path.first(), gesturePlan.count);
    if (!done)
        return fail(pointer.error(), pointer.uncertain());

    if (gesturePlan.operation == QLatin1String("drag")) {
        return {
            {QStringLiteral("ok"), true},
            {QStringLiteral("operation"), gesturePlan.operation},
            {QStringLiteral("from_x"), parsed.rawPoints.first().x()},
            {QStringLiteral("from_y"), parsed.rawPoints.first().y()},
            {QStringLiteral("to_x"), parsed.rawPoints.last().x()},
            {QStringLiteral("to_y"), parsed.rawPoints.last().y()},
            {QStringLiteral("points"), static_cast<int>(gesturePlan.points.size())},
        };
    }

    QJsonObject reply{
        {QStringLiteral("ok"), true},
        {QStringLiteral("operation"), gesturePlan.operation},
        {QStringLiteral("x"), parsed.rawPoints.first().x()},
        {QStringLiteral("y"), parsed.rawPoints.first().y()},
    };
    if (gesturePlan.operation == QLatin1String("click"))
        reply.insert(QStringLiteral("count"), gesturePlan.count);
    return reply;
}
