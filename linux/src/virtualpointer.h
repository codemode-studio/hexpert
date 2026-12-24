#pragma once

#include <QList>
#include <QPoint>
#include <QString>

struct wl_display;
struct wl_seat;
struct zwlr_virtual_pointer_manager_v1;
struct zwlr_virtual_pointer_v1;

class VirtualPointer {
public:
    VirtualPointer();
    ~VirtualPointer();
    VirtualPointer(const VirtualPointer &) = delete;
    VirtualPointer &operator=(const VirtualPointer &) = delete;

    static QPoint position();
    bool hover(const QPoint &at);
    bool click(const QPoint &at, int count = 1);
    bool drag(const QList<QPoint> &path);
    bool scroll(const QPoint &at, const QPoint &notches);
    QString error() const { return m_error; }
    bool uncertain() const { return m_uncertain; }

private:
    bool ready();
    bool claim();
    bool finish(bool done);
    bool place(const QPoint &at);
    bool button(bool down);
    bool nudge(int x, int y);
    bool stillAt(const QPoint &at);
    bool fail(const QString &error);

    wl_display *m_display = nullptr;
    wl_seat *m_seat = nullptr;
    zwlr_virtual_pointer_manager_v1 *m_manager = nullptr;
    zwlr_virtual_pointer_v1 *m_pointer = nullptr;
    QPoint m_at;
    QString m_error;
    bool m_uncertain = false;
};
