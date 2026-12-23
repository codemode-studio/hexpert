#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/ViewHitTester.hpp>
#include <hyprland/src/desktop/state/ViewState.hpp>
#include <hyprland/src/desktop/view/LayerSurface.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/devices/IHID.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/ipc/s1/S1.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/managers/SessionLockManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/protocols/FocusGrab.hpp>
#include <hyprland/src/protocols/InputCapture.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/protocols/core/DataDevice.hpp>
#include <hyprland/src/protocols/core/Seat.hpp>
#include <wlr-layer-shell-unstable-v1.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <filesystem>
#include <limits>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <memory>
#include <optional>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>
#include <wayland-server-core.h>

namespace {

constexpr std::string_view kCommandPrefix = "hexpert-gesture ";
constexpr size_t kMaxRequestBytes = 4096;
constexpr size_t kMaxProcBytes = 16384;
constexpr size_t kMaxDragPoints = 64;
constexpr int kDragStepIntervalMs = 8;
constexpr int64_t kMaxDragDurationMs = 950;
constexpr double kFrameTolerance = 1.0;
constexpr double kMaxCoordAbs = 1e6;

HANDLE pluginHandle = nullptr;
SP<IPC::Socket1::SCommand> gestureCommand;

struct Hover {
    Vector2D original;
    Vector2D current;
};
std::optional<Hover> hover;
CHyprSignalListener button, axis, focusChange;

void restorePointer() {
    if (!hover)
        return;
    const auto saved = *hover;
    hover.reset();
    if (!g_pSeatManager || g_pSeatManager->m_state.pointerFocus.expired()
        || g_pSeatManager->m_lastLocalCoords != saved.current)
        return;
    g_pSeatManager->sendPointerMotion(Time::millis(Time::steadyNow()), saved.original);
    g_pSeatManager->sendPointerFrame();
}

struct ScopedFd {
    int fd = -1;
    ScopedFd() = default;
    explicit ScopedFd(int f) : fd(f) {}
    ~ScopedFd() { reset(); }
    ScopedFd(const ScopedFd &) = delete;
    ScopedFd &operator=(const ScopedFd &) = delete;
    ScopedFd(ScopedFd &&other) noexcept : fd(other.fd) { other.fd = -1; }
    ScopedFd &operator=(ScopedFd &&other) noexcept {
        if (this != &other) {
            reset();
            fd = other.fd;
            other.fd = -1;
        }
        return *this;
    }
    void reset() {
        if (fd >= 0) {
            close(fd);
            fd = -1;
        }
    }
    explicit operator bool() const { return fd >= 0; }
};

bool pidfdExited(int fd) {
    if (fd < 0)
        return true;
    struct pollfd pfd{.fd = fd, .events = POLLIN, .revents = 0};
    for (;;) {
        const int r = poll(&pfd, 1, 0);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return true;
        }
        return r > 0 || (pfd.revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)) != 0;
    }
}

uint32_t nextTimeMs(uint32_t &lastTimeMs) {
    const auto now = static_cast<uint32_t>(Time::millis(Time::steadyNow()));
    if (lastTimeMs != 0 && static_cast<int32_t>(now - lastTimeMs) <= 0)
        ++lastTimeMs;
    else
        lastTimeMs = now;
    return lastTimeMs;
}

bool readProcFile(int dirFd, const char *name, std::string &out) {
    out.clear();
    ScopedFd file(openat(dirFd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (!file)
        return false;
    char buf[1024];
    for (;;) {
        const ssize_t n = read(file.fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return true;
        if (out.size() + static_cast<size_t>(n) > kMaxProcBytes)
            return false;
        out.append(buf, static_cast<size_t>(n));
    }
}

bool parseUint64Base10(std::string_view sv, uint64_t &out) {
    if (sv.empty() || sv.size() > 20)
        return false;
    for (const char c : sv) {
        if (c < '0' || c > '9')
            return false;
    }
    uint64_t val = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val, 10);
    if (ec != std::errc{} || ptr != sv.data() + sv.size())
        return false;
    out = val;
    return true;
}

bool parseHexUint64(std::string_view sv, uint64_t &out) {
    if (sv.empty() || sv.size() > 16)
        return false;
    for (const char c : sv) {
        const bool digit = (c >= '0' && c <= '9');
        const bool lower = (c >= 'a' && c <= 'f');
        const bool upper = (c >= 'A' && c <= 'F');
        if (!digit && !lower && !upper)
            return false;
    }
    uint64_t val = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val, 16);
    if (ec != std::errc{} || ptr != sv.data() + sv.size())
        return false;
    out = val;
    return true;
}

bool parseDecimal(std::string_view sv, bool allowNegative, double &out) {
    if (sv.empty() || sv.size() > 32)
        return false;
    size_t pos = 0;
    if (sv[pos] == '-') {
        if (!allowNegative || sv.size() == 1)
            return false;
        ++pos;
    }
    bool sawIntDigit = false;
    while (pos < sv.size() && sv[pos] >= '0' && sv[pos] <= '9') {
        sawIntDigit = true;
        ++pos;
    }
    if (!sawIntDigit)
        return false;
    if (pos < sv.size()) {
        if (sv[pos] != '.')
            return false;
        ++pos;
        bool sawFracDigit = false;
        while (pos < sv.size() && sv[pos] >= '0' && sv[pos] <= '9') {
            sawFracDigit = true;
            ++pos;
        }
        if (!sawFracDigit || pos != sv.size())
            return false;
    }
    double val = 0.0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val, std::chars_format::fixed);
    if (ec != std::errc{} || ptr != sv.data() + sv.size() || !std::isfinite(val))
        return false;
    if (std::abs(val) > kMaxCoordAbs)
        return false;
    out = (val == 0.0) ? 0.0 : val;
    return true;
}

std::vector<std::string_view> splitWhitespace(std::string_view sv) {
    std::vector<std::string_view> tokens;
    size_t i = 0;
    while (i < sv.size()) {
        while (i < sv.size() && (sv[i] == ' ' || sv[i] == '\t' || sv[i] == '\r' || sv[i] == '\n'))
            ++i;
        const size_t start = i;
        while (i < sv.size() && sv[i] != ' ' && sv[i] != '\t' && sv[i] != '\r' && sv[i] != '\n')
            ++i;
        if (i > start)
            tokens.push_back(sv.substr(start, i - start));
    }
    return tokens;
}

