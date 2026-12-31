#include "overlayposition.h"
#include "desktop.h"

#include <LayerShellQt/Window>
#include <QGuiApplication>
#include <QJsonObject>

#include <algorithm>
#include <cmath>

namespace {
constexpr qreal kBubbleWidth = 52.0;
constexpr qreal kBubbleHeight = 54.0;
constexpr QMargins kShadow(19, 16, 19, 16);
// Room for the close button, which sits over the corner of a reply.
constexpr QMargins kReplyCorner(8, 8, 0, 0);
constexpr qreal kEdgeInset = 12.0;
constexpr qreal kPanelGap = 4.0;
constexpr qreal kGap = 8.0;
constexpr qreal kSnapRadius = 40.0;
constexpr qreal kAttachRadius = 48.0;
constexpr qreal kAttachReleaseRadius = 54.0;
constexpr qreal kMaxCoordinate = 100000.0;

constexpr auto kLauncherCenterKey = "launcherCenter";
constexpr auto kDetachedAtKey = "detachedAt";

using Layer = LayerShellQt::Window;

const QStringList &snapPresets() {
    static const QStringList list{"topLeft", "topCenter", "topRight", "bottomLeft", "bottomRight"};
    return list;
}

bool finitePoint(qreal x, qreal y) {
    return std::isfinite(x) && std::isfinite(y)
        && std::abs(x) <= kMaxCoordinate && std::abs(y) <= kMaxCoordinate;
}

std::optional<QPointF> parsePoint(const QJsonValue &value) {
    if (!value.isObject())
        return std::nullopt;
    const auto obj = value.toObject();
    if (!obj.value("x").isDouble() || !obj.value("y").isDouble())
        return std::nullopt;
    const qreal x = obj.value("x").toDouble();
    const qreal y = obj.value("y").toDouble();
    if (!finitePoint(x, y))
        return std::nullopt;
    return QPointF(x, y);
}

QJsonObject encodePoint(const QPointF &point) {
    return {{"x", std::round(point.x())}, {"y", std::round(point.y())}};
}

QPointF clampOrigin(const QPointF &origin, const QSizeF &size, const QRectF &bounds, const QSizeF &screenSize) {
    const qreal minX = bounds.left();
    const qreal maxX = bounds.right() - size.width();
    const qreal x = maxX < minX
        ? std::max<qreal>(0.0, (screenSize.width() - size.width()) / 2.0)
        : std::clamp(origin.x(), minX, maxX);

    const qreal minY = bounds.top();
    const qreal maxY = bounds.bottom() - size.height();
    const qreal y = maxY < minY
        ? std::max<qreal>(0.0, (screenSize.height() - size.height()) / 2.0)
        : std::clamp(origin.y(), minY, maxY);

    return QPointF(std::round(x), std::round(y));
}

QPointF clampBubbleCenter(const QPointF &center, const QRectF &bounds) {
    const qreal halfW = std::min(kBubbleWidth / 2.0, bounds.width() / 2.0);
    const qreal halfH = std::min(kBubbleHeight / 2.0, bounds.height() / 2.0);
    return QPointF(
        std::clamp(center.x(), bounds.left() + halfW, bounds.right() - halfW),
        std::clamp(center.y(), bounds.top() + halfH, bounds.bottom() - halfH));
}

QPointF presetBubbleCenter(const QString &preset, const QRectF &bounds) {
    const qreal halfW = std::min(kBubbleWidth / 2.0, bounds.width() / 2.0);
    const qreal halfH = std::min(kBubbleHeight / 2.0, bounds.height() / 2.0);
    const qreal x = preset.endsWith("Left") ? bounds.left() + halfW
        : preset.endsWith("Right") ? bounds.right() - halfW : bounds.center().x();
    const qreal y = preset.startsWith("bottom") ? bounds.bottom() - halfH : bounds.top() + halfH;
    return QPointF(x, y);
}

QRectF bubbleAt(const QPointF &center) {
    return QRectF(std::round(center.x() - kBubbleWidth / 2.0), std::round(center.y() - kBubbleHeight / 2.0),
        kBubbleWidth, kBubbleHeight);
}

QSizeF replySize(const QWindow *window) {
    return window && window->width() > kReplyCorner.left() && window->height() > kReplyCorner.top()
        ? QSizeF(window->size().shrunkBy(kReplyCorner)) : QSizeF(1.0, 1.0);
}

QRectF anchoredAt(const QPointF &anchor, const QSizeF &size, const QSizeF &screenSize, const QRectF &bounds) {
    const QPointF origin(anchor.x() - size.width() / 2.0, anchor.y() <= bounds.center().y() ? anchor.y() : anchor.y() - size.height());
    return QRectF(clampOrigin(origin, size, bounds, screenSize), size);
}

QPointF anchorOf(const QRectF &rect, const QRectF &bounds) {
    return QPointF(std::round(rect.center().x()), std::round(rect.center().y() <= bounds.center().y() ? rect.top() : rect.bottom()));
}

QSizeF windowSize(const QWindow *window) {
    return window && window->width() > 0 && window->height() > 0 ? QSizeF(window->size()) : QSizeF(1.0, 1.0);
}

}

