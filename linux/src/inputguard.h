#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QPoint>
#include <QTimer>

class QSocketNotifier;
struct wl_display;
struct wl_seat;
struct wl_registry;
struct ext_idle_notifier_v1;
struct ext_idle_notification_v1;

class InputGuard : public QObject {
    Q_OBJECT

public:
    InputGuard();
    ~InputGuard() override;
    bool watch();
    bool arm();
    void expectOwnInput(bool expected);
    void release();
    void endSession();
    bool watching() const { return m_armed; }

signals:
    void ready();
    void takeover();

private:
    void dispatch();
    bool readEvents();
    bool settled() const;
    bool pointerLeft() const;
    wl_display *m_display = nullptr;
    wl_registry *m_registry = nullptr;
    wl_seat *m_seat = nullptr;
    ext_idle_notifier_v1 *m_notifier = nullptr;
    ext_idle_notification_v1 *m_idle = nullptr;
    QSocketNotifier *m_socket = nullptr;
    QTimer m_deadline;
    QTimer m_settling;
    QTimer m_ownEnds;
    QPoint m_leftAt;
    QElapsedTimer m_sinceOwn;
    QElapsedTimer m_lastInput;
    uint32_t m_seatName = 0;
    uint32_t m_notifierName = 0;
    bool m_quiet = false;
    bool m_moved = false;
    bool m_active = false;
    bool m_expected = false;
    bool m_waiting = false;
    bool m_armed = false;
    bool m_lost = false;
};
