#include "virtualpointer.h"
#include "actionjob.h"
#include "desktop.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

#include <QThread>
#include <QtMath>
#include <linux/input-event-codes.h>
#include <wayland-client.h>
#include <chrono>
#include <cstring>

namespace {
constexpr int settleMs = 40;
constexpr int stepMs = 12;
constexpr int notchPixels = 15;

uint32_t now() {
    using namespace std::chrono;
    return uint32_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}
}

QPoint VirtualPointer::position() {
    const auto parts = QString::fromLatin1(Desktop::query({"cursorpos"})).split(',');
    return parts.size() == 2 ? QPoint(parts[0].trimmed().toInt(), parts[1].trimmed().toInt()) : QPoint(-100000, -100000);
}

VirtualPointer::VirtualPointer() = default;

VirtualPointer::~VirtualPointer() {
    if (m_pointer)
        zwlr_virtual_pointer_v1_destroy(m_pointer);
    if (m_manager)
        zwlr_virtual_pointer_manager_v1_destroy(m_manager);
    if (m_seat)
        wl_seat_destroy(m_seat);
    if (m_display) {
        wl_display_roundtrip(m_display);
        wl_display_disconnect(m_display);
    }
}

bool VirtualPointer::fail(const QString &error) {
    m_error = error;
    return false;
}

bool VirtualPointer::ready() {
    m_error.clear();
    m_uncertain = false;
    if (m_pointer)
        return claim();
    if (qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") || !(m_display = wl_display_connect(nullptr)))
        return fail("Could not connect to the desktop.");
    static const wl_registry_listener globals{
        [](void *data, wl_registry *registry, uint32_t name, const char *type, uint32_t) {
            auto &self = *static_cast<VirtualPointer *>(data);
            if (!std::strcmp(type, wl_seat_interface.name) && !self.m_seat)
                self.m_seat = static_cast<wl_seat *>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
            if (!std::strcmp(type, zwlr_virtual_pointer_manager_v1_interface.name) && !self.m_manager)
                self.m_manager = static_cast<zwlr_virtual_pointer_manager_v1 *>(
                    wl_registry_bind(registry, name, &zwlr_virtual_pointer_manager_v1_interface, 1));
        },
        [](void *, wl_registry *, uint32_t) {}
    };
    auto *registry = wl_display_get_registry(m_display);
    wl_registry_add_listener(registry, &globals, this);
    wl_display_roundtrip(m_display);
    wl_registry_destroy(registry);
    if (!m_seat || !m_manager)
        return fail("This desktop does not accept pointer input from apps.");
    m_pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(m_manager, m_seat);
    if (wl_display_roundtrip(m_display) < 0)
        return fail("Could not create a pointer.");
    return claim();
}

bool VirtualPointer::claim() {
    return ActionJob::claimPointer() || fail("Hexpert stopped before moving the pointer.");
}

bool VirtualPointer::nudge(int x, int y) {
    zwlr_virtual_pointer_v1_motion(m_pointer, now(), wl_fixed_from_int(x), wl_fixed_from_int(y));
    zwlr_virtual_pointer_v1_frame(m_pointer);
    return wl_display_roundtrip(m_display) >= 0;
}

bool VirtualPointer::stillAt(const QPoint &at) {
    return (position() - at).manhattanLength() <= 2;
}

bool VirtualPointer::place(const QPoint &at) {
    m_at = at;
    if (Desktop::query({"eval", QString("hl.dispatch(hl.dsp.cursor.move({x=%1,y=%2}))").arg(at.x()).arg(at.y())}) != "ok")
        return fail("Could not move the pointer.");
    // Apps only notice a moved pointer once it reports motion of its own.
    if (!nudge(1, 0) || !nudge(-1, 0))
        return fail("Could not move the pointer.");
    QThread::msleep(settleMs);
    return stillAt(at) || fail("The mouse moved. No input was sent.");
}

bool VirtualPointer::button(bool down) {
    zwlr_virtual_pointer_v1_button(m_pointer, now(), BTN_LEFT,
                                   down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
    zwlr_virtual_pointer_v1_frame(m_pointer);
    return wl_display_roundtrip(m_display) >= 0;
}

bool VirtualPointer::finish(bool done) {
    const bool taken = !stillAt(m_at);
    ActionJob::releasePointer(taken);
    if (!taken || !done)
        return done;
    m_uncertain = true;
    return fail("The mouse moved. Check what changed before trying again.");
}

bool VirtualPointer::hover(const QPoint &at) {
    return ready() && finish(place(at));
}

bool VirtualPointer::click(const QPoint &at, int count) {
    if (!ready())
        return false;
    if (!place(at))
        return finish(false);
    for (int i = 0; i < count; ++i) {
        const bool pressed = button(true);
        QThread::msleep(settleMs);
        if (!button(false) || !pressed || !stillAt(at)) {
            m_uncertain = true;
            return finish(fail("The mouse moved during the click. Check what changed before trying again."));
        }
        QThread::msleep(settleMs);
    }
    return finish(true);
}

bool VirtualPointer::drag(const QList<QPoint> &path) {
    if (path.size() < 2 || !ready())
        return false;
    if (!place(path.first()))
        return finish(false);
    bool moved = button(true);
    QThread::msleep(settleMs);
    auto at = path.first();
    for (const auto &next : path) {
        if (!moved)
            break;
        moved = nudge(next.x() - at.x(), next.y() - at.y());
        at = next;
        m_at = next;
        QThread::msleep(stepMs);
        moved = moved && stillAt(at);
    }
    QThread::msleep(settleMs);
    if (!button(false) || !moved) {
        m_uncertain = true;
        return finish(fail("The mouse moved during the drag. Check what changed before trying again."));
    }
    return finish(true);
}

bool VirtualPointer::scroll(const QPoint &at, const QPoint &notches) {
    if (!ready())
        return false;
    if (!place(at))
        return finish(false);
    for (const auto &[axis, amount] : {std::pair{WL_POINTER_AXIS_VERTICAL_SCROLL, notches.y()},
                                       std::pair{WL_POINTER_AXIS_HORIZONTAL_SCROLL, notches.x()}}) {
        const int sign = amount < 0 ? -1 : 1;
        for (int i = 0; i < qAbs(amount); ++i) {
            zwlr_virtual_pointer_v1_axis_source(m_pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
            zwlr_virtual_pointer_v1_axis_discrete(m_pointer, now(), axis, wl_fixed_from_int(sign * notchPixels), sign);
            zwlr_virtual_pointer_v1_frame(m_pointer);
            if (wl_display_roundtrip(m_display) < 0)
                return finish(fail("Could not scroll."));
            QThread::msleep(stepMs);
        }
    }
    return finish(true);
}
