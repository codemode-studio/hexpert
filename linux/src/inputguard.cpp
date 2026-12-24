#include "inputguard.h"
#include "virtualpointer.h"
#include "ext-idle-notify-v1-client-protocol.h"

#include <QSocketNotifier>
#include <wayland-client.h>
#include <cstring>
#include <utility>
#include <poll.h>

namespace {
constexpr uint32_t pulseMs = 50;
constexpr int stillnessMs = 1000;
constexpr int echoMs = 700;
constexpr int longestWaitMs = 30000;
}

InputGuard::InputGuard() {
    m_deadline.setSingleShot(true);
    connect(&m_deadline, &QTimer::timeout, this, [this] {
        release();
        emit takeover();
    });
    // A user who starts moving during Hexpert's own click never pauses, so nothing new is reported. The pointer leaving
    // the spot gives them away.
    m_ownEnds.setInterval(2 * pulseMs);
    connect(&m_ownEnds, &QTimer::timeout, this, [this] {
        dispatch();
        if (!m_display || (m_quiet && m_sinceOwn.hasExpired(echoMs)))
            return m_ownEnds.stop();
        if (!pointerLeft())
            return;
        m_ownEnds.stop();
        m_active = true;
        dispatch();
    });
    m_settling.setInterval(pulseMs);
    connect(&m_settling, &QTimer::timeout, this, [this] {
        if (!settled())
            return;
        release();
        m_moved = false;
        m_armed = true;
        emit ready();
    });
}

InputGuard::~InputGuard() {
    endSession();
}

bool InputGuard::watch() {
    if (m_idle)
        return true;
    static const wl_registry_listener globals{
        [](void *data, wl_registry *registry, uint32_t name, const char *type, uint32_t version) {
            auto &self = *static_cast<InputGuard *>(data);
            if (!std::strcmp(type, wl_seat_interface.name) && !self.m_seat) {
                self.m_seat = static_cast<wl_seat *>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
                self.m_seatName = name;
            }
            if (!std::strcmp(type, ext_idle_notifier_v1_interface.name) && version >= 2 && !self.m_notifier) {
                self.m_notifier = static_cast<ext_idle_notifier_v1 *>(wl_registry_bind(registry, name, &ext_idle_notifier_v1_interface, 2));
                self.m_notifierName = name;
            }
        },
        [](void *data, wl_registry *, uint32_t name) {
            auto &self = *static_cast<InputGuard *>(data);
            if (name == self.m_seatName || name == self.m_notifierName)
                self.m_lost = true;
        }
    };
    if (!m_display) {
        if (qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") || !(m_display = wl_display_connect(nullptr)))
            return false;
        m_registry = wl_display_get_registry(m_display);
        wl_registry_add_listener(m_registry, &globals, this);
        if (wl_display_roundtrip(m_display) < 0 || m_lost || !m_seat || !m_notifier) {
            endSession();
            return false;
        }
        m_socket = new QSocketNotifier(wl_display_get_fd(m_display), QSocketNotifier::Read, this);
        connect(m_socket, &QSocketNotifier::activated, this, &InputGuard::dispatch);
    }

    static const ext_idle_notification_v1_listener input{
        [](void *data, ext_idle_notification_v1 *) {
            auto &self = *static_cast<InputGuard *>(data);
            self.m_quiet = true;
            if (self.m_moved || self.m_active)
                self.m_lastInput.start();
        },
        [](void *data, ext_idle_notification_v1 *) {
            auto &self = *static_cast<InputGuard *>(data);
            self.m_quiet = false;
            self.m_active |= !self.m_expected;
        }
    };
    // Version 2 reports physical input even when a running app inhibits idle.
    m_idle = ext_idle_notifier_v1_get_input_idle_notification(m_notifier, pulseMs, m_seat);
    m_lastInput.start();
    ext_idle_notification_v1_add_listener(m_idle, &input, this);
    if (wl_display_flush(m_display) < 0) {
        endSession();
        return false;
    }
    return true;
}

bool InputGuard::arm() {
    if (m_armed || m_waiting)
        return true;
    if (!watch())
        return false;
    if (!readEvents()) {
        endSession();
        return false;
    }
    m_armed = settled();
    m_waiting = !m_armed;
    if (m_waiting) {
        m_deadline.start(longestWaitMs);
        m_settling.start();
    } else {
        m_moved = false;
    }
    return true;
}

// Clicking into a text field wakes the input method, which the desktop reports as input too. That never moves the pointer.
bool InputGuard::pointerLeft() const {
    return (VirtualPointer::position() - m_leftAt).manhattanLength() > 2;
}

bool InputGuard::settled() const {
    return m_quiet && m_lastInput.hasExpired(stillnessMs);
}

void InputGuard::expectOwnInput(bool expected) {
    if (m_expected == expected)
        return;
    if (m_display && !readEvents())
        endSession();
    m_expected = expected;
    if (expected) {
        m_ownEnds.stop();
    } else {
        m_leftAt = VirtualPointer::position();
        m_sinceOwn.start();
        m_ownEnds.start();
    }
}

bool InputGuard::readEvents() {
    while (wl_display_prepare_read(m_display) != 0)
        if (wl_display_dispatch_pending(m_display) < 0)
            return false;
    pollfd ready{wl_display_get_fd(m_display), POLLIN, 0};
    if (poll(&ready, 1, 0) > 0) {
        if (wl_display_read_events(m_display) < 0)
            return false;
    } else {
        wl_display_cancel_read(m_display);
    }
    if (wl_display_dispatch_pending(m_display) < 0 || m_lost)
        return false;
    const bool echo = m_armed && m_sinceOwn.isValid() && !m_sinceOwn.hasExpired(echoMs);
    if (std::exchange(m_active, false) && (!echo || pointerLeft()))
        m_moved = true;
    return true;
}

void InputGuard::dispatch() {
    if (!m_display)
        return;
    if (!readEvents()) {
        const bool active = m_armed || m_waiting;
        endSession();
        if (active)
            emit takeover();
    } else if (m_armed && m_moved) {
        release();
        emit takeover();
    }
}

void InputGuard::release() {
    m_deadline.stop();
    m_settling.stop();
    m_waiting = false;
    m_armed = false;
}

void InputGuard::endSession() {
    release();
    if (!m_display)
        return;
    if (m_idle) {
        ext_idle_notification_v1_destroy(m_idle);
        m_idle = nullptr;
    }
    m_quiet = false;
    m_expected = false;
    if (m_socket) {
        m_socket->setEnabled(false);
        m_socket->deleteLater();
        m_socket = nullptr;
    }
    if (m_notifier)
        ext_idle_notifier_v1_destroy(m_notifier);
    if (m_seat)
        wl_seat_destroy(m_seat);
    wl_registry_destroy(m_registry);
    wl_display_disconnect(m_display);
    m_display = nullptr;
    m_notifier = nullptr;
    m_seat = nullptr;
    m_lost = false;
    m_seatName = m_notifierName = 0;
}
