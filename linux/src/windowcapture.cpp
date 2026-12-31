#include "windowcapture.h"
#include "windowdriver.h"
#include "screenreader.h"

#include <QBuffer>
#include <QDeadlineTimer>
#include <QImage>
#include <QJsonDocument>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSet>
#include <QTransform>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>
#include <wayland-client.h>

extern "C" {
#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
}

namespace {

constexpr qint64 maxReplyBytes = 3 * 1024 * 1024;
constexpr qint64 maxEncodedBase64Bytes = maxReplyBytes - 1024;
constexpr qint64 maxEncodedRawBytes = (maxEncodedBase64Bytes / 4) * 3;
constexpr qint64 preferredPngRawBytes = 250 * 1024;
constexpr uint32_t maxCaptureDim = 16384;
constexpr uint64_t maxCaptureBufferBytes = 256ULL * 1024 * 1024;
constexpr double maxZoomCoord = 32768.0;
constexpr int defaultOcrMaxChars = 600;
constexpr int minOcrMaxChars = 64;
constexpr int maxOcrMaxChars = 2000;
constexpr int maxOcrImageDim = 2048;

constexpr int screenshotLimit = 1280;

QJsonObject fail(const QString &error) {
    return {{"error", error}};
}

bool parsePositiveInteger(const QJsonValue &value, qint64 &out) {
    if (!value.isDouble())
        return false;
    const double raw = value.toDouble();
    // 2^63 cannot fit in signed qint64.
    if (!std::isfinite(raw) || std::trunc(raw) != raw || raw < 1.0 || raw >= 9223372036854775808.0)
        return false;
    const qint64 parsed = value.toInteger(-1);
    if (parsed <= 0)
        return false;
    out = parsed;
    return true;
}

template <typename Pred>
bool dispatchUntil(wl_display *display, QDeadlineTimer &deadline, Pred &&pred) {
    while (!pred()) {
        while (wl_display_prepare_read(display) != 0) {
            if (wl_display_dispatch_pending(display) < 0)
                return false;
            if (pred())
                return true;
        }
        if (wl_display_flush(display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(display);
            return false;
        }
        const qint64 rem = deadline.remainingTime();
        if (rem <= 0) {
            wl_display_cancel_read(display);
            return false;
        }
        pollfd pfd{};
        pfd.fd = wl_display_get_fd(display);
        pfd.events = POLLIN;
        const int rc = ::poll(&pfd, 1, static_cast<int>(std::min<qint64>(rem, 200)));
        if (rc > 0 && (pfd.revents & POLLIN)) {
            if (wl_display_read_events(display) < 0)
                return false;
            if (wl_display_dispatch_pending(display) < 0)
                return false;
        } else {
            wl_display_cancel_read(display);
            if (rc < 0 && errno != EINTR)
                return false;
            if (rc > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)))
                return false;
        }
    }
    return true;
}

bool roundtripWithDeadline(wl_display *display, QDeadlineTimer &deadline) {
    bool done = false;
    static const wl_callback_listener cbListener{
        [](void *data, wl_callback *, uint32_t) { *static_cast<bool *>(data) = true; }
    };
    wl_callback *cb = wl_display_sync(display);
    if (!cb)
        return false;
    wl_callback_add_listener(cb, &cbListener, &done);
    const bool ok = dispatchUntil(display, deadline, [&] { return done; });
    wl_callback_destroy(cb);
    return ok;
}

struct ToplevelEntry {
    ext_foreign_toplevel_handle_v1 *handle = nullptr;
    QString identifier;
    QString pendingTitle;
    QString pendingAppId;
    QString title;
    QString appId;
    bool done = false;
    bool closed = false;
    bool mutatedAfterDone = false;
};

struct WaylandCaptureContext {
    wl_display *display = nullptr;
    wl_registry *registry = nullptr;
    wl_shm *shm = nullptr;
    ext_foreign_toplevel_list_v1 *toplevelList = nullptr;
    ext_foreign_toplevel_image_capture_source_manager_v1 *sourceMgr = nullptr;
    ext_image_copy_capture_manager_v1 *captureMgr = nullptr;
    ext_image_capture_source_v1 *source = nullptr;
    ext_image_copy_capture_session_v1 *session = nullptr;
    std::vector<std::unique_ptr<ToplevelEntry>> toplevels;
    bool listFinished = false;
    bool requiredGlobalLost = false;
    uint32_t shmName = 0;
    uint32_t listName = 0;
    uint32_t sourceMgrName = 0;
    uint32_t captureMgrName = 0;