OverlayPosition::OverlayPosition(Settings &settings, bool offscreen, QObject *parent)
    : QObject(parent), m_settings(settings), m_offscreen(offscreen) {
    m_coalesceTimer.setSingleShot(true);
    m_coalesceTimer.setInterval(0);
    connect(&m_coalesceTimer, &QTimer::timeout, this, &OverlayPosition::flushDrag);

    m_commitTimer.setSingleShot(true);
    connect(&m_commitTimer, &QTimer::timeout, this, [this] { m_awaitingCommit = false; });

    connect(&m_settings, &Settings::changed, this, [this] {
        if (!m_saving && m_dragTarget == DragNone)
            loadFromSettings();
    });

    if (qGuiApp) {
        connect(qGuiApp, &QGuiApplication::screenAdded, this, &OverlayPosition::updateLayout);
        connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this](QScreen *removed) {
            if (m_screen == removed)
                watchScreen(nullptr);
            updateLayout();
        });
        connect(qGuiApp, &QGuiApplication::primaryScreenChanged, this, [this] {
            if (!m_bubble || !m_bubble->screen())
                watchScreen(qGuiApp->primaryScreen());
            updateLayout();
        });
        watchScreen(qGuiApp->primaryScreen());
    }

    loadFromSettings();
}

void OverlayPosition::attach(QWindow *bubble, QWindow *panel, QWindow *reply) {
    if (m_dragTarget != DragNone)
        cancelDrag();
    for (const auto &window : {m_bubble, m_panel, m_reply.window})
        if (window)
            disconnect(window, nullptr, this, nullptr);

    m_bubble = bubble;
    if (m_bubble)
        m_bubble->setMask(QRect(kShadow.left(), kShadow.top(), int(kBubbleWidth), int(kBubbleHeight)));
    m_panel = panel;
    m_reply = {reply, {}, {}};
    for (const auto &window : {m_bubble, m_panel, m_reply.window})
        watchWindow(window);

    if (m_bubble && m_bubble->screen())
        watchScreen(m_bubble->screen());
    else if (qGuiApp)
        watchScreen(qGuiApp->primaryScreen());

    updateLayout();
}

void OverlayPosition::prepareLayer(QWindow *window, const QString &scope) {
    auto *surface = Layer::get(window);
    surface->setScope(scope);
    surface->setLayer(Layer::LayerOverlay);
    surface->setAnchors(Layer::Anchors(Layer::AnchorTop) | Layer::AnchorLeft);
    surface->setExclusiveZone(-1);
    surface->setActivateOnShow(false);
    surface->setKeyboardInteractivity(Layer::KeyboardInteractivityNone);
}

