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
constexpr qreal kEdgeInset = 12.0;
constexpr qreal kGap = 8.0;
constexpr qreal kSnapRadius = 40.0;
constexpr qreal kAttachRadius = 48.0;
constexpr qreal kAttachReleaseRadius = 54.0;
constexpr qreal kEdgeAlignThreshold = 180.0;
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

void OverlayPosition::attach(QWindow *bubble, QWindow *reply) {
    if (m_dragTarget != DragNone)
        cancelDrag();
    if (m_bubble)
        disconnect(m_bubble, nullptr, this, nullptr);
    if (m_reply)
        disconnect(m_reply, nullptr, this, nullptr);

    m_bubble = bubble;
    m_reply = reply;
    watchWindow(m_bubble);
    watchWindow(m_reply);

    if (m_bubble && m_bubble->screen())
        watchScreen(m_bubble->screen());
    else if (qGuiApp)
        watchScreen(qGuiApp->primaryScreen());

    updateLayout();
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
                || (m_dragTarget == DragReply && window == m_reply))) {
            cancelDrag();
            return;
        }
        if (visible)
            updateLayout();
    });
    connect(window, &QWindow::screenChanged, this, [this, window](QScreen *screen) {
        if (window == m_bubble) {
            watchScreen(screen);
            m_workspace = 0;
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

void OverlayPosition::setCenter(qreal x, qreal y) {
    if (!finitePoint(x, y))
        return;
    const QPointF next(std::max<qreal>(0.0, x), std::max<qreal>(0.0, y));
    if (m_hasLocalCenter && std::abs(next.x() - m_localCenter.x()) < 0.01
        && std::abs(next.y() - m_localCenter.y()) < 0.01)
        return;
    m_hasLocalCenter = true;
    m_localCenter = next;
    if (m_dragTarget == DragNone)
        updateLayout();
}

void OverlayPosition::beginBubbleDrag(qreal localX, qreal localY) {
    beginDrag(DragBubble, localX, localY);
}

void OverlayPosition::beginReplyDrag(qreal localX, qreal localY) {
    beginDrag(DragReply, localX, localY);
}

void OverlayPosition::beginDrag(DragTarget target, qreal localX, qreal localY) {
    if (!finitePoint(localX, localY))
        return;
    if (m_dragTarget != DragNone)
        cancelDrag();

    const QSizeF screenSize = currentScreenSize();
    const QRectF bounds = currentBounds(screenSize);
    if (m_bubbleRect.isEmpty() || (target == DragReply && m_replyRect.isEmpty()))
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

    if (target == DragBubble) {
        const QPointF center = m_bubbleRect.topLeft() + effectiveLocalCenter(bubbleWindowSize());
        m_bubbleCenter = clampBubbleCenter(center, bounds);
        m_snapTarget = matchingSnapPreset(m_bubbleCenter, bounds);
        m_willAttach = false;
    } else {
        m_snapTarget.clear();
        m_willAttach = !m_detached;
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
        const QSizeF size = bubbleWindowSize();
        const QPointF nextOrigin = clampOrigin(m_bubbleRect.topLeft() + delta, size, bounds, screenSize);
        const QRectF nextRect(nextOrigin, size);
        const QPointF nextCenter = clampBubbleCenter(nextOrigin + effectiveLocalCenter(size), bounds);
        const QString nextSnap = matchingSnapPreset(nextCenter, bounds);

        if (nextSnap != m_snapTarget) {
            m_snapTarget = nextSnap;
            cueChanged = true;
        }
        m_bubbleCenter = nextCenter;
        if (nextRect != m_bubbleRect) {
            m_bubbleRect = nextRect;
            applyLayer(m_bubble, m_bubbleRect, true);
            stateChanged = true;
        }
        if (!m_detached && m_reply) {
            applyReplyGeometry(screenSize, bounds);
            stateChanged = true;
        }
    } else {
        const QSizeF size = replyWindowSize();
        const QPointF baseOrigin = m_replyRect.topLeft();
        const QPointF freeOrigin = clampOrigin(baseOrigin + delta, size, bounds, screenSize);
        const QRectF freeRect(freeOrigin, size);

        bool attachBelow = m_panelBelow;
        const QRectF attachTarget = attachedReplyRect(size, screenSize, bounds, &attachBelow);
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
        if (nextReplyBelow != m_replyBelow) {
            m_replyBelow = nextReplyBelow;
            stateChanged = true;
        }
        if (nextRect != m_replyRect) {
            m_replyRect = nextRect;
            applyLayer(m_reply, m_replyRect, true);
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
            const auto rect = m_dragTarget == DragBubble ? m_bubbleRect : m_replyRect;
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
        emit draggingChanged();
        updateLayout();
        return;
    }

    const QSizeF screenSize = currentScreenSize();
    const QRectF bounds = currentBounds(screenSize);

    m_saving = true;
    if (target == DragBubble) {
        const QPointF center = clampBubbleCenter(
            m_bubbleRect.topLeft() + effectiveLocalCenter(bubbleWindowSize()), bounds);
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
        if (attachOnDrop) {
            m_detached = false;
            m_settings.setValue(kDetachedAtKey, QJsonValue::Null);
        } else {
            const QRectF clamped(clampOrigin(m_replyRect.topLeft(), m_replyRect.size(), bounds, screenSize),
                m_replyRect.size());
            const bool topAnchored = clamped.center().y() <= bounds.center().y();
            const QPointF anchor(std::round(clamped.center().x()),
                std::round(topAnchored ? clamped.top() : clamped.bottom()));
            m_detached = true;
            m_detachedAnchor = anchor;
            m_settings.setValue(kDetachedAtKey, encodePoint(anchor));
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
    const int oldAlign = m_horizontalAlignment;
    const QRectF oldBubble = m_bubbleRect;
    const QRectF oldReply = m_replyRect;

    applyBubbleGeometry(screenSize, bounds);
    applyReplyGeometry(screenSize, bounds);

    if (oldBelow != m_panelBelow || oldReplyBelow != m_replyBelow || oldAlign != m_horizontalAlignment
        || oldBubble != m_bubbleRect || oldReply != m_replyRect) {
        emit changed();
    }
}

void OverlayPosition::applyBubbleGeometry(const QSizeF &screenSize, const QRectF &bounds) {
    const QSizeF size = bubbleWindowSize();
    const QPointF localCenter = effectiveLocalCenter(size);

    QPointF center;
    if (m_customBubble) {
        center = clampBubbleCenter(m_bubbleCenter, bounds);
        m_panelBelow = center.y() <= bounds.center().y();
        const qreal edgeThreshold = std::min<qreal>(kEdgeAlignThreshold, bounds.width() * 0.25);
        if (center.x() - bounds.left() < edgeThreshold && center.x() < bounds.center().x())
            m_horizontalAlignment = Qt::AlignLeft;
        else if (bounds.right() - center.x() < edgeThreshold && center.x() > bounds.center().x())
            m_horizontalAlignment = Qt::AlignRight;
        else
            m_horizontalAlignment = Qt::AlignHCenter;
    } else {
        center = presetBubbleCenter(m_preset, bounds);
        m_panelBelow = !m_preset.startsWith("bottom");
        m_horizontalAlignment = m_preset.endsWith("Left") ? Qt::AlignLeft
            : m_preset.endsWith("Right") ? Qt::AlignRight : Qt::AlignHCenter;
    }

    const QPointF origin = clampOrigin(center - localCenter, size, bounds, screenSize);
    m_bubbleRect = QRectF(origin, size);
    applyLayer(m_bubble, m_bubbleRect, false);
}

void OverlayPosition::applyReplyGeometry(const QSizeF &screenSize, const QRectF &bounds) {
    const QSizeF size = replyWindowSize();
    if (m_detached) {
        const bool topAnchored = m_detachedAnchor.y() <= bounds.center().y();
        m_replyBelow = topAnchored;
        const QPointF candidate(
            m_detachedAnchor.x() - size.width() / 2.0,
            topAnchored ? m_detachedAnchor.y() : m_detachedAnchor.y() - size.height());
        m_replyRect = QRectF(clampOrigin(candidate, size, bounds, screenSize), size);
    } else {
        m_replyRect = attachedReplyRect(size, screenSize, bounds, &m_replyBelow);
    }

    applyLayer(m_reply, m_replyRect, false);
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

QSizeF OverlayPosition::bubbleWindowSize() const {
    if (m_bubble && m_bubble->width() > 0 && m_bubble->height() > 0)
        return QSizeF(m_bubble->width(), m_bubble->height());
    return QSizeF(kBubbleWidth, kBubbleHeight);
}

QSizeF OverlayPosition::replyWindowSize() const {
    if (m_reply && m_reply->width() > 0 && m_reply->height() > 0)
        return QSizeF(m_reply->width(), m_reply->height());
    return QSizeF(1.0, 1.0);
}

QPointF OverlayPosition::effectiveLocalCenter(const QSizeF &windowSize) const {
    if (!m_hasLocalCenter)
        return QPointF(windowSize.width() / 2.0, windowSize.height() / 2.0);
    return QPointF(
        std::clamp(m_localCenter.x(), 0.0, windowSize.width()),
        std::clamp(m_localCenter.y(), 0.0, windowSize.height()));
}

QRectF OverlayPosition::attachedReplyRect(const QSizeF &replySize, const QSizeF &screenSize,
    const QRectF &bounds, bool *belowOut) const {
    const qreal spaceBelow = bounds.bottom() - (m_bubbleRect.bottom() + kGap);
    const qreal spaceAbove = (m_bubbleRect.top() - kGap) - bounds.top();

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

    const QPointF localCenter = effectiveLocalCenter(m_bubbleRect.size());
    const qreal anchorX = m_bubbleRect.left() + localCenter.x();
    qreal x = anchorX - replySize.width() / 2.0;
    qreal y = below ? (m_bubbleRect.bottom() + kGap) : (m_bubbleRect.top() - kGap - replySize.height());

    // On very short screens where reply fits neither above nor below, slide beside the overlay if room exists.
    if (replySize.height() > spaceBelow && replySize.height() > spaceAbove) {
        const qreal leftX = m_bubbleRect.left() - kGap - replySize.width();
        const qreal rightX = m_bubbleRect.right() + kGap;
        const bool fitsLeft = leftX >= bounds.left();
        const bool fitsRight = rightX + replySize.width() <= bounds.right();
        if (anchorX > bounds.center().x() && fitsLeft) {
            x = leftX;
            y = m_bubbleRect.top();
        } else if (fitsRight) {
            x = rightX;
            y = m_bubbleRect.top();
        } else if (fitsLeft) {
            x = leftX;
            y = m_bubbleRect.top();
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
