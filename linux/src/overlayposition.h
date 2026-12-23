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
    Q_PROPERTY(int horizontalAlignment READ horizontalAlignment NOTIFY changed)
    Q_PROPERTY(QString snapTarget READ snapTarget NOTIFY draggingChanged)
    Q_PROPERTY(bool willAttach READ willAttach NOTIFY draggingChanged)
    Q_PROPERTY(QRectF bubbleRect READ bubbleRect NOTIFY changed)
    Q_PROPERTY(QRectF replyRect READ replyRect NOTIFY changed)

public:
    explicit OverlayPosition(Settings &settings, bool offscreen = false, QObject *parent = nullptr);

    void attach(QWindow *bubble, QWindow *reply);
    void refreshBounds();
    void refreshWorkspace();
    bool away() const { return m_hiddenByWorkspace; }
    void setShown(bool visible);

    bool dragging() const { return m_dragTarget != DragNone; }
    bool detached() const { return m_detached; }
    bool below() const { return m_panelBelow; }
    bool replyBelow() const { return m_replyBelow; }
    int horizontalAlignment() const { return m_horizontalAlignment; }
    QString snapTarget() const { return m_snapTarget; }
    bool willAttach() const { return m_willAttach; }
    QRectF bubbleRect() const { return m_bubbleRect; }
    QRectF replyRect() const { return m_replyRect; }

    Q_INVOKABLE void setCenter(qreal x, qreal y);
    Q_INVOKABLE void beginBubbleDrag(qreal localX, qreal localY);
    Q_INVOKABLE void beginReplyDrag(qreal localX, qreal localY);
    Q_INVOKABLE void updateDrag(qreal localX, qreal localY);
    Q_INVOKABLE void endDrag();
    Q_INVOKABLE void cancelDrag();

signals:
    void changed();
    void draggingChanged();

private:
    enum DragTarget { DragNone, DragBubble, DragReply };

    void watchWindow(QWindow *window);
    void watchScreen(QScreen *screen);
    void loadFromSettings();
    void updateLayout();
    void applyBubbleGeometry(const QSizeF &screenSize, const QRectF &bounds);
    void applyReplyGeometry(const QSizeF &screenSize, const QRectF &bounds);
    void applyLayer(QWindow *window, const QRectF &rect, bool dragging);
    void beginDrag(DragTarget target, qreal localX, qreal localY);
    void flushDrag();
    void applyDragDelta(const QPointF &delta);
    void finishDrag(bool commit);
    QSizeF currentScreenSize() const;
    QRectF currentBounds(const QSizeF &screenSize) const;
    QSizeF bubbleWindowSize() const;
    QSizeF replyWindowSize() const;
    QPointF effectiveLocalCenter(const QSizeF &windowSize) const;
    QRectF attachedReplyRect(const QSizeF &replySize, const QSizeF &screenSize, const QRectF &bounds,
        bool *belowOut = nullptr) const;
    QString matchingSnapPreset(const QPointF &bubbleCenter, const QRectF &bounds) const;
    int frameCooldownMs() const;

    Settings &m_settings;
    bool m_offscreen = false;
    QPointer<QWindow> m_bubble;
    QPointer<QWindow> m_reply;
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

    bool m_hasLocalCenter = false;
    QPointF m_localCenter{26.0, 27.0};

    bool m_panelBelow = true;
    bool m_replyBelow = true;
    int m_horizontalAlignment = Qt::AlignHCenter;
    QRectF m_bubbleRect;
    QRectF m_replyRect;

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

    bool m_saving = false;
    QTimer m_coalesceTimer;
    QTimer m_commitTimer;
};