bool parseStatus(std::string_view text, uid_t expectedUid, pid_t &ppidOut) {
    bool sawState = false;
    bool sawPpid = false;
    bool sawUid = false;
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t nl = text.find('\n', pos);
        const std::string_view line = (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;

        if (line.starts_with("State:")) {
            if (sawState)
                return false;
            const auto fields = splitWhitespace(line.substr(6));
            if (fields.empty() || fields[0].empty())
                return false;
            const char st = fields[0][0];
            if (st == 'Z' || st == 'X' || st == 'x')
                return false;
            sawState = true;
        } else if (line.starts_with("PPid:")) {
            if (sawPpid)
                return false;
            const auto fields = splitWhitespace(line.substr(5));
            uint64_t parsed = 0;
            if (fields.size() != 1 || !parseUint64Base10(fields[0], parsed)
                || parsed <= 1 || parsed > static_cast<uint64_t>(std::numeric_limits<pid_t>::max()))
                return false;
            ppidOut = static_cast<pid_t>(parsed);
            sawPpid = true;
        } else if (line.starts_with("Uid:")) {
            if (sawUid)
                return false;
            const auto fields = splitWhitespace(line.substr(4));
            if (fields.size() != 4)
                return false;
            for (const auto f : fields) {
                uint64_t parsed = 0;
                if (!parseUint64Base10(f, parsed) || parsed != static_cast<uint64_t>(expectedUid))
                    return false;
            }
            sawUid = true;
        }
    }
    return sawState && sawPpid && sawUid;
}

bool parseStat(std::string_view text, pid_t expectedPpid, uint64_t &startTimeOut) {
    const size_t closeParen = text.rfind(')');
    if (closeParen == std::string_view::npos || closeParen + 2 >= text.size() || text[closeParen + 1] != ' ')
        return false;
    const auto fields = splitWhitespace(text.substr(closeParen + 2));
    // Field 3 (state) is index 0, field 4 (ppid) is index 1, field 22 (starttime) is index 19.
    if (fields.size() <= 19 || fields[0].size() != 1)
        return false;
    const char st = fields[0][0];
    if (st == 'Z' || st == 'X' || st == 'x')
        return false;
    uint64_t ppid = 0;
    if (!parseUint64Base10(fields[1], ppid) || ppid != static_cast<uint64_t>(expectedPpid))
        return false;
    return parseUint64Base10(fields[19], startTimeOut);
}

bool parseCmdline(std::string_view raw, std::vector<std::string> &argsOut) {
    argsOut.clear();
    if (raw.empty() || raw.back() != '\0')
        return false;
    size_t pos = 0;
    while (pos < raw.size()) {
        const size_t nul = raw.find('\0', pos);
        if (nul == std::string_view::npos)
            return false;
        argsOut.emplace_back(raw.substr(pos, nul - pos));
        pos = nul + 1;
    }
    return !argsOut.empty();
}