void OverlayPosition::addReply(QWindow *window) {
    if (!window)
        return;
    if (!m_offscreen)
        prepareLayer(window, "hexpert");
    if (m_bubble && m_bubble->screen())
        window->setScreen(m_bubble->screen());
    m_earlier.append({window, {}, std::exchange(m_reply.spot, std::nullopt)});
    watchWindow(window);
    updateLayout();
}

void OverlayPosition::removeReply(QWindow *window, bool returns) {
    if (m_dragged == window)
        cancelDrag();
    m_earlier.removeIf([&](const Reply &reply) {
        if (reply.window != window)
            return false;
        if (returns)
            m_reply.spot = reply.spot;
        return true;
    });
    if (window)
        disconnect(window, nullptr, this, nullptr);
    updateLayout();
}

void OverlayPosition::coverReply(QWindow *window) {
    m_covered = window;
    updateLayout();
}

QRectF OverlayPosition::replyRect(const QWindow *window) const {
    for (const auto &reply : m_earlier)
        if (reply.window == window)
            return reply.rect;
    return m_reply.rect;
}

void OverlayPosition::watchWindow(QWindow *window) {
    if (!window)
        return;
    connect(window, &QWindow::widthChanged, this, &OverlayPosition::updateLayout);
    connect(window, &QWindow::heightChanged, this, &OverlayPosition::updateLayout);
    connect(window, &QWindow::visibleChanged, this, [this, window](bool visible) {
        if (visible && window == m_bubble) {
            m_hiddenByWorkspace = false;
            if (!m_allSpaces && m_screen && !m_offscreen)
                m_workspace = Desktop::workspace(m_screen->name());
        }
        if (!visible && ((m_dragTarget == DragBubble && window == m_bubble)
                || (m_dragTarget == DragReply && window == m_dragged))) {
            cancelDrag();
            return;
        }
        if (visible || window != m_bubble)
            updateLayout();
    });
    connect(window, &QWindow::screenChanged, this, [this, window](QScreen *screen) {
        if (window == m_bubble) {
            watchScreen(screen);
            m_workspace = 0;
            for (const auto &reply : std::as_const(m_earlier))
                if (reply.window && reply.window->screen() != screen)
                    reply.window->setScreen(screen);
            refreshWorkspace();
        }
        updateLayout();
    });
}

void OverlayPosition::watchScreen(QScreen *screen) {
    if (m_screen == screen)
        return;
    if (m_screen)
        disconnect(m_screen, nullptr, this, nullptr);
    m_screen = screen;
    if (!m_screen)
        return;
    connect(m_screen, &QScreen::geometryChanged, this, &OverlayPosition::refreshBounds);
    connect(m_screen, &QScreen::availableGeometryChanged, this, &OverlayPosition::refreshBounds);
    refreshBounds();
}

void OverlayPosition::setShown(bool visible) {
    m_hiddenByWorkspace = false;
    if (m_bubble)
        m_bubble->setVisible(visible);
}

void OverlayPosition::refreshWorkspace() {
    if (!m_bubble || !m_screen || m_offscreen)
        return;
    if (m_allSpaces) {
        if (m_hiddenByWorkspace)
            setShown(true);
        return;
    }
    const auto current = Desktop::workspace(m_screen->name());
    if (!current)
        return;
    if (!m_workspace)
        m_workspace = current;
    if (m_workspace != current && m_bubble->isVisible()) {
        m_hiddenByWorkspace = true;
        m_bubble->hide();
    } else if (m_workspace == current && m_hiddenByWorkspace)
        setShown(true);
}

void OverlayPosition::refreshBounds() {
    if (!m_offscreen && m_screen)
        m_reserved = Desktop::reserved(m_screen->name());
    updateLayout();
}