    ~WaylandCaptureContext() {
        if (session)
            ext_image_copy_capture_session_v1_destroy(session);
        if (source)
            ext_image_capture_source_v1_destroy(source);
        for (auto &t : toplevels) {
            if (t && t->handle)
                ext_foreign_toplevel_handle_v1_destroy(t->handle);
        }
        toplevels.clear();
        if (toplevelList)
            ext_foreign_toplevel_list_v1_destroy(toplevelList);
        if (captureMgr)
            ext_image_copy_capture_manager_v1_destroy(captureMgr);
        if (sourceMgr)
            ext_foreign_toplevel_image_capture_source_manager_v1_destroy(sourceMgr);
        if (shm)
            wl_shm_destroy(shm);
        if (registry)
            wl_registry_destroy(registry);
        if (display)
            wl_display_disconnect(display);
    }
};

struct ShmBufferGuard {
    wl_buffer *buffer = nullptr;
    void *mapped = MAP_FAILED;
    size_t size = 0;
    int fd = -1;

    ~ShmBufferGuard() {
        if (buffer)
            wl_buffer_destroy(buffer);
        if (mapped != MAP_FAILED && size > 0)
            ::munmap(mapped, size);
        if (fd >= 0)
            ::close(fd);
    }
};

struct PixelFormatChoice {
    uint32_t wlFormat = 0;
    bool swapRedBlue = false;
    bool valid = false;
};

PixelFormatChoice chooseShmFormat(const std::vector<uint32_t> &advertised) {
    struct Mapping {
        uint32_t wl;
        bool swapRedBlue;
    };
    static constexpr Mapping preferred[] = {
        {WL_SHM_FORMAT_XRGB8888, false},
        {WL_SHM_FORMAT_ARGB8888, false},
        {WL_SHM_FORMAT_XBGR8888, true},
        {WL_SHM_FORMAT_ABGR8888, true},
    };
    for (const auto &m : preferred) {
        if (std::find(advertised.begin(), advertised.end(), m.wl) != advertised.end())
            return {m.wl, m.swapRedBlue, true};
    }
    return {};
}

QImage copyShmPixelsToRgb32(const void *src, uint32_t width, uint32_t height, bool swapRedBlue) {
    QImage out(static_cast<int>(width), static_cast<int>(height), QImage::Format_RGB32);
    if (out.isNull())
        return {};
    const auto *srcPixels = static_cast<const uint32_t *>(src);
    for (uint32_t y = 0; y < height; ++y) {
        const auto *inRow = srcPixels + static_cast<size_t>(y) * width;
        auto *outRow = reinterpret_cast<uint32_t *>(out.scanLine(static_cast<int>(y)));
        if (!swapRedBlue) {
            for (uint32_t x = 0; x < width; ++x)
                outRow[x] = inRow[x] | 0xFF000000u;
        } else {
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t px = inRow[x];
                outRow[x] = 0xFF000000u | ((px & 0x000000FFu) << 16) | (px & 0x0000FF00u)
                    | ((px >> 16) & 0x000000FFu);
            }
        }
    }
    return out;
}

QImage undoOutputTransform(const QImage &src, uint32_t wlTransform) {
    switch (wlTransform) {
    case WL_OUTPUT_TRANSFORM_NORMAL:
        return src;
    case WL_OUTPUT_TRANSFORM_90:
        return src.transformed(QTransform().rotate(90));
    case WL_OUTPUT_TRANSFORM_180:
        return src.transformed(QTransform().rotate(180));
    case WL_OUTPUT_TRANSFORM_270:
        return src.transformed(QTransform().rotate(270));
    case WL_OUTPUT_TRANSFORM_FLIPPED:
        return src.transformed(QTransform().scale(-1, 1));
    case WL_OUTPUT_TRANSFORM_FLIPPED_90:
        return src.transformed(QTransform().rotate(90)).transformed(QTransform().scale(-1, 1));
    case WL_OUTPUT_TRANSFORM_FLIPPED_180:
        return src.transformed(QTransform().scale(1, -1));
    case WL_OUTPUT_TRANSFORM_FLIPPED_270:
        return src.transformed(QTransform().rotate(270)).transformed(QTransform().scale(-1, 1));
    default:
        return src;
    }
}