bool resolveExpectedBinary(std::string &pathOut, struct stat &statOut) {
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void *>(&resolveExpectedBinary), &info) == 0
        || !info.dli_fname || info.dli_fname[0] == '\0')
        return false;
    std::error_code ec;
    const auto soPath = std::filesystem::canonical(info.dli_fname, ec);
    if (ec || soPath.empty())
        return false;
    const auto expectedBin = std::filesystem::canonical(soPath.parent_path() / "hexpert", ec);
    if (ec || expectedBin.empty())
        return false;
    struct stat st{};
    if (stat(expectedBin.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    pathOut = expectedBin.native();
    statOut = st;
    return true;
}

bool verifyProcessExe(int dirFd, std::string_view expectedPath, const struct stat &expectedStat) {
    char linkBuf[PATH_MAX + 1];
    const ssize_t n = readlinkat(dirFd, "exe", linkBuf, PATH_MAX);
    if (n <= 0 || n >= PATH_MAX)
        return false;
    if (std::string_view(linkBuf, static_cast<size_t>(n)) != expectedPath)
        return false;
    struct stat exeStat{};
    if (fstatat(dirFd, "exe", &exeStat, 0) != 0 || !S_ISREG(exeStat.st_mode))
        return false;
    return exeStat.st_dev == expectedStat.st_dev && exeStat.st_ino == expectedStat.st_ino;
}

struct ProcIdentity {
    pid_t ppid = 0;
    uint64_t startTime = 0;
    std::vector<std::string> args;
};

bool verifyProcIdentity(pid_t pid, uid_t expectedUid, std::string_view expectedPath,
                        const struct stat &expectedStat, ProcIdentity &out) {
    if (pid <= 1)
        return false;
    const std::string procDir = "/proc/" + std::to_string(pid);
    ScopedFd dirFd(open(procDir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!dirFd)
        return false;
    struct stat dirStat{};
    if (fstat(dirFd.fd, &dirStat) != 0 || !S_ISDIR(dirStat.st_mode) || dirStat.st_uid != expectedUid)
        return false;

    std::string statusText;
    std::string statText;
    std::string cmdlineRaw;
    if (!readProcFile(dirFd.fd, "status", statusText) || !parseStatus(statusText, expectedUid, out.ppid))
        return false;
    if (!readProcFile(dirFd.fd, "stat", statText) || !parseStat(statText, out.ppid, out.startTime))
        return false;
    if (!verifyProcessExe(dirFd.fd, expectedPath, expectedStat))
        return false;
    if (!readProcFile(dirFd.fd, "cmdline", cmdlineRaw) || !parseCmdline(cmdlineRaw, out.args))
        return false;
    return verifyProcessExe(dirFd.fd, expectedPath, expectedStat);
}

bool verifyPeer(pid_t peerPid, pid_t& parentPid) {
    const pid_t selfPid = getpid();
    if (peerPid <= 1 || peerPid == selfPid)
        return false;
    const uid_t myUid = geteuid();
    if (myUid != getuid())
        return false;

    std::string expectedPath;
    struct stat expectedStat{};
    if (!resolveExpectedBinary(expectedPath, expectedStat))
        return false;

    ProcIdentity peer;
    if (!verifyProcIdentity(peerPid, myUid, expectedPath, expectedStat, peer))
        return false;
    if (peer.args.size() != 2 || peer.args[0].empty() || peer.args[1] != "--action-worker")
        return false;

    if (peer.ppid <= 1 || peer.ppid == peerPid || peer.ppid == selfPid)
        return false;
    ProcIdentity parent;
    if (!verifyProcIdentity(peer.ppid, myUid, expectedPath, expectedStat, parent))
        return false;
    if (parent.args.empty() || parent.args[0].empty())
        return false;
    for (size_t i = 1; i < parent.args.size(); ++i) {
        if (parent.args[i] == "--action-worker")
            return false;
    }
    parentPid = peer.ppid;
    return parent.startTime <= peer.startTime;
}

enum class GestureOp : uint8_t {
    Click = 0,
    Hover,
    Drag,
};

struct GestureCommand {
    pid_t pid = 0;
    uintptr_t address = 0;
    uint64_t stableId = 0;
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
    GestureOp op = GestureOp::Click;
    uint32_t count = 0;
    std::vector<Vector2D> points;
};

bool parseCommand(std::string_view raw, GestureCommand &out) {
    if (raw.size() > kMaxRequestBytes || !raw.starts_with(kCommandPrefix))
        return false;
    for (const char ch : raw) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c > 0x7E)
            return false;
    }

    std::vector<std::string_view> tokens;
    size_t pos = 0;
    while (pos < raw.size()) {
        const size_t sp = raw.find(' ', pos);
        const std::string_view tok = (sp == std::string_view::npos) ? raw.substr(pos) : raw.substr(pos, sp - pos);
        if (tok.empty())
            return false;
        tokens.push_back(tok);
        if (sp == std::string_view::npos)
            break;
        pos = sp + 1;
        if (pos == raw.size())
            return false;
    }

    if (tokens.size() < 12 || tokens[0] != "hexpert-gesture")
        return false;

    uint64_t pidVal = 0;
    if (!parseUint64Base10(tokens[1], pidVal)
        || pidVal == 0 || pidVal > static_cast<uint64_t>(std::numeric_limits<pid_t>::max()))
        return false;
    out.pid = static_cast<pid_t>(pidVal);

    uint64_t addrVal = 0;
    if (!tokens[2].starts_with("0x") || !parseHexUint64(tokens[2].substr(2), addrVal)
        || addrVal == 0 || addrVal > std::numeric_limits<uintptr_t>::max())
        return false;
    out.address = static_cast<uintptr_t>(addrVal);

    if (!parseHexUint64(tokens[3], out.stableId) || out.stableId == 0)
        return false;

    if (!parseDecimal(tokens[4], true, out.x) || !parseDecimal(tokens[5], true, out.y)
        || !parseDecimal(tokens[6], false, out.w) || !parseDecimal(tokens[7], false, out.h)
        || out.w <= 0.0 || out.h <= 0.0)
        return false;

    if (tokens[8] == "click")
        out.op = GestureOp::Click;
    else if (tokens[8] == "hover")
        out.op = GestureOp::Hover;
    else if (tokens[8] == "drag")
        out.op = GestureOp::Drag;
    else
        return false;

    uint64_t countVal = 0;
    if (!parseUint64Base10(tokens[9], countVal))
        return false;

    const size_t coordTokens = tokens.size() - 10;
    if ((coordTokens % 2) != 0)
        return false;
    const size_t pointCount = coordTokens / 2;

    if (out.op == GestureOp::Click) {
        if (countVal < 1 || countVal > 3 || pointCount != 1)
            return false;
    } else if (out.op == GestureOp::Hover) {
        if (countVal != 1 || pointCount != 1)
            return false;
    } else {
        if (countVal != 1 || pointCount < 2 || pointCount > kMaxDragPoints)
            return false;
    }
    out.count = static_cast<uint32_t>(countVal);

    out.points.clear();
    out.points.reserve(pointCount);
    for (size_t i = 0; i < pointCount; ++i) {
        double px = 0.0;
        double py = 0.0;
        if (!parseDecimal(tokens[10 + i * 2], true, px) || !parseDecimal(tokens[10 + i * 2 + 1], true, py))
            return false;
        out.points.emplace_back(px, py);
    }
    return true;
}

bool hasPressedButton(const SP<CWLPointerResource> &ptr, uint32_t code) {
    return ptr && std::find(ptr->m_pressedButtons.begin(), ptr->m_pressedButtons.end(), code)
        != ptr->m_pressedButtons.end();
}

bool containsPointer(const std::vector<WP<CWLPointerResource>> &list, const SP<CWLPointerResource> &target) {
    for (const auto &wp : list) {
        if (wp.lock() == target)
            return true;
    }
    return false;
}

bool hasBusyInputState(const std::vector<WP<CWLPointerResource>> *allowedPressed = nullptr) {
    if (g_pInputManager->hasHeldButtons() || g_pInputManager->m_focusHeldByButtons
        || g_pInputManager->m_refocusHeldByButtons || g_pInputManager->getClickMode() != CLICKMODE_DEFAULT)
        return true;
    if (g_pInputManager->isConstrained() || g_pInputManager->isLocked()
        || g_pInputManager->pointerConstraints().nativeActive()
        || g_pInputManager->pointerConstraints().locked()
        || g_pInputManager->pointerConstraints().blocksAbsoluteMotion())
        return true;
    if (g_pSeatManager->m_seatGrab || !g_pSeatManager->m_state.touchFocus.expired())
        return true;
    if (g_pInputManager->m_touchData.workspaceSwipe.has_value()
        || !g_pInputManager->m_touchData.consumedTouches.empty())
        return true;
    if (PROTO::data && PROTO::data->dndActive())
        return true;
    if (PROTO::inputCapture && PROTO::inputCapture->isCaptured())
        return true;
    if (g_layoutManager && g_layoutManager->dragController()
        && g_layoutManager->dragController()->mode() != MBIND_INVALID)
        return true;
    if (PROTO::focusGrab) {
        for (const auto &grab : PROTO::focusGrab->m_grabs) {
            if (grab && grab->m_grabActive)
                return true;
        }
    }
    for (const auto &ptr : PROTO::seat->m_pointers) {
        if (!ptr)
            continue;
        if (allowedPressed && containsPointer(*allowedPressed, ptr)) {
            if (ptr->m_pressedButtons.size() != 1 || ptr->m_pressedButtons[0] != BTN_LEFT)
                return true;
        } else if (!ptr->m_pressedButtons.empty()) {
            return true;
        }
    }
    return false;
}