void OverlayPosition::loadFromSettings() {
    const bool allSpaces = m_settings.data()["allSpaces"].toBool(true);
    if (m_allSpaces != allSpaces) {
        m_allSpaces = allSpaces;
        m_workspace = 0;
        refreshWorkspace();
    }
    const auto launcher = parsePoint(m_settings.data().value(kLauncherCenterKey));
    const auto detached = parsePoint(m_settings.data().value(kDetachedAtKey));
    m_preset = m_settings.position();
    m_customBubble = launcher.has_value();
    if (launcher)
        m_bubbleCenter = *launcher;
    m_detached = detached.has_value();
    if (detached)
        m_detachedAnchor = *detached;
    updateLayout();
}

void OverlayPosition::beginBubbleDrag(qreal localX, qreal localY) {
    beginDrag(DragBubble, localX, localY);
}

void OverlayPosition::beginReplyDrag(qreal localX, qreal localY, QWindow *window) {
    if (m_dragTarget != DragNone)
        cancelDrag();
    m_dragged = window ? window : m_reply.window.data();
    beginDrag(DragReply, localX, localY);
}

void OverlayPosition::beginDrag(DragTarget target, qreal localX, qreal localY) {
    if (!finitePoint(localX, localY))
        return;
    if (m_dragTarget != DragNone)
        cancelDrag();

    const QSizeF screenSize = currentScreenSize();
    const QRectF bounds = currentBounds(screenSize);
    if (m_bubbleRect.isEmpty() || (target == DragReply && dragged().rect.isEmpty()))
        updateLayout();

    m_dragTarget = target;
    m_grabPoint = QPointF(localX, localY);
    m_pendingLocal = m_grabPoint;
    m_hasPendingLocal = false;
    m_awaitingCommit = false;
    m_dragMoved = false;
    m_coalesceTimer.stop();
    m_commitTimer.stop();

    m_savedCustomBeforeDrag = m_customBubble;
    m_savedCenterBeforeDrag = m_bubbleCenter;
    m_savedDetachedBeforeDrag = m_detached;
    m_savedDetachedAnchorBeforeDrag = m_detachedAnchor;
    m_savedSpotBeforeDrag = dragged().spot;

    if (target == DragBubble) {
        m_bubbleCenter = clampBubbleCenter(m_bubbleRect.center(), bounds);
        m_snapTarget = matchingSnapPreset(m_bubbleCenter, bounds);
        m_willAttach = false;
    } else {
        m_snapTarget.clear();
        m_willAttach = !m_detached && !dragged().spot;
    }

    emit draggingChanged();
}

void OverlayPosition::updateDrag(qreal localX, qreal localY) {
    if (m_dragTarget == DragNone || !finitePoint(localX, localY))
        return;
    const QPointF point(localX, localY);
    if (m_offscreen) {
        applyDragDelta(point - m_grabPoint);
        return;
    }
    // Wait one compositor frame after moving margins so pre-commit Wayland motion events aren't double-counted.
    if (m_awaitingCommit)
        return;
    m_pendingLocal = point;
    m_hasPendingLocal = true;
    if (!m_coalesceTimer.isActive())
        m_coalesceTimer.start();
}

void OverlayPosition::flushDrag() {
    if (m_dragTarget == DragNone)
        return;
    if (m_hasPendingLocal) {
        const QPointF delta = m_pendingLocal - m_grabPoint;
        m_hasPendingLocal = false;
        applyDragDelta(delta);
    }
}

