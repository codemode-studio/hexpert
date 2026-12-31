#pragma once

#include "settings.h"

#include <QMargins>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QRectF>
#include <QScreen>
#include <QSizeF>
#include <QTimer>
#include <QWindow>
#include <optional>

class OverlayPosition : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool dragging READ dragging NOTIFY draggingChanged)
    Q_PROPERTY(bool away READ away NOTIFY changed)
    Q_PROPERTY(bool detached READ detached NOTIFY changed)
    Q_PROPERTY(bool below READ below NOTIFY changed)
    Q_PROPERTY(bool replyBelow READ replyBelow NOTIFY changed)
    Q_PROPERTY(QString snapTarget READ snapTarget NOTIFY draggingChanged)
    Q_PROPERTY(bool willAttach READ willAttach NOTIFY draggingChanged)
    Q_PROPERTY(QWindow *draggedReply READ draggedReply NOTIFY draggingChanged)
    Q_PROPERTY(QRectF bubbleRect READ bubbleRect NOTIFY changed)
    Q_PROPERTY(QRectF replyRect READ replyRect NOTIFY changed)

public:
    explicit OverlayPosition(Settings &settings, bool offscreen = false, QObject *parent = nullptr);

    void attach(QWindow *bubble, QWindow *panel, QWindow *reply);
    // A reply that stays beside the newest one. It takes over the place the newest one was dragged to.
    Q_INVOKABLE void addReply(QWindow *window);
    // Gives that place back when the reply returns to the main window.
    Q_INVOKABLE void removeReply(QWindow *window, bool returns);
    // Keeps the main window over `window` while that one opens, so the reply they both show never blinks.
    Q_INVOKABLE void coverReply(QWindow *window);
    static void prepareLayer(QWindow *window, const QString &scope);
    void refreshBounds();
    void refreshWorkspace();
    bool away() const { return m_hiddenByWorkspace; }
    QString screenName() const { return m_screen ? m_screen->name() : QString{}; }
    void setShown(bool visible);

    bool dragging() const { return m_dragTarget != DragNone; }
    bool detached() const { return m_detached; }
    bool below() const { return m_panelBelow; }
    bool replyBelow() const { return m_replyBelow; }
    QString snapTarget() const { return m_snapTarget; }
    bool willAttach() const { return m_willAttach; }
    // Whether a point on the desktop is over the bubble or a panel.
    bool covers(const QPoint &at) const;
    QRectF bubbleRect() const { return m_bubbleRect; }
    QRectF panelRect() const { return m_panelRect; }
    QRectF replyRect() const { return m_reply.rect; }
    QRectF replyRect(const QWindow *window) const;
    QWindow *draggedReply() const { return m_dragTarget == DragReply ? m_dragged.data() : nullptr; }

    Q_INVOKABLE void beginBubbleDrag(qreal localX, qreal localY);
    Q_INVOKABLE void beginReplyDrag(qreal localX, qreal localY, QWindow *window = nullptr);
    Q_INVOKABLE void updateDrag(qreal localX, qreal localY);
    Q_INVOKABLE void endDrag();
    Q_INVOKABLE void cancelDrag();

signals:
    void changed();
    void draggingChanged();

private:
    enum DragTarget { DragNone, DragBubble, DragReply };
    struct Reply {
        QPointer<QWindow> window;
        QRectF rect;
        // Where it was dragged to while others were on screen, as the middle of its top or bottom edge.
        std::optional<QPointF> spot;
    };

    void watchWindow(QWindow *window);
    void watchScreen(QScreen *screen);
    void loadFromSettings();
    void updateLayout();
    void applyBubbleGeometry(const QRectF &bounds);
    void applyPanelGeometry(const QSizeF &screenSize, const QRectF &bounds);
    void applyReplyGeometry(const QSizeF &screenSize, const QRectF &bounds);
    Reply &dragged();
    // The replies that follow each other, oldest first, with one of them counted in even if it was dragged away.
    QList<Reply *> stack(const QWindow *including = nullptr);
    QList<QRectF> stackRects(const QList<Reply *> &stack, const QSizeF &screenSize, const QRectF &bounds, bool attached,
        bool *belowOut = nullptr) const;
    void placeReply(Reply &reply, bool dragging);
    void applyLayer(QWindow *window, const QRectF &rect, bool dragging);
    void beginDrag(DragTarget target, qreal localX, qreal localY);
    void flushDrag();
    void applyDragDelta(const QPointF &delta);
    void finishDrag(bool commit);
    QSizeF currentScreenSize() const;
    QRectF currentBounds(const QSizeF &screenSize) const;
    QRectF overlayRect() const;
    QRectF attachedReplyRect(const QSizeF &replySize, const QSizeF &screenSize, const QRectF &bounds,
        bool *belowOut = nullptr) const;
    QString matchingSnapPreset(const QPointF &bubbleCenter, const QRectF &bounds) const;
    int frameCooldownMs() const;

    Settings &m_settings;
    bool m_offscreen = false;
    QPointer<QWindow> m_bubble;
    QPointer<QWindow> m_panel;
    Reply m_reply;
    QList<Reply> m_earlier;
    QPointer<QWindow> m_dragged;
    QPointer<QWindow> m_covered;
    QPointer<QScreen> m_screen;
    QMargins m_reserved;
    int m_workspace = 0;
    bool m_hiddenByWorkspace = false;
    bool m_allSpaces = true;

    QString m_preset = QStringLiteral("topCenter");
    bool m_customBubble = false;
    QPointF m_bubbleCenter;

    bool m_detached = false;
    QPointF m_detachedAnchor;

    bool m_panelBelow = true;
    bool m_replyBelow = true;
    QRectF m_bubbleRect;
    QRectF m_panelRect;

    DragTarget m_dragTarget = DragNone;
    QPointF m_grabPoint;
    QPointF m_pendingLocal;
    bool m_hasPendingLocal = false;
    bool m_awaitingCommit = false;
    bool m_dragMoved = false;
    QString m_snapTarget;
    bool m_willAttach = false;

    bool m_savedCustomBeforeDrag = false;
    QPointF m_savedCenterBeforeDrag;
    bool m_savedDetachedBeforeDrag = false;
    QPointF m_savedDetachedAnchorBeforeDrag;
    std::optional<QPointF> m_savedSpotBeforeDrag;

    bool m_saving = false;
    QTimer m_coalesceTimer;
    QTimer m_commitTimer;
};