struct ValidatedTarget {
    PHLWINDOW window;
    PHLMONITOR monitor;
    CBox box;
    SP<CWLSurfaceResource> rootSurface;
    SP<CWLSeatResource> pointerSeat;
    SP<CWLSeatResource> keyboardSeat;
    std::vector<SP<CWLPointerResource>> focusedPointers;
};

const char *validateTarget(const GestureCommand &cmd,
                           const std::vector<WP<CWLPointerResource>> *allowedPressed,
                           ValidatedTarget &out, pid_t parentPid = 0) {
    out = {};
    if (!g_pCompositor || g_pCompositor->m_isShuttingDown || !g_pCompositor->m_sessionActive
        || !g_pCompositor->m_dpmsStateOn || !g_pSeatManager || !g_pInputManager || !PROTO::seat
        || !Desktop::focusState() || !Desktop::viewState())
        return "compositor unavailable";

    if (!g_pSessionLockManager || g_pSessionLockManager->isSessionLocked()
        || g_pSessionLockManager->clientLocked() || g_pSessionLockManager->anySessionLockSurfacesPresent())
        return "session locked";

    if (!(PROTO::seat->m_currentCaps & HID_INPUT_CAPABILITY_POINTER))
        return "no pointer capability";

    if (hasBusyInputState(allowedPressed))
        return "input busy";

    const auto window = Desktop::focusState()->window();
    if (!Desktop::View::validMapped(window) || !Desktop::focusState()->isWindowActive(window))
        return "no active window";
    if (window->type() != Desktop::View::VIEW_TYPE_WINDOW)
        return "not native wayland";

    const auto &backend = window->backend();
    if (!backend.valid() || !backend.isMapped()
        || backend.type() != Desktop::View::eBackendType::WINDOW_BACKEND_WAYLAND || backend.isX11())
        return "not native wayland";
    const auto traits = backend.traits();
    if (traits.overrideRedirect || traits.preventsFocus || !traits.wantsFocus)
        return "not native wayland";

    if (reinterpret_cast<uintptr_t>(window.get()) != cmd.address
        || backend.pid() <= 1 || backend.pid() != cmd.pid
        || window->metadata().stableID() == 0 || window->metadata().stableID() != cmd.stableId)
        return "target mismatch";

    if (!window->mapped() || window->isHidden() || !window->acceptsInput() || !window->focusAvailable()
        || !window->alphaNonZero() || window->isBlockedByFullscreen() || window->isFadingOutUnderFullscreen())
        return "window not visible";

    const auto monitor = window->m_monitor.lock();
    const auto workspace = window->m_workspace;
    if (!monitor || !monitor->m_enabled || !monitor->m_dpmsStatus || monitor->m_isBeingLeased
        || Desktop::focusState()->monitor() != monitor || !workspace || !workspace->visible())
        return "window not visible";
    if (window->onSpecialWorkspace()) {
        if (monitor->m_activeSpecialWorkspace != workspace)
            return "window not visible";
    } else if (monitor->m_activeWorkspace != workspace || monitor->m_activeSpecialWorkspace) {
        return "window not visible";
    }

    const CBox box = window->getWindowMainSurfaceBox();
    const CBox goal = window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_GOAL);
    if (!std::isfinite(box.x) || !std::isfinite(box.y) || !std::isfinite(box.w) || !std::isfinite(box.h)
        || box.w <= 0.0 || box.h <= 0.0)
        return "frame mismatch";
    if (std::abs(cmd.x - box.x) > kFrameTolerance || std::abs(cmd.y - box.y) > kFrameTolerance
        || std::abs(cmd.w - box.w) > kFrameTolerance || std::abs(cmd.h - box.h) > kFrameTolerance)
        return "frame mismatch";
    if (std::abs(goal.x - box.x) > kFrameTolerance || std::abs(goal.y - box.y) > kFrameTolerance
        || std::abs(goal.w - box.w) > kFrameTolerance || std::abs(goal.h - box.h) > kFrameTolerance)
        return "window not visible";

    const auto rootSurface = backend.surface();
    if (!rootSurface || !rootSurface->good() || !rootSurface->m_mapped || !rootSurface->client()
        || window->resource() != rootSurface)
        return "focus mismatch";

    const auto previous = g_pSeatManager->m_state.pointerFocus.lock();
    if (parentPid > 1 && previous && previous != rootSurface && previous->good() && previous->client()
        && g_pSeatManager->m_state.keyboardFocus.lock() == rootSurface
        && Desktop::focusState()->surface() == rootSurface && box.containsPoint(g_pInputManager->getMouseCoordsInternal())) {
        pid_t owner = 0;
        wl_client_get_credentials(previous->client(), &owner, nullptr, nullptr);
        if (owner == parentPid)
            g_pInputManager->refocusPointer();
    }
    const auto pointerFocus = g_pSeatManager->m_state.pointerFocus.lock();
    const auto keyboardFocus = g_pSeatManager->m_state.keyboardFocus.lock();
    const auto focusSurface = Desktop::focusState()->surface();
    const auto pointerSeat = g_pSeatManager->m_state.pointerFocusResource.lock();
    const auto keyboardSeat = g_pSeatManager->m_state.keyboardFocusResource.lock();
    if (pointerFocus != rootSurface || keyboardFocus != rootSurface || focusSurface != rootSurface)
        return "focus mismatch";
    if (!pointerSeat || !pointerSeat->good() || pointerSeat->client() != rootSurface->client()
        || !keyboardSeat || !keyboardSeat->good() || keyboardSeat->client() != rootSurface->client())
        return "focus mismatch";

    for (const auto &seatRes : PROTO::seat->m_seatResources) {
        if (!seatRes || !seatRes->good() || seatRes->client() != rootSurface->client())
            continue;
        for (const auto &wpPtr : seatRes->m_pointers) {
            const auto ptr = wpPtr.lock();
            if (!ptr || !ptr->good())
                continue;
            const auto surf = ptr->m_currentSurface.lock();
            if (surf == rootSurface)
                out.focusedPointers.push_back(ptr);
            else if (surf)
                return "focus mismatch";
        }
    }
    if (out.focusedPointers.empty())
        return "focus mismatch";

    if (allowedPressed) {
        if (out.focusedPointers.size() != allowedPressed->size())
            return "focus mismatch";
        for (const auto &wp : *allowedPressed) {
            const auto ptr = wp.lock();
            if (!ptr || !ptr->good() || ptr->m_currentSurface.lock() != rootSurface
                || ptr->m_pressedButtons.size() != 1 || ptr->m_pressedButtons[0] != BTN_LEFT)
                return "focus mismatch";
            if (std::find(out.focusedPointers.begin(), out.focusedPointers.end(), ptr) == out.focusedPointers.end())
                return "focus mismatch";
        }
    }

    out.window = window;
    out.monitor = monitor;
    out.box = box;
    out.rootSurface = rootSurface;
    out.pointerSeat = pointerSeat;
    out.keyboardSeat = keyboardSeat;
    return nullptr;
}