bool captureToplevelImage(const WindowDriver::PinnedTarget &pinned, QImage &outImage, QString &error) {
    WaylandCaptureContext ctx;
    ctx.display = wl_display_connect(nullptr);
    if (!ctx.display) {
        error = QStringLiteral("Could not connect to the Wayland compositor.");
        return false;
    }

    QDeadlineTimer deadline(2500);

    static const ext_foreign_toplevel_handle_v1_listener handleListener{
        [](void *data, ext_foreign_toplevel_handle_v1 *) {
            static_cast<ToplevelEntry *>(data)->closed = true;
        },
        [](void *data, ext_foreign_toplevel_handle_v1 *) {
            auto &e = *static_cast<ToplevelEntry *>(data);
            if (e.done && (e.pendingTitle != e.title || e.pendingAppId != e.appId))
                e.mutatedAfterDone = true;
            e.title = e.pendingTitle;
            e.appId = e.pendingAppId;
            e.done = true;
        },
        [](void *data, ext_foreign_toplevel_handle_v1 *, const char *title) {
            auto &e = *static_cast<ToplevelEntry *>(data);
            e.pendingTitle = title ? QString::fromUtf8(title) : QString{};
            if (e.done && e.pendingTitle != e.title)
                e.mutatedAfterDone = true;
        },
        [](void *data, ext_foreign_toplevel_handle_v1 *, const char *appId) {
            auto &e = *static_cast<ToplevelEntry *>(data);
            e.pendingAppId = appId ? QString::fromUtf8(appId) : QString{};
            if (e.done && e.pendingAppId != e.appId)
                e.mutatedAfterDone = true;
        },
        [](void *data, ext_foreign_toplevel_handle_v1 *, const char *identifier) {
            auto &e = *static_cast<ToplevelEntry *>(data);
            const auto nextId = identifier ? QString::fromUtf8(identifier) : QString{};
            if (e.done && nextId != e.identifier)
                e.mutatedAfterDone = true;
            e.identifier = nextId;
        },
    };

    static const ext_foreign_toplevel_list_v1_listener listListener{
        [](void *data, ext_foreign_toplevel_list_v1 *, ext_foreign_toplevel_handle_v1 *handle) {
            auto &c = *static_cast<WaylandCaptureContext *>(data);
            auto entry = std::make_unique<ToplevelEntry>();
            entry->handle = handle;
            ext_foreign_toplevel_handle_v1_add_listener(handle, &handleListener, entry.get());
            c.toplevels.push_back(std::move(entry));
        },
        [](void *data, ext_foreign_toplevel_list_v1 *) {
            static_cast<WaylandCaptureContext *>(data)->listFinished = true;
        },
    };

    static const wl_registry_listener regListener{
        [](void *data, wl_registry *reg, uint32_t name, const char *iface, uint32_t) {
            auto &c = *static_cast<WaylandCaptureContext *>(data);
            if (!std::strcmp(iface, wl_shm_interface.name) && !c.shm) {
                c.shm = static_cast<wl_shm *>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
                c.shmName = name;
            } else if (!std::strcmp(iface, ext_foreign_toplevel_list_v1_interface.name) && !c.toplevelList) {
                c.toplevelList = static_cast<ext_foreign_toplevel_list_v1 *>(
                    wl_registry_bind(reg, name, &ext_foreign_toplevel_list_v1_interface, 1));
                c.listName = name;
                ext_foreign_toplevel_list_v1_add_listener(c.toplevelList, &listListener, &c);
            } else if (!std::strcmp(iface, ext_foreign_toplevel_image_capture_source_manager_v1_interface.name)
                       && !c.sourceMgr) {
                c.sourceMgr = static_cast<ext_foreign_toplevel_image_capture_source_manager_v1 *>(
                    wl_registry_bind(reg, name, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1));
                c.sourceMgrName = name;
            } else if (!std::strcmp(iface, ext_image_copy_capture_manager_v1_interface.name) && !c.captureMgr) {
                c.captureMgr = static_cast<ext_image_copy_capture_manager_v1 *>(
                    wl_registry_bind(reg, name, &ext_image_copy_capture_manager_v1_interface, 1));
                c.captureMgrName = name;
            }
        },
        [](void *data, wl_registry *, uint32_t name) {
            auto &c = *static_cast<WaylandCaptureContext *>(data);
            if (name == c.shmName || name == c.listName || name == c.sourceMgrName || name == c.captureMgrName)
                c.requiredGlobalLost = true;
        },
    };

    ctx.registry = wl_display_get_registry(ctx.display);
    if (!ctx.registry) {
        error = QStringLiteral("Could not obtain Wayland registry.");
        return false;
    }
    wl_registry_add_listener(ctx.registry, &regListener, &ctx);

    if (!roundtripWithDeadline(ctx.display, deadline)) {
        error = QStringLiteral("Timed out reading Wayland compositor globals.");
        return false;
    }
    if (ctx.requiredGlobalLost || !ctx.shm || !ctx.toplevelList || !ctx.sourceMgr || !ctx.captureMgr) {
        error = QStringLiteral(
            "Compositor does not expose required native single-window capture protocols "
            "(ext-foreign-toplevel-list-v1, ext-image-capture-source-v1, ext-image-copy-capture-v1).");
        return false;
    }

    if (!roundtripWithDeadline(ctx.display, deadline)) {
        error = QStringLiteral("Timed out listing compositor toplevels.");
        return false;
    }
    if (ctx.listFinished || ctx.requiredGlobalLost) {
        error = QStringLiteral("Compositor closed foreign toplevel listing.");
        return false;
    }

    ToplevelEntry *matched = nullptr;
    int matchCount = 0;
    if (!pinned.stableId.isEmpty()) {
        for (auto &t : ctx.toplevels) {
            if (!t || !t->done || t->closed)
                continue;
            if (t->identifier == pinned.stableId) {
                matched = t.get();
                ++matchCount;
            }
        }
        if (matchCount != 1) {
            error = matchCount == 0
                ? QStringLiteral("Pinned window identifier was not found in compositor toplevel list.")
                : QStringLiteral("Multiple compositor toplevels matched pinned window identifier.");
            return false;
        }
        if (matched->appId != pinned.windowClass || !WindowDriver::sameWindowTitle(matched->title, pinned.title)) {
            error = QStringLiteral("Compositor toplevel metadata no longer matches pinned window.");
            return false;
        }
    } else {
        if (pinned.sameClassSameTitleCount != 1) {
            error = QStringLiteral("Target window is ambiguous without a compositor stable identifier.");
            return false;
        }
        for (auto &t : ctx.toplevels) {
            if (!t || !t->done || t->closed)
                continue;
            if (t->appId == pinned.windowClass && t->title == pinned.title) {
                matched = t.get();
                ++matchCount;
            }
        }
        if (matchCount != 1) {
            error = QStringLiteral("Target window could not be uniquely matched to a compositor toplevel.");
            return false;
        }
    }

    if (WindowDriver::isProtectedName(matched->appId) || WindowDriver::isTerminalName(matched->appId)
        || WindowDriver::isProtectedTitle(matched->title)) {
        error = QStringLiteral("Matched compositor toplevel is protected or a terminal.");
        return false;
    }

    ctx.source = ext_foreign_toplevel_image_capture_source_manager_v1_create_source(
        ctx.sourceMgr, matched->handle);
    if (!ctx.source) {
        error = QStringLiteral("Could not create single-window capture source.");
        return false;
    }
    // Options = 0: do not paint cursor onto captured frames.
    ctx.session = ext_image_copy_capture_manager_v1_create_session(ctx.captureMgr, ctx.source, 0);
    if (!ctx.session) {
        error = QStringLiteral("Could not create single-window capture session.");
        return false;
    }

    struct SessionState {
        uint32_t pendingWidth = 0;
        uint32_t pendingHeight = 0;
        std::vector<uint32_t> pendingShmFormats;
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<uint32_t> shmFormats;
        uint64_t generation = 0;
        bool stopped = false;
    } sessState;

    static const ext_image_copy_capture_session_v1_listener sessListener{
        [](void *data, ext_image_copy_capture_session_v1 *, uint32_t width, uint32_t height) {
            auto &s = *static_cast<SessionState *>(data);
            s.pendingWidth = width;
            s.pendingHeight = height;
        },
        [](void *data, ext_image_copy_capture_session_v1 *, uint32_t format) {
            static_cast<SessionState *>(data)->pendingShmFormats.push_back(format);
        },
        [](void *, ext_image_copy_capture_session_v1 *, wl_array *) {},
        [](void *, ext_image_copy_capture_session_v1 *, uint32_t, wl_array *) {},
        [](void *data, ext_image_copy_capture_session_v1 *) {
            auto &s = *static_cast<SessionState *>(data);
            s.width = s.pendingWidth;
            s.height = s.pendingHeight;
            s.shmFormats = std::move(s.pendingShmFormats);
            s.pendingShmFormats.clear();
            ++s.generation;
        },
        [](void *data, ext_image_copy_capture_session_v1 *) {
            static_cast<SessionState *>(data)->stopped = true;
        },
    };
    ext_image_copy_capture_session_v1_add_listener(ctx.session, &sessListener, &sessState);

    auto aborted = [&] {
        return sessState.stopped || matched->closed || matched->mutatedAfterDone || ctx.requiredGlobalLost;
    };

    if (!dispatchUntil(ctx.display, deadline, [&] { return sessState.generation > 0 || aborted(); })) {
        error = QStringLiteral("Timed out waiting for single-window capture constraints.");
        return false;
    }
    if (aborted()) {
        error = QStringLiteral("Single-window capture session stopped before frame capture.");
        return false;
    }

    for (int attempt = 0; attempt < 3; ++attempt) {
        const uint64_t usedGeneration = sessState.generation;
        const uint32_t w = sessState.width;
        const uint32_t h = sessState.height;
        if (w == 0 || h == 0 || w > maxCaptureDim || h > maxCaptureDim) {
            error = QStringLiteral("Captured window reported invalid dimensions.");
            return false;
        }
        const uint64_t stride64 = static_cast<uint64_t>(w) * 4ULL;
        const uint64_t size64 = stride64 * static_cast<uint64_t>(h);
        if (size64 == 0 || size64 > maxCaptureBufferBytes) {
            error = QStringLiteral("Captured window buffer size exceeds safety limit.");
            return false;
        }

        const auto fmt = chooseShmFormat(sessState.shmFormats);
        if (!fmt.valid) {
            error = QStringLiteral("Compositor did not offer a supported SHM pixel format.");
            return false;
        }

        ShmBufferGuard shmBuf;
        shmBuf.size = static_cast<size_t>(size64);
        shmBuf.fd = ::memfd_create("hexpert-window-capture", MFD_CLOEXEC);
        if (shmBuf.fd < 0 || ::ftruncate(shmBuf.fd, static_cast<off_t>(shmBuf.size)) != 0) {
            error = QStringLiteral("Failed to allocate shared memory for window capture.");
            return false;
        }
        shmBuf.mapped = ::mmap(nullptr, shmBuf.size, PROT_READ | PROT_WRITE, MAP_SHARED, shmBuf.fd, 0);
        if (shmBuf.mapped == MAP_FAILED) {
            error = QStringLiteral("Failed to map shared memory for window capture.");
            return false;
        }

        wl_shm_pool *pool = wl_shm_create_pool(ctx.shm, shmBuf.fd, static_cast<int32_t>(shmBuf.size));
        if (!pool) {
            error = QStringLiteral("Failed to create Wayland SHM pool.");
            return false;
        }
        shmBuf.buffer = wl_shm_pool_create_buffer(
            pool, 0, static_cast<int32_t>(w), static_cast<int32_t>(h), static_cast<int32_t>(stride64), fmt.wlFormat);
        wl_shm_pool_destroy(pool);
        if (!shmBuf.buffer) {
            error = QStringLiteral("Failed to create Wayland SHM buffer.");
            return false;
        }

        struct FrameState {
            bool ready = false;
            bool failed = false;
            uint32_t reason = 0;
            uint32_t transform = WL_OUTPUT_TRANSFORM_NORMAL;
        } frameState;

        static const ext_image_copy_capture_frame_v1_listener frameListener{
            [](void *data, ext_image_copy_capture_frame_v1 *, uint32_t transform) {
                static_cast<FrameState *>(data)->transform = transform;
            },
            [](void *, ext_image_copy_capture_frame_v1 *, int32_t, int32_t, int32_t, int32_t) {},
            [](void *, ext_image_copy_capture_frame_v1 *, uint32_t, uint32_t, uint32_t) {},
            [](void *data, ext_image_copy_capture_frame_v1 *) {
                static_cast<FrameState *>(data)->ready = true;
            },
            [](void *data, ext_image_copy_capture_frame_v1 *, uint32_t reason) {
                auto &f = *static_cast<FrameState *>(data);
                f.failed = true;
                f.reason = reason;
            },
        };

        ext_image_copy_capture_frame_v1 *frame = ext_image_copy_capture_session_v1_create_frame(ctx.session);
        if (!frame) {
            error = QStringLiteral("Failed to create capture frame.");
            return false;
        }
        ext_image_copy_capture_frame_v1_add_listener(frame, &frameListener, &frameState);
        ext_image_copy_capture_frame_v1_attach_buffer(frame, shmBuf.buffer);
        ext_image_copy_capture_frame_v1_damage_buffer(frame, 0, 0, static_cast<int32_t>(w), static_cast<int32_t>(h));
        ext_image_copy_capture_frame_v1_capture(frame);

        const bool finished = dispatchUntil(ctx.display, deadline, [&] {
            return frameState.ready || frameState.failed || aborted();
        });
        ext_image_copy_capture_frame_v1_destroy(frame);

        if (!finished) {
            error = QStringLiteral("Timed out waiting for single-window capture frame.");
            return false;
        }
        if (aborted()) {
            error = QStringLiteral("Target window changed or closed during capture.");
            return false;
        }
        if (frameState.failed) {
            if (frameState.reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS
                && attempt < 2) {
                if (sessState.generation == usedGeneration) {
                    if (!dispatchUntil(ctx.display, deadline, [&] {
                            return sessState.generation > usedGeneration || aborted();
                        }) || aborted()) {
                        error = QStringLiteral("Window capture constraints changed and session ended.");
                        return false;
                    }
                }
                continue;
            }
            error = QStringLiteral("Compositor rejected single-window frame capture.");
            return false;
        }

        QImage owned = copyShmPixelsToRgb32(shmBuf.mapped, w, h, fmt.swapRedBlue);
        if (owned.isNull()) {
            error = QStringLiteral("Failed to convert captured window pixels.");
            return false;
        }
        if (frameState.transform != WL_OUTPUT_TRANSFORM_NORMAL)
            owned = undoOutputTransform(owned, frameState.transform);
        outImage = std::move(owned);
        return true;
    }

    error = QStringLiteral("Single-window capture failed after constraint retries.");
    return false;
}