void OverlayPosition::applyDragDelta(const QPointF &delta) {
    if (m_dragTarget == DragNone)
        return;
    if (!m_dragMoved && std::hypot(delta.x(), delta.y()) <= 0.5)
        return;
    m_dragMoved = true;

    const QSizeF screenSize = currentScreenSize();
    const QRectF bounds = currentBounds(screenSize);
    bool stateChanged = false;
    bool cueChanged = false;

    if (m_dragTarget == DragBubble) {
        const QPointF nextCenter = clampBubbleCenter(m_bubbleRect.center() + delta, bounds);
        const QRectF nextRect = bubbleAt(nextCenter);
        const QString nextSnap = matchingSnapPreset(nextCenter, bounds);

        if (nextSnap != m_snapTarget) {
            m_snapTarget = nextSnap;
            cueChanged = true;
        }
        m_bubbleCenter = nextCenter;
        if (nextRect != m_bubbleRect) {
            m_bubbleRect = nextRect;
            applyLayer(m_bubble, m_bubbleRect.marginsAdded(kShadow), true);
            applyPanelGeometry(screenSize, bounds);
            stateChanged = true;
        }
        if (!m_detached && m_reply.window) {
            applyReplyGeometry(screenSize, bounds);
            stateChanged = true;
        }
    } else {
        auto &reply = dragged();
        const QSizeF size = replySize(reply.window);
        const QRectF freeRect(clampOrigin(reply.rect.topLeft() + delta, size, bounds, screenSize), size);

        const auto replies = stack(reply.window);
        bool attachBelow = m_panelBelow;
        const QRectF attachTarget = stackRects(replies, screenSize, bounds, replies.size() == 1, &attachBelow)[replies.indexOf(&reply)];
        const qreal edgeDist = attachBelow
            ? (freeRect.top() - attachTarget.top())
            : (freeRect.bottom() - attachTarget.bottom());
        const qreal dist = std::hypot(freeRect.center().x() - attachTarget.center().x(), edgeDist);
        const qreal threshold = m_willAttach ? kAttachReleaseRadius : kAttachRadius;
        const bool nextWillAttach = dist <= threshold;

        if (nextWillAttach != m_willAttach) {
            m_willAttach = nextWillAttach;
            cueChanged = true;
        }
        const QRectF nextRect = nextWillAttach ? attachTarget : freeRect;
        const bool nextReplyBelow = nextWillAttach ? attachBelow : (nextRect.center().y() <= bounds.center().y());
        if (reply.window == m_reply.window && nextReplyBelow != m_replyBelow) {
            m_replyBelow = nextReplyBelow;
            stateChanged = true;
        }
        if (nextRect != reply.rect) {
            reply.rect = nextRect;
            placeReply(reply, true);
            stateChanged = true;
        }
    }

    if (cueChanged)
        emit draggingChanged();
    if (stateChanged)
        emit changed();
}

void OverlayPosition::endDrag() {
    finishDrag(true);
}

void OverlayPosition::cancelDrag() {
    finishDrag(false);
}

void OverlayPosition::finishDrag(bool commit) {
    if (m_dragTarget == DragNone)
        return;

    m_coalesceTimer.stop();
    if (commit && m_hasPendingLocal)
        flushDrag();
    // Wayland button releases carry no coordinates and can race the last surface commit.
    if (commit && !m_offscreen && m_screen) {
        if (const auto drop = Desktop::dropPoint()) {
            const auto rect = m_dragTarget == DragBubble ? m_bubbleRect : dragged().rect.marginsAdded(kReplyCorner);
            applyDragDelta(*drop - m_screen->geometry().topLeft() - rect.topLeft() - m_grabPoint);
        }
    }

    const DragTarget target = m_dragTarget;
    const bool moved = m_dragMoved;
    const bool attachOnDrop = m_willAttach;

    m_dragTarget = DragNone;
    m_hasPendingLocal = false;
    m_awaitingCommit = false;
    m_commitTimer.stop();
    m_dragMoved = false;
    m_snapTarget.clear();
    m_willAttach = false;

    if (!commit || !moved) {
        m_customBubble = m_savedCustomBeforeDrag;
        m_bubbleCenter = m_savedCenterBeforeDrag;
        m_detached = m_savedDetachedBeforeDrag;
        m_detachedAnchor = m_savedDetachedAnchorBeforeDrag;
        if (target == DragReply)
            dragged().spot = m_savedSpotBeforeDrag;
        emit draggingChanged();
        updateLayout();
        return;
    }

    const QSizeF screenSize = currentScreenSize();
    const QRectF bounds = currentBounds(screenSize);

    m_saving = true;
    if (target == DragBubble) {
        const QPointF center = clampBubbleCenter(m_bubbleRect.center(), bounds);
        const QString snapped = matchingSnapPreset(center, bounds);
        if (!snapped.isEmpty()) {
            m_preset = snapped;
            m_customBubble = false;
            m_settings.setValue("position", snapped);
        } else {
            const QPointF rounded(std::round(center.x()), std::round(center.y()));
            m_customBubble = true;
            m_bubbleCenter = rounded;
            m_settings.setValue(kLauncherCenterKey, encodePoint(rounded));
        }
    } else {
        auto &reply = dragged();
        const auto anchor = anchorOf(QRectF(clampOrigin(reply.rect.topLeft(), reply.rect.size(), bounds, screenSize), reply.rect.size()), bounds);
        // Only the newest reply on its own decides where later ones open.
        if (reply.window != m_reply.window || stack(reply.window).size() > 1) {
            reply.spot = attachOnDrop ? std::nullopt : std::optional(anchor);
        } else {
            reply.spot.reset();
            m_detached = !attachOnDrop;
            if (m_detached)
                m_detachedAnchor = anchor;
            m_settings.setValue(kDetachedAtKey, m_detached ? QJsonValue(encodePoint(anchor)) : QJsonValue::Null);
        }
    }
    m_saving = false;

    emit draggingChanged();
    updateLayout();
}