const char *hitTestPoint(const GestureCommand &cmd, const ValidatedTarget &target,
                         const Vector2D &pt, Vector2D &surfaceLocalOut) {
    if (pt.x < 0.0 || pt.y < 0.0 || pt.x >= cmd.w || pt.y >= cmd.h
        || pt.x >= target.box.w || pt.y >= target.box.h)
        return "out of bounds";
    const Vector2D globalPos{target.box.x + pt.x, target.box.y + pt.y};
    if (!target.monitor->logicalBox().containsPoint(globalPos))
        return "out of bounds";

    const auto hitTest = Desktop::viewState()->hitTest();
    Vector2D tmpLocal;
    PHLLS hitLayer;
    if (hitTest.layerPopupSurfaceAt(globalPos, target.monitor, &tmpLocal, &hitLayer))
        return "obscured";
    if (hitTest.layerSurfaceAt(globalPos,
            &target.monitor->m_layerSurfaceLayers[ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY], &tmpLocal, &hitLayer))
        return "obscured";
    hitLayer.reset();
    if (hitTest.layerSurfaceAt(globalPos,
            &target.monitor->m_layerSurfaceLayers[ZWLR_LAYER_SHELL_V1_LAYER_TOP], &tmpLocal, &hitLayer)
        && (!hitLayer || !hitLayer->isHiddenByFullscreen(target.monitor)))
        return "obscured";

    if (hitTest.windowAt(globalPos, Desktop::View::ALLOW_FLOATING) != target.window)
        return "obscured";
    const auto hitExt = hitTest.windowAt(globalPos, Desktop::View::ALLOW_FLOATING | Desktop::View::INPUT_EXTENTS);
    if (hitExt && hitExt != target.window)
        return "obscured";

    const auto hitSurface = hitTest.windowSurfaceAt(globalPos, target.window, surfaceLocalOut);
    if (hitSurface != target.rootSurface)
        return "wrong surface";
    if (!std::isfinite(surfaceLocalOut.x) || !std::isfinite(surfaceLocalOut.y)
        || surfaceLocalOut.x < 0.0 || surfaceLocalOut.y < 0.0)
        return "out of bounds";
    return nullptr;
}

struct ActiveDrag {
    GestureCommand cmd;
    PHLWINDOWREF window;
    WP<CWLSurfaceResource> rootSurface;
    wl_client *client = nullptr;
    WP<CWLSeatResource> pointerSeat;
    WP<CWLSeatResource> keyboardSeat;
    std::vector<WP<CWLPointerResource>> pressedPointers;
    Vector2D originalCursor;
    Vector2D original;
    Vector2D lastSentCoords;
    size_t nextIndex = 1;
    uint32_t lastTimeMs = 0;
    Time::steady_tp startedAt = Time::steadyNow();
    SP<CPromiseResolver<std::string>> resolver;
    ScopedFd pidfd;
    wl_event_source *timerSource = nullptr;
    wl_event_source *pidfdSource = nullptr;
    std::vector<CHyprSignalListener> listeners;

    void cleanupSources() {
        listeners.clear();
        if (timerSource) {
            wl_event_source_remove(timerSource);
            timerSource = nullptr;
        }
        if (pidfdSource) {
            wl_event_source_remove(pidfdSource);
            pidfdSource = nullptr;
        }
        pidfd.reset();
    }

    ~ActiveDrag() { cleanupSources(); }
};

std::unique_ptr<ActiveDrag> activeDrag;