bool parseZoomRect(const QJsonObject &arguments, int &rx, int &ry, int &rw, int &rh, QString &error) {
    auto readNum = [&](const char *key, double &val) -> bool {
        const auto v = arguments.value(QLatin1String(key));
        if (!v.isDouble())
            return false;
        val = v.toDouble();
        return std::isfinite(val) && val >= 0.0 && val <= maxZoomCoord;
    };

    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
    if (!readNum("x", x) || !readNum("y", y) || !readNum("width", w) || !readNum("height", h)
        || w <= 0.0 || h <= 0.0) {
        error = QStringLiteral("computer_zoom requires valid non-negative x, y and positive width, height.");
        return false;
    }

    rx = static_cast<int>(std::floor(x));
    ry = static_cast<int>(std::floor(y));
    const int rx2 = static_cast<int>(std::ceil(x + w));
    const int ry2 = static_cast<int>(std::ceil(y + h));
    rw = rx2 - rx;
    rh = ry2 - ry;
    if (rx < 0 || ry < 0 || rw <= 0 || rh <= 0) {
        error = QStringLiteral("computer_zoom region is empty or invalid.");
        return false;
    }
    return true;
}

bool encodeImageBytes(const QImage &img, const char *format, int quality, QByteArray &out) {
    out.clear();
    QBuffer buf(&out);
    if (!buf.open(QIODevice::WriteOnly))
        return false;
    return img.save(&buf, format, quality);
}