void OverlayPosition::updateLayout() {
    if (m_dragTarget != DragNone)
        return;
    const QSizeF screenSize = currentScreenSize();
    const QRectF bounds = currentBounds(screenSize);

    const bool oldBelow = m_panelBelow;
    const bool oldReplyBelow = m_replyBelow;
    const QRectF oldBubble = m_bubbleRect;
    const QRectF oldPanel = m_panelRect;
    QList<QRectF> oldReplies{m_reply.rect};
    for (const auto &reply : std::as_const(m_earlier))
        oldReplies.append(reply.rect);

    applyBubbleGeometry(bounds);
    applyPanelGeometry(screenSize, bounds);
    applyReplyGeometry(screenSize, bounds);

    QList<QRectF> replies{m_reply.rect};
    for (const auto &reply : std::as_const(m_earlier))
        replies.append(reply.rect);
    if (oldBelow != m_panelBelow || oldReplyBelow != m_replyBelow
        || oldBubble != m_bubbleRect || oldPanel != m_panelRect || oldReplies != replies) {
        emit changed();
    }
}

void OverlayPosition::applyBubbleGeometry(const QRectF &bounds) {
    m_bubbleRect = bubbleAt(m_customBubble ? clampBubbleCenter(m_bubbleCenter, bounds)
                                           : presetBubbleCenter(m_preset, bounds));
    applyLayer(m_bubble, m_bubbleRect.marginsAdded(kShadow), false);
}

void OverlayPosition::applyPanelGeometry(const QSizeF &screenSize, const QRectF &bounds) {
    const QSizeF size = windowSize(m_panel);
    m_panelBelow = m_bubbleRect.center().y() <= bounds.center().y();
    const QPointF origin(m_bubbleRect.center().x() - size.width() / 2.0,
        m_panelBelow ? m_bubbleRect.bottom() + kPanelGap : m_bubbleRect.top() - kPanelGap - size.height());
    m_panelRect = QRectF(clampOrigin(origin, size, bounds, screenSize), size);
    applyLayer(m_panel, m_panelRect, false);
}

OverlayPosition::Reply &OverlayPosition::dragged() {
    for (auto &reply : m_earlier)
        if (reply.window == m_dragged)
            return reply;
    return m_reply;
}

QList<OverlayPosition::Reply *> OverlayPosition::stack(const QWindow *including) {
    QList<Reply *> replies;
    for (auto &reply : m_earlier)
        if (reply.window && reply.window->isVisible() && (!reply.spot || reply.window == including))
            replies.append(&reply);
    if (m_reply.window && !m_covered && (!m_reply.spot || m_reply.window == including))
        replies.append(&m_reply);
    return replies;
}