void finishDrag(std::string reply) {
    if (!activeDrag)
        return;
    auto drag = std::move(activeDrag);
    drag->cleanupSources();

    const auto surf = drag->rootSurface.lock();
    const auto seatRes = drag->pointerSeat.lock();
    bool sentEvent = false;

    if (surf && surf->good() && surf->client() == drag->client) {
        const uint32_t releaseTime = nextTimeMs(drag->lastTimeMs);
        for (const auto &wpPtr : drag->pressedPointers) {
            const auto ptr = wpPtr.lock();
            if (!ptr || !ptr->good() || ptr->m_currentSurface.lock() != surf || !hasPressedButton(ptr, BTN_LEFT))
                continue;
            ptr->sendButton(releaseTime, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
            ptr->sendFrame();
            sentEvent = true;
        }

        if (g_pSeatManager && surf->m_mapped && g_pSeatManager->m_state.pointerFocus.lock() == surf
            && seatRes && seatRes->good()
            && g_pSeatManager->m_state.pointerFocusResource.lock() == seatRes
            && g_pSeatManager->m_lastLocalCoords == drag->lastSentCoords) {
            Vector2D restorePos = drag->original;
            if (g_pInputManager && Desktop::viewState()) {
                if (const auto win = drag->window.lock(); Desktop::View::validMapped(win)) {
                    Vector2D curLocal;
                    if (Desktop::viewState()->hitTest().windowSurfaceAt(
                            g_pInputManager->getMouseCoordsInternal(), win, curLocal) == surf
                        && std::isfinite(curLocal.x) && std::isfinite(curLocal.y)
                        && curLocal.x >= 0.0 && curLocal.y >= 0.0) {
                        restorePos = curLocal;
                    }
                }
            }
            if (restorePos != drag->lastSentCoords) {
                g_pSeatManager->sendPointerMotion(nextTimeMs(drag->lastTimeMs), restorePos);
                g_pSeatManager->sendPointerFrame();
                sentEvent = true;
            }
        }

        if (sentEvent && surf->good() && surf->client() == drag->client)
            wl_client_flush(surf->client());
    }

    if (drag->resolver) {
        auto resolver = std::move(drag->resolver);
        resolver->resolve(std::move(reply));
    }
}

void abortDrag(std::string_view reason) {
    finishDrag(std::string("drag interrupted: ") + std::string(reason));
}

bool validateActiveDragState(const ActiveDrag &drag, ValidatedTarget &targetOut, std::string &reasonOut) {
    if (const char *err = validateTarget(drag.cmd, &drag.pressedPointers, targetOut)) {
        reasonOut = err;
        return false;
    }
    if (targetOut.window != drag.window.lock()
        || targetOut.rootSurface != drag.rootSurface.lock()
        || targetOut.rootSurface->client() != drag.client
        || targetOut.pointerSeat != drag.pointerSeat.lock()
        || targetOut.keyboardSeat != drag.keyboardSeat.lock()) {
        reasonOut = "target changed";
        return false;
    }
    if (g_pInputManager->getMouseCoordsInternal() != drag.originalCursor
        || g_pSeatManager->m_lastLocalCoords != drag.lastSentCoords) {
        reasonOut = "pointer moved";
        return false;
    }
    return true;
}

void recheckDragObstruction() {
    if (!activeDrag)
        return;
    ValidatedTarget target;
    std::string reason;
    if (!validateActiveDragState(*activeDrag, target, reason)) {
        abortDrag(reason);
        return;
    }
    Vector2D local;
    const size_t curIdx = activeDrag->nextIndex > 0 ? activeDrag->nextIndex - 1 : 0;
    if (const char *err = hitTestPoint(activeDrag->cmd, target, activeDrag->cmd.points[curIdx], local)) {
        abortDrag(err);
        return;
    }
    if (activeDrag->nextIndex < activeDrag->cmd.points.size()) {
        if (const char *err = hitTestPoint(activeDrag->cmd, target, activeDrag->cmd.points[activeDrag->nextIndex], local)) {
            abortDrag(err);
            return;
        }
    }
}

int onWorkerExit(int, uint32_t, void *data) {
    if (!activeDrag || activeDrag.get() != data)
        return 0;
    abortDrag("worker exited");
    return 0;
}

int onDragTimer(void *data) {
    if (!activeDrag || activeDrag.get() != data)
        return 0;

    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        Time::steadyNow() - activeDrag->startedAt).count();
    if (elapsedMs >= kMaxDragDurationMs) {
        abortDrag("timeout");
        return 0;
    }
    if (pidfdExited(activeDrag->pidfd.fd)) {
        abortDrag("worker exited");
        return 0;
    }

    ValidatedTarget target;
    std::string reason;
    if (!validateActiveDragState(*activeDrag, target, reason)) {
        abortDrag(reason);
        return 0;
    }

    if (activeDrag->nextIndex < activeDrag->cmd.points.size()) {
        Vector2D surfaceLocal;
        if (const char *err = hitTestPoint(
                activeDrag->cmd, target, activeDrag->cmd.points[activeDrag->nextIndex], surfaceLocal)) {
            abortDrag(err);
            return 0;
        }
        g_pSeatManager->sendPointerMotion(nextTimeMs(activeDrag->lastTimeMs), surfaceLocal);
        g_pSeatManager->sendPointerFrame();
        if (g_pSeatManager->m_lastLocalCoords != surfaceLocal) {
            abortDrag("motion blocked");
            return 0;
        }
        wl_client_flush(target.rootSurface->client());
        activeDrag->lastSentCoords = g_pSeatManager->m_lastLocalCoords;
        ++activeDrag->nextIndex;

        if (!activeDrag->timerSource
            || wl_event_source_timer_update(activeDrag->timerSource, kDragStepIntervalMs) < 0) {
            abortDrag("timer failed");
        }
        return 0;
    }

    Vector2D finalLocal;
    if (const char *err = hitTestPoint(activeDrag->cmd, target, activeDrag->cmd.points.back(), finalLocal)) {
        abortDrag(err);
        return 0;
    }
    finishDrag("ok");
    return 0;
}