QJsonObject encodeBoundedImageReply(const QImage &target, int originalWidth, int originalHeight) {
    if (target.isNull() || target.width() <= 0 || target.height() <= 0)
        return fail(QStringLiteral("Captured image is empty."));

    auto makeReply = [&](const QByteArray &rawBytes, const QString &mimeType, const QImage &encodedImg) -> QJsonObject {
        QJsonObject obj{
            {"image", QString::fromLatin1(rawBytes.toBase64())},
            {"mimeType", mimeType},
            {"width", encodedImg.width()},
            {"height", encodedImg.height()},
            {"originalWidth", originalWidth},
            {"originalHeight", originalHeight},
        };
        if (QJsonDocument(obj).toJson(QJsonDocument::Compact).size() >= maxReplyBytes)
            return {};
        return obj;
    };

    QByteArray encoded;
    if (encodeImageBytes(target, "PNG", 90, encoded) && encoded.size() <= preferredPngRawBytes) {
        const auto reply = makeReply(encoded, QStringLiteral("image/png"), target);
        if (!reply.isEmpty())
            return reply;
    }

    QImage current = target;
    for (int step = 0; step < 8; ++step) {
        for (int quality : {85, 75, 65, 50}) {
            if (encodeImageBytes(current, "JPEG", quality, encoded) && encoded.size() <= maxEncodedRawBytes) {
                const auto reply = makeReply(encoded, QStringLiteral("image/jpeg"), current);
                if (!reply.isEmpty())
                    return reply;
            }
        }
        const int nextW = std::max(1, (current.width() * 3) / 4);
        const int nextH = std::max(1, (current.height() * 3) / 4);
        if (nextW == current.width() && nextH == current.height())
            break;
        current = current.scaled(nextW, nextH, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }

    return fail(QStringLiteral("Captured image could not be encoded within the 3 MiB limit."));
}

QString summarizeOcrText(const QString &raw, int maxChars) {
    QStringList lines;
    QSet<QString> seen;
    for (const auto &rawLine : raw.split(QLatin1Char('\n'))) {
        QString cleaned;
        cleaned.reserve(rawLine.size());
        for (QChar ch : rawLine) {
            const ushort code = ch.unicode();
            if (code == 0 || code == 0x7f || code < 0x20)
                cleaned.append(QLatin1Char(' '));
            else
                cleaned.append(ch);
        }
        cleaned = cleaned.simplified();
        if (cleaned.isEmpty())
            continue;
        if (cleaned.size() > 200)
            cleaned = cleaned.left(200).trimmed();
        const auto key = cleaned.toLower();
        if (seen.contains(key))
            continue;
        seen.insert(key);
        lines.append(cleaned);
    }
    if (lines.isEmpty())
        return {};

    const auto separator = QStringLiteral(" | ");
    const auto joined = lines.join(separator);
    if (joined.size() <= maxChars)
        return joined;

    const auto ellipsis = QStringLiteral(" ... ");
    const int ellipsisLen = static_cast<int>(ellipsis.size());
    if (maxChars <= ellipsisLen + 8)
        return joined.left(maxChars);

    const int headBudget = std::max(32, ((maxChars - ellipsisLen) * 42) / 100);
    const int tailBudget = std::max(32, maxChars - ellipsisLen - headBudget);

    QStringList head;
    int headLen = 0;
    int headCount = 0;
    for (const auto &line : lines) {
        const int cost = static_cast<int>(line.size()) + (head.isEmpty() ? 0 : static_cast<int>(separator.size()));
        if (!head.isEmpty() && headLen + cost > headBudget)
            break;
        head.append(line);
        headLen += cost;
        ++headCount;
        if (headLen >= headBudget)
            break;
    }

    QStringList tail;
    int tailLen = 0;
    for (int i = static_cast<int>(lines.size()) - 1; i >= headCount; --i) {
        const auto &line = lines[i];
        const int cost = static_cast<int>(line.size()) + (tail.isEmpty() ? 0 : static_cast<int>(separator.size()));
        if (!tail.isEmpty() && tailLen + cost > tailBudget)
            break;
        tail.prepend(line);
        tailLen += cost;
        if (tailLen >= tailBudget)
            break;
    }

    if (tail.isEmpty())
        return joined.left(maxChars);

    const auto headText = head.join(separator);
    const auto tailText = tail.join(separator);
    const auto combined = headText + ellipsis + tailText;
    if (combined.size() <= maxChars)
        return combined;

    const auto clampedHead = headText.left(headBudget);
    const int remTail = std::max(0, maxChars - static_cast<int>(clampedHead.size()) - ellipsisLen);
    return clampedHead + ellipsis + tailText.right(remTail);
}

QJsonObject runLocalOcr(const QImage &captured, int maxChars, bool numeric) {
    QImage ocrImg = captured;
    if (ocrImg.width() > maxOcrImageDim || ocrImg.height() > maxOcrImageDim)
        ocrImg = ocrImg.scaled(maxOcrImageDim, maxOcrImageDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);

    QByteArray pngBytes;
    if (!encodeImageBytes(ocrImg, "PNG", -1, pngBytes) || pngBytes.isEmpty())
        return fail(QStringLiteral("Failed to prepare image for local OCR."));

    QProcess proc;
    QProcessEnvironment env;
    const auto sysEnv = QProcessEnvironment::systemEnvironment();
    for (const auto *var : {"PATH", "TESSDATA_PREFIX", "LD_LIBRARY_PATH"}) {
        const auto key = QLatin1String(var);
        if (sysEnv.contains(key))
            env.insert(key, sysEnv.value(key));
    }
    env.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8"));
    env.insert(QStringLiteral("OMP_THREAD_LIMIT"), QStringLiteral("1"));
    proc.setProcessEnvironment(env);

    QStringList options{"stdin", "stdout", "-l", "eng", "--psm", numeric ? "7" : "3"};
    if (numeric)
        options << "-c" << "tessedit_char_whitelist=0123456789-.,";
    proc.start("tesseract", options);
    if (!proc.waitForStarted(1000))
        return fail(QStringLiteral("Local OCR engine (tesseract) could not be started."));

    proc.write(pngBytes);
    proc.closeWriteChannel();
    if (!proc.waitForFinished(5000)) {
        proc.kill();
        proc.waitForFinished(200);
        return fail(QStringLiteral("Local OCR timed out."));
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        const auto errMsg = QString::fromUtf8(proc.readAllStandardError()).simplified().left(200);
        return fail(errMsg.isEmpty() ? QStringLiteral("Local OCR failed.")
                                     : QStringLiteral("Local OCR failed: %1").arg(errMsg));
    }

    const auto rawOut = QString::fromUtf8(proc.readAllStandardOutput().left(128 * 1024));
    return {{"text", summarizeOcrText(rawOut, maxChars)}};
}

} // namespace