// The first reply hangs from the bubble or from where the user left it, and the others follow, starting a new column
// where the screen ends.
QList<QRectF> OverlayPosition::stackRects(const QList<Reply *> &stack, const QSizeF &screenSize, const QRectF &bounds,
    bool attached, bool *belowOut) const {
    QList<QRectF> rects;
    bool below = m_panelBelow;
    QRectF column;
    for (const auto *reply : stack) {
        const auto size = replySize(reply->window);
        if (rects.isEmpty()) {
            if (m_detached && !attached) {
                below = m_detachedAnchor.y() <= bounds.center().y();
                rects.append(anchoredAt(m_detachedAnchor, size, screenSize, bounds));
            } else
                rects.append(attachedReplyRect(size, screenSize, bounds, &below));
            column = rects.first();
            continue;
        }
        const auto &last = rects.last();
        QPointF origin(last.center().x() - size.width() / 2.0, below ? last.bottom() + kGap : last.top() - kGap - size.height());
        const bool fits = below ? origin.y() + size.height() <= bounds.bottom() : origin.y() >= bounds.top();
        if (!fits) {
            origin.setX(column.center().x() > bounds.center().x() ? column.left() - kGap - size.width() : column.right() + kGap);
            origin.setY(below ? column.top() : column.bottom() - size.height());
        }
        const QRectF rect(clampOrigin(origin, size, bounds, screenSize), size);
        column = fits ? column.united(rect) : rect;
        rects.append(rect);
    }
    if (belowOut)
        *belowOut = below;
    return rects;
}

void OverlayPosition::placeReply(Reply &reply, bool dragging) {
    if (!reply.window)
        return;
    // The empty strip around the corner lets clicks through, except where the close button appears.
    const QRect window(QPoint(), reply.window->size());
    if (!m_offscreen)
        reply.window->setMask(QRegion(window.marginsRemoved(kReplyCorner)) + QRect(0, 0, 22, 22));
    applyLayer(reply.window, reply.rect.marginsAdded(kReplyCorner), dragging);
}

void OverlayPosition::applyReplyGeometry(const QSizeF &screenSize, const QRectF &bounds) {
    const auto replies = stack();
    const auto rects = stackRects(replies, screenSize, bounds, false, &m_replyBelow);
    for (int i = 0; i < replies.size(); ++i)
        replies[i]->rect = rects[i];
    const auto settle = [&](Reply &reply) {
        if (reply.spot)
            reply.rect = anchoredAt(*reply.spot, replySize(reply.window), screenSize, bounds);
        placeReply(reply, false);
    };
    for (auto &reply : m_earlier)
        settle(reply);
    if (m_covered)
        m_reply.rect = replyRect(m_covered);
    settle(m_reply);
}

void OverlayPosition::applyLayer(QWindow *window, const QRectF &rect, bool dragging) {
    if (!window)
        return;
    if (m_offscreen) {
        window->setPosition(rect.topLeft().toPoint());
        return;
    }
    auto *layer = Layer::get(window);
    if (!layer)
        return;
    const QMargins margins(qRound(rect.x()), qRound(rect.y()), 0, 0);
    if (layer->margins() != margins) {
        layer->setMargins(margins);
        if (window->isVisible())
            window->requestUpdate();
        if (dragging) {
            m_awaitingCommit = true;
            m_commitTimer.start(frameCooldownMs());
        }
    }
}

QSizeF OverlayPosition::currentScreenSize() const {
    QScreen *screen = m_bubble && m_bubble->screen() ? m_bubble->screen() : m_screen.data();
    if (!screen && qGuiApp)
        screen = qGuiApp->primaryScreen();
    if (!screen)
        return QSizeF(1280.0, 720.0);
    const auto size = screen->geometry().size();
    return size.width() > 0 && size.height() > 0 ? QSizeF(size) : QSizeF(1280.0, 720.0);
}