void attachDragListeners(ActiveDrag &drag, const ValidatedTarget &target) {
    auto &bus = Event::bus()->m_events;
    auto onAbort = [](const char *reason) {
        return [reason]() { abortDrag(reason); };
    };

    drag.listeners.push_back(bus.input.mouse.move.listen(onAbort("pointer motion")));
    drag.listeners.push_back(bus.input.mouse.button.listen(onAbort("pointer button")));
    drag.listeners.push_back(bus.input.mouse.axis.listen(onAbort("pointer axis")));
    drag.listeners.push_back(bus.input.keyboard.key.listen(onAbort("key")));
    drag.listeners.push_back(bus.input.keyboard.focus.listen(onAbort("focus")));
    drag.listeners.push_back(bus.input.touch.down.listen(onAbort("touch")));
    drag.listeners.push_back(bus.input.touch.up.listen(onAbort("touch")));
    drag.listeners.push_back(bus.input.touch.motion.listen(onAbort("touch")));
    drag.listeners.push_back(bus.input.touch.cancel.listen(onAbort("touch")));
    drag.listeners.push_back(bus.input.tablet.axis.listen(onAbort("tablet")));
    drag.listeners.push_back(bus.input.tablet.button.listen(onAbort("tablet")));
    drag.listeners.push_back(bus.input.tablet.proximity.listen(onAbort("tablet")));
    drag.listeners.push_back(bus.input.tablet.tip.listen(onAbort("tablet")));
    drag.listeners.push_back(bus.gesture.swipe.begin.listen(onAbort("gesture")));
    drag.listeners.push_back(bus.gesture.swipe.update.listen(onAbort("gesture")));
    drag.listeners.push_back(bus.gesture.swipe.end.listen(onAbort("gesture")));
    drag.listeners.push_back(bus.gesture.pinch.begin.listen(onAbort("gesture")));
    drag.listeners.push_back(bus.gesture.pinch.update.listen(onAbort("gesture")));
    drag.listeners.push_back(bus.gesture.pinch.end.listen(onAbort("gesture")));
    drag.listeners.push_back(bus.exit.listen(onAbort("compositor exit")));

    drag.listeners.push_back(bus.window.active.listen([](const PHLWINDOW &w, Desktop::eFocusReason) {
        if (activeDrag && w != activeDrag->window.lock())
            abortDrag("active window");
    }));
    drag.listeners.push_back(bus.window.close.listen([](const PHLWINDOW &w) {
        if (activeDrag && w == activeDrag->window.lock())
            abortDrag("window closed");
    }));
    drag.listeners.push_back(bus.window.destroy.listen([](const PHLWINDOWREF &w) {
        if (activeDrag && (activeDrag->window.expired() || w.lock() == activeDrag->window.lock()))
            abortDrag("window destroyed");
    }));
    drag.listeners.push_back(bus.window.kill.listen([](const PHLWINDOW &w) {
        if (activeDrag && w == activeDrag->window.lock())
            abortDrag("window killed");
    }));
    drag.listeners.push_back(bus.window.moveToWorkspace.listen([](const PHLWINDOW &w, const PHLWORKSPACE &) {
        if (activeDrag && w == activeDrag->window.lock())
            abortDrag("window moved");
    }));
    drag.listeners.push_back(bus.window.fullscreen.listen(onAbort("fullscreen")));
    drag.listeners.push_back(bus.window.minimize.listen([](const PHLWINDOW &w, bool) {
        if (activeDrag && w == activeDrag->window.lock())
            abortDrag("window minimized");
    }));
    drag.listeners.push_back(bus.window.floating.listen([](const PHLWINDOW &w) {
        if (activeDrag && w == activeDrag->window.lock())
            abortDrag("window state");
    }));
    drag.listeners.push_back(bus.window.open.listen([]() { recheckDragObstruction(); }));
    drag.listeners.push_back(bus.layer.opened.listen([]() { recheckDragObstruction(); }));
    drag.listeners.push_back(bus.workspace.active.listen(onAbort("workspace")));
    drag.listeners.push_back(bus.workspace.specialActive.listen(onAbort("workspace")));
    drag.listeners.push_back(bus.monitor.preRemoved.listen(onAbort("monitor")));
    drag.listeners.push_back(bus.monitor.removed.listen(onAbort("monitor")));
    drag.listeners.push_back(bus.monitor.destroyMon.listen(onAbort("monitor")));
    drag.listeners.push_back(bus.monitor.layoutChanged.listen(onAbort("monitor")));

    drag.listeners.push_back(g_pSeatManager->m_events.pointerFocusChange.listen(onAbort("focus")));
    drag.listeners.push_back(g_pSeatManager->m_events.keyboardFocusChange.listen(onAbort("focus")));
    drag.listeners.push_back(g_pSeatManager->m_events.dndPointerFocusChange.listen(onAbort("dnd")));
    drag.listeners.push_back(g_pSeatManager->m_events.touchFocusChange.listen(onAbort("touch")));
    drag.listeners.push_back(g_pSessionLockManager->m_events.lock.listen(onAbort("session locked")));

    drag.listeners.push_back(target.window->m_events.destroy.listen(onAbort("window destroyed")));
    drag.listeners.push_back(target.window->m_events.unmap.listen(onAbort("window unmapped")));
    drag.listeners.push_back(target.window->m_events.hide.listen(onAbort("window hidden")));
    drag.listeners.push_back(target.window->m_events.resize.listen(onAbort("window resized")));
    drag.listeners.push_back(target.window->m_events.monitorChanged.listen(onAbort("window monitor")));
    drag.listeners.push_back(target.rootSurface->m_events.destroy.listen(onAbort("surface destroyed")));
    drag.listeners.push_back(target.rootSurface->m_events.unmap.listen(onAbort("surface unmapped")));
    drag.listeners.push_back(target.pointerSeat->m_events.destroy.listen(onAbort("seat destroyed")));
    drag.listeners.push_back(target.keyboardSeat->m_events.destroy.listen(onAbort("seat destroyed")));
    for (const auto &ptr : target.focusedPointers)
        drag.listeners.push_back(ptr->m_events.destroyed.listen(onAbort("pointer destroyed")));
}

class ButtonReleaseGuard {
  public:
    explicit ButtonReleaseGuard(uint32_t &timeMs) : m_timeMs(timeMs) {}
    ~ButtonReleaseGuard() { release(); }

    void arm() { m_pressed = true; }