namespace WindowCapture {

bool image(const QJsonObject &window, WindowDriver::PinnedTarget &pinned, QImage &out, QString *error, bool *hidden,
           int *firstButtonY, QJsonArray *controls, bool allowNameless) {
    const WindowDriver::PinOptions options{.requireProcessIdentity = true, .requireWaylandDisplay = true, .allowNameless = allowNameless};
    bool unseen = false;
    if (!hidden)
        hidden = &unseen;
    if (!WindowDriver::pinTarget(window, pinned, error, options)
        || !WindowDriver::verifyCaptureAccessibility(pinned, error, nullptr, hidden)
        || !captureToplevelImage(pinned, out, *error))
        return false;
    if (WindowDriver::verifyCaptureAccessibility(pinned, error, firstButtonY, hidden, controls))
        return true;
    out = {};
    return false;
}

// Providers shrink larger pictures themselves and then answer with positions in a size Hexpert never sees.
QImage forProvider(const QImage &image) {
    return std::max(image.width(), image.height()) <= screenshotLimit ? image
        : image.scaled(screenshotLimit, screenshotLimit, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

QJsonObject encoded(const QImage &image) {
    return encodeBoundedImageReply(image, image.width(), image.height());
}

QJsonObject perform(const QJsonObject &window, const QString &tool, const QJsonObject &arguments) {
    const bool isScreenshot = (tool == QStringLiteral("computer_screenshot"));
    const bool isZoom = (tool == QStringLiteral("computer_zoom"));
    const bool isOcr = (tool == QStringLiteral("computer_ocr"));
    if (!isScreenshot && !isZoom && !isOcr)
        return fail(QStringLiteral("Unsupported tool '%1'.").arg(tool));

    int zoomX = 0;
    int zoomY = 0;
    int zoomW = 0;
    int zoomH = 0;
    QString error;
    if (isZoom && !parseZoomRect(arguments, zoomX, zoomY, zoomW, zoomH, error))
        return fail(error);

    int ocrMaxChars = defaultOcrMaxChars;
    if (isOcr && arguments.contains(QStringLiteral("max_chars"))) {
        qint64 parsedMax = 0;
        if (!parsePositiveInteger(arguments.value(QStringLiteral("max_chars")), parsedMax))
            return fail(QStringLiteral("computer_ocr max_chars must be a positive integer."));
        ocrMaxChars = static_cast<int>(std::clamp<qint64>(parsedMax, minOcrMaxChars, maxOcrMaxChars));
    }

    WindowDriver::PinnedTarget pinned;
    QImage captured;
    bool hidden = false;
    int keypadTop = 0;
    const bool calculator = isOcr && window["class"].toString() == "omacalc";
    if (!image(window, pinned, captured, &error, &hidden, calculator ? &keypadTop : nullptr))
        return fail(error);
    if (hidden && !arguments["near_only"].toBool()) {
        const auto lines = ScreenReader::recognize(captured, &error);
        if (!error.isEmpty())
            return fail(error);
        if (ScreenReader::asksForPassword(lines))
            return fail(QStringLiteral("This window asks for a password. The user has to do this part."));
    }

    const int originalWidth = captured.width();
    const int originalHeight = captured.height();

    if (isScreenshot) {
        auto reply = encodeBoundedImageReply(forProvider(captured), originalWidth, originalHeight);
        reply.insert("ok", !reply.contains("error"));
        if (hidden)
            reply.insert("source", "screen");
        return reply;
    }

    if (isZoom) {
        const double scale = std::max(1.0, double(std::max(originalWidth, originalHeight)) / screenshotLimit);
        zoomX = int(zoomX * scale);
        zoomY = int(zoomY * scale);
        zoomW = int(zoomW * scale);
        zoomH = int(zoomH * scale);
        if (zoomX >= originalWidth || zoomY >= originalHeight
            || zoomX + zoomW > originalWidth || zoomY + zoomH > originalHeight) {
            return fail(QStringLiteral("Zoom region is outside the captured window (%1x%2).")
                            .arg(int(originalWidth / scale))
                            .arg(int(originalHeight / scale)));
        }
        const QImage cropped = captured.copy(zoomX, zoomY, zoomW, zoomH);
        return encodeBoundedImageReply(cropped, originalWidth, originalHeight);
    }

    if (calculator) {
        // OMAcalc exposes its keys to AT-SPI but draws the display without an accessible label.
        if (keypadTop <= 0 || keypadTop >= pinned.winH)
            return fail(QStringLiteral("Could not locate the calculator display."));
        const double keypad = 1.0 * originalHeight * keypadTop / pinned.winH;
        const int top = qRound(keypad * 0.27);
        const int height = qRound(keypad * 0.58);
        if (height < 16)
            return fail(QStringLiteral("Calculator display is too small to read."));
        captured = captured.copy(0, top, originalWidth, height).convertToFormat(QImage::Format_Grayscale8);
        if (captured.constScanLine(height / 2)[0] < 128)
            captured.invertPixels();
        QRect digits;
        for (int y = 0; y < height; ++y) {
            const auto *row = captured.constScanLine(y);
            for (int x = 0; x < originalWidth; ++x)
                if (row[x] < 160)
                    digits |= QRect(x, y, 1, 1);
        }
        if (digits.isEmpty())
            return fail(QStringLiteral("Could not read the calculator display."));
        captured = captured.copy(digits.adjusted(-12, -12, 12, 12).intersected(captured.rect()));
    }
    return runLocalOcr(captured, ocrMaxChars, calculator);
}

} // namespace WindowCapture