QRectF OverlayPosition::currentBounds(const QSizeF &screenSize) const {
    const QRectF screen(QPointF{}, screenSize);
    auto area = screen.marginsRemoved(m_reserved);
    if (area.width() < kBubbleWidth || area.height() < kBubbleHeight)
        area = screen;
    const qreal inset = std::min(kEdgeInset, std::min(area.width(), area.height()) / 8.0);
    return area.adjusted(inset, inset, -inset, -inset);
}

bool OverlayPosition::covers(const QPoint &at) const {
    if (!m_screen || !m_bubble || !m_bubble->isVisible())
        return false;
    const QPointF point = at - m_screen->geometry().topLeft();
    const auto over = [&](const Reply &reply) { return reply.window && reply.window->isVisible() && reply.rect.contains(point); };
    return overlayRect().contains(point) || over(m_reply) || std::any_of(m_earlier.begin(), m_earlier.end(), over);
}

QRectF OverlayPosition::overlayRect() const {
    return m_panel && m_panel->isVisible() ? m_bubbleRect.united(m_panelRect) : m_bubbleRect;
}

QRectF OverlayPosition::attachedReplyRect(const QSizeF &replySize, const QSizeF &screenSize,
    const QRectF &bounds, bool *belowOut) const {
    const QRectF overlay = overlayRect();
    const qreal gap = m_panel && m_panel->isVisible() ? kGap : kPanelGap;
    const qreal spaceBelow = bounds.bottom() - (overlay.bottom() + gap);
    const qreal spaceAbove = (overlay.top() - gap) - bounds.top();

    bool below = m_panelBelow;
    if (below) {
        if (replySize.height() > spaceBelow && spaceAbove > spaceBelow)
            below = false;
    } else {
        if (replySize.height() > spaceAbove && spaceBelow > spaceAbove)
            below = true;
    }
    if (belowOut)
        *belowOut = below;

    const qreal anchorX = m_bubbleRect.center().x();
    qreal x = anchorX - replySize.width() / 2.0;
    qreal y = below ? (overlay.bottom() + gap) : (overlay.top() - gap - replySize.height());

    // On very short screens where reply fits neither above nor below, slide beside the overlay if room exists.
    if (replySize.height() > spaceBelow && replySize.height() > spaceAbove) {
        const qreal leftX = overlay.left() - gap - replySize.width();
        const qreal rightX = overlay.right() + gap;
        const bool fitsLeft = leftX >= bounds.left();
        const bool fitsRight = rightX + replySize.width() <= bounds.right();
        if (anchorX > bounds.center().x() && fitsLeft) {
            x = leftX;
            y = overlay.top();
        } else if (fitsRight) {
            x = rightX;
            y = overlay.top();
        } else if (fitsLeft) {
            x = leftX;
            y = overlay.top();
        }
    }

    return QRectF(clampOrigin(QPointF(x, y), replySize, bounds, screenSize), replySize);
}

QString OverlayPosition::matchingSnapPreset(const QPointF &bubbleCenter, const QRectF &bounds) const {
    QString best;
    qreal bestDist = kSnapRadius;
    for (const QString &preset : snapPresets()) {
        const QPointF target = presetBubbleCenter(preset, bounds);
        const qreal dist = std::hypot(bubbleCenter.x() - target.x(), bubbleCenter.y() - target.y());
        if (dist <= bestDist) {
            bestDist = dist;
            best = preset;
        }
    }
    return best;
}

int OverlayPosition::frameCooldownMs() const {
    QScreen *screen = m_bubble && m_bubble->screen() ? m_bubble->screen() : m_screen.data();
    const qreal hz = screen && screen->refreshRate() >= 24.0 ? screen->refreshRate() : 60.0;
    return std::clamp(static_cast<int>(std::ceil(1000.0 / hz)) + 2, 8, 20);
}