    void release() {
        if (!m_pressed)
            return;
        m_pressed = false;
        if (g_pSeatManager) {
            g_pSeatManager->sendPointerButton(++m_timeMs, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
            g_pSeatManager->sendPointerFrame();
        }
    }

  private:
    uint32_t &m_timeMs;
    bool m_pressed = false;
};

IPC::Socket1::SResponse handleGestureRequest(const IPC::Socket1::SRequest &req) {
    if (req.format != IPC::Socket1::FORMAT_NORMAL || req.refresh || req.all || req.includeConfig || req.follow)
        return "invalid request";

    ScopedFd peerPidfd(req.pid > 1 ? static_cast<int>(syscall(SYS_pidfd_open, req.pid, 0)) : -1);
    pid_t parentPid = 0;
    if (!verifyPeer(req.pid, parentPid))
        return "unauthorized";

    GestureCommand cmd;
    if (!parseCommand(req.command, cmd))
        return "invalid request";

    if (activeDrag)
        return "input busy";

    ValidatedTarget target;
    if (const char *err = validateTarget(cmd, nullptr, target, parentPid))
        return err;

    std::vector<Vector2D> surfacePoints;
    surfacePoints.reserve(cmd.points.size());
    for (const auto &pt : cmd.points) {
        Vector2D surfaceLocal;
        if (const char *err = hitTestPoint(cmd, target, pt, surfaceLocal))
            return err;
        surfacePoints.push_back(surfaceLocal);
    }

    Vector2D original;
    const auto cursor = g_pInputManager->getMouseCoordsInternal();
    if (Desktop::viewState()->hitTest().windowSurfaceAt(cursor, target.window, original) != target.rootSurface)
        return "focus mismatch";

    if (cmd.op == GestureOp::Drag) {
        if (!g_pCompositor->m_wlEventLoop || !peerPidfd)
            return "compositor unavailable";
        if (pidfdExited(peerPidfd.fd))
            return "unauthorized";

        SP<CPromiseResolver<std::string>> resolver;
        auto promise = CPromise<std::string>::make([&](SP<CPromiseResolver<std::string>> r) {
            resolver = std::move(r);
        });
        if (!promise || !resolver)
            return "compositor unavailable";

        auto drag = std::make_unique<ActiveDrag>();
        drag->cmd = std::move(cmd);
        drag->window = target.window;
        drag->rootSurface = target.rootSurface;
        drag->client = target.rootSurface->client();
        drag->pointerSeat = target.pointerSeat;
        drag->keyboardSeat = target.keyboardSeat;
        drag->originalCursor = cursor;
        drag->original = original;
        drag->resolver = std::move(resolver);
        drag->pidfd = std::move(peerPidfd);

        drag->timerSource = wl_event_loop_add_timer(g_pCompositor->m_wlEventLoop, onDragTimer, drag.get());
        drag->pidfdSource = wl_event_loop_add_fd(
            g_pCompositor->m_wlEventLoop, drag->pidfd.fd,
            WL_EVENT_READABLE | WL_EVENT_HANGUP | WL_EVENT_ERROR,
            onWorkerExit, drag.get());
        if (!drag->timerSource || !drag->pidfdSource
            || wl_event_source_timer_update(drag->timerSource, kDragStepIntervalMs) < 0)
            return "compositor unavailable";

        hover.reset();
        g_pSeatManager->sendPointerMotion(nextTimeMs(drag->lastTimeMs), surfacePoints[0]);
        g_pSeatManager->sendPointerFrame();
        drag->lastSentCoords = g_pSeatManager->m_lastLocalCoords;
        if (drag->lastSentCoords != surfacePoints[0])
            return "input busy";

        const uint32_t pressTime = nextTimeMs(drag->lastTimeMs);
        for (const auto &ptr : target.focusedPointers) {
            ptr->sendButton(pressTime, BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
            ptr->sendFrame();
            if (hasPressedButton(ptr, BTN_LEFT))
                drag->pressedPointers.push_back(ptr);
        }
        if (drag->pressedPointers.size() != target.focusedPointers.size()) {
            const bool pressedAny = !drag->pressedPointers.empty();
            if (pressedAny) {
                const uint32_t releaseTime = nextTimeMs(drag->lastTimeMs);
                for (const auto &wpPtr : drag->pressedPointers) {
                    const auto ptr = wpPtr.lock();
                    if (!ptr || !ptr->good() || ptr->m_currentSurface.lock() != target.rootSurface
                        || !hasPressedButton(ptr, BTN_LEFT))
                        continue;
                    ptr->sendButton(releaseTime, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
                    ptr->sendFrame();
                }
            }
            if (original != drag->lastSentCoords) {
                g_pSeatManager->sendPointerMotion(nextTimeMs(drag->lastTimeMs), original);
                g_pSeatManager->sendPointerFrame();
            }
            wl_client_flush(target.rootSurface->client());
            return pressedAny ? "drag interrupted: focus mismatch" : "focus mismatch";
        }
        wl_client_flush(target.rootSurface->client());
        drag->nextIndex = 1;
        drag->startedAt = Time::steadyNow();
        attachDragListeners(*drag, target);
        activeDrag = std::move(drag);
        return IPC::Socket1::SResponse(std::move(promise));
    }

    hover.reset();
    uint32_t timeMs = static_cast<uint32_t>(Time::millis(Time::steadyNow()));
    g_pSeatManager->sendPointerMotion(timeMs, surfacePoints[0]);
    g_pSeatManager->sendPointerFrame();

    if (cmd.op == GestureOp::Click) {
        for (uint32_t i = 0; i < cmd.count; ++i) {
            ButtonReleaseGuard releaseGuard{timeMs};
            g_pSeatManager->sendPointerButton(++timeMs, BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
            releaseGuard.arm();
            g_pSeatManager->sendPointerFrame();
            releaseGuard.release();
        }
    }

    if (cmd.op == GestureOp::Hover) {
        hover = Hover{original, surfacePoints.front()};
    } else {
        g_pSeatManager->sendPointerMotion(++timeMs, original);
        g_pSeatManager->sendPointerFrame();
    }
    return "ok";
}

} // namespace

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    if (std::string_view(__hyprland_api_get_hash()) != __hyprland_api_get_client_hash())
        throw std::runtime_error("Rebuild Hexpert gestures against the running Hyprland version.");
    pluginHandle = handle;
    gestureCommand = HyprlandAPI::registerHyprCtlCommand(handle, IPC::Socket1::SCommand{
        .name = std::string(kCommandPrefix),
        .match = IPC::Socket1::COMMAND_MATCH_PREFIX,
        .handler = handleGestureRequest,
    });
    if (!gestureCommand) {
        pluginHandle = nullptr;
        throw std::runtime_error("Failed to register Hexpert gesture command.");
    }
    auto& mouse = Event::bus()->m_events.input.mouse;
    button = mouse.button.listen([](const auto&, auto&) { restorePointer(); });
    axis = mouse.axis.listen([](const auto&, auto&) { restorePointer(); });
    focusChange = g_pSeatManager->m_events.pointerFocusChange.listen([] { hover.reset(); });
    return {"hexpert-gestures", "Deliver scoped foreground pointer gestures for Hexpert", "Hexpert", "0.1"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    abortDrag("plugin unloaded");
    restorePointer();
    button.reset();
    axis.reset();
    focusChange.reset();
    if (pluginHandle && gestureCommand)
        HyprlandAPI::unregisterHyprCtlCommand(pluginHandle, gestureCommand);
    gestureCommand.reset();
    pluginHandle = nullptr;
}
