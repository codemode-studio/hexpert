#include <atspi/atspi.h>
#include "texttarget.h"
#include "accessibility.h"
#include "clipboard.h"
#include "desktop.h"
#include "inputmethod.h"
#include "terminal.h"
#include "webfield.h"
#include "windowdriver.h"

#include <QDeadlineTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <utility>

namespace {
template <typename T>
auto ref(T *ptr) {
    return std::unique_ptr<T, decltype(&g_object_unref)>(ptr, g_object_unref);
}

using Accessible = decltype(ref(static_cast<AtspiAccessible *>(nullptr)));
using TextIface = decltype(ref(static_cast<AtspiText *>(nullptr)));
using EditableIface = decltype(ref(static_cast<AtspiEditableText *>(nullptr)));

struct GErrorGuard {
    GError *error = nullptr;
    ~GErrorGuard() { g_clear_error(&error); }
    GError **out() {
        g_clear_error(&error);
        return &error;
    }
    explicit operator bool() const { return error != nullptr; }
};

struct Window {
    QByteArray id;
    qint64 pid = 0;
    QString app;
    bool chromium = false;
    bool terminal = false;
};

struct TargetIdentity {
    QByteArray windowId;
    qint64 pid = 0;
    QByteArray busName;
    QByteArray objectPath;
    AtspiRole role = ATSPI_ROLE_INVALID;
    bool refusesEdits = false;

    bool valid() const {
        return !windowId.isEmpty() && pid > 1 && !busName.isEmpty() && !objectPath.isEmpty()
            && role != ATSPI_ROLE_INVALID;
    }

    bool operator==(const TargetIdentity &other) const {
        return windowId == other.windowId && pid == other.pid && busName == other.busName
            && objectPath == other.objectPath && role == other.role;
    }
};

struct FieldHandle {
    TargetIdentity identity;
    Accessible field = ref<AtspiAccessible>(nullptr);
    TextIface readable = ref<AtspiText>(nullptr);
    EditableIface editable = ref<AtspiEditableText>(nullptr);
    int caret = -1;
    int length = -1;
    bool web = false;
    QString content;
    QString before;
    bool pasteable = false;

    explicit operator bool() const {
        return identity.valid() && field && readable && (web || (editable && caret >= 0 && length >= caret));
    }
};

struct EncodedText {
    QByteArray utf8;
    QString canonical;
    int codePoints = 0;
    bool valid = false;
};

EncodedText encodeText(const QString &text) {
    if (text.isEmpty())
        return {{}, {}, 0, true};
    const auto utf8 = text.toUtf8();
    if (utf8.contains('\0') || utf8.size() > std::numeric_limits<gint>::max())
        return {};
    if (!g_utf8_validate(utf8.constData(), utf8.size(), nullptr))
        return {};
    const auto count = g_utf8_strlen(utf8.constData(), utf8.size());
    if (count < 0 || count > std::numeric_limits<int>::max())
        return {};
    return {utf8, QString::fromUtf8(utf8), static_cast<int>(count), true};
}

QString normalizeSpaces(QString text) {
    text.replace(QChar(0x00A0), QLatin1Char(' '));
    return text;
}

bool allowedRole(AtspiRole role) {
    return role == ATSPI_ROLE_TEXT || role == ATSPI_ROLE_ENTRY || role == ATSPI_ROLE_PARAGRAPH;
}

bool safeStates(AtspiAccessible *node) {
    const auto states = ref(atspi_accessible_get_state_set(node));
    // GTK exposes masked single-line entries as ordinary editable text.
    return states && atspi_state_set_contains(states.get(), ATSPI_STATE_FOCUSED)
        && atspi_state_set_contains(states.get(), ATSPI_STATE_MULTI_LINE)
        && !atspi_state_set_contains(states.get(), ATSPI_STATE_SINGLE_LINE)
        && atspi_state_set_contains(states.get(), ATSPI_STATE_EDITABLE)
        && atspi_state_set_contains(states.get(), ATSPI_STATE_VISIBLE)
        && atspi_state_set_contains(states.get(), ATSPI_STATE_SENSITIVE)
        && !atspi_state_set_contains(states.get(), ATSPI_STATE_READ_ONLY);
}

bool safeField(AtspiAccessible *node, AtspiRole *roleOut = nullptr) {
    if (!node)
        return false;
    atspi_accessible_clear_cache_single(node);
    GErrorGuard err;
    const auto role = atspi_accessible_get_role(node, err.out());
    if (err || !allowedRole(role) || !safeStates(node))
        return false;
    if (roleOut)
        *roleOut = role;
    return true;
}

Window focusedWindow(const std::atomic<bool> &cancelled) {
    if (cancelled || qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE"))
        return {};
    QProcess hyprctl;
    hyprctl.start("hyprctl", {"-j", "activewindow"});
    if (!hyprctl.waitForStarted(200))
        return {};
    const QDeadlineTimer deadline(400);
    while (!hyprctl.waitForFinished(50)) {
        if (cancelled || deadline.hasExpired()) {
            hyprctl.kill();
            hyprctl.waitForFinished(200);
            return {};
        }
    }
    if (cancelled || hyprctl.exitStatus() != QProcess::NormalExit || hyprctl.exitCode() != 0)
        return {};
    const auto doc = QJsonDocument::fromJson(hyprctl.readAllStandardOutput());
    if (!doc.isObject())
        return {};
    const auto data = doc.object();
    const auto pid = data["pid"].toInteger();
    const auto address = data["address"].toString().toUtf8();
    if (address.isEmpty() || address == "0x0" || pid <= 1 || data["class"].toString().isEmpty()
        || Desktop::protectedWindow(data))
        return {};
    const QFileInfo program(QFileInfo(QString("/proc/%1/exe").arg(pid)).symLinkTarget());
    const auto name = (data["class"].toString() + " " + data["initialClass"].toString() + " " + program.fileName()).toLower();
    if (name.contains("askpass"))
        return {};
    static constexpr std::array terminals{"terminal", "alacritty", "ghostty", "kitty", "wezterm", "konsole",
            "foot", "xterm", "terminator", "tilix", "urxvt", "rxvt", "sakura", "guake", "yakuake"};
    return {address + '/' + QByteArray::number(pid), pid, data["class"].toString(),
            QFileInfo::exists(program.path() + "/chrome_100_percent.pak"),
            std::any_of(terminals.begin(), terminals.end(), [&](const char *terminal) { return name.contains(terminal); })};
}

Accessible findField(Accessible node, const std::atomic<bool> &cancelled, const QDeadlineTimer &deadline, int &budget, int depth) {
    if (!node || cancelled || deadline.hasExpired() || --budget < 0 || depth > 45)
        return ref<AtspiAccessible>(nullptr);
    atspi_accessible_clear_cache_single(node.get());
    GErrorGuard err;
    const auto role = atspi_accessible_get_role(node.get(), err.out());
    if (err || role == ATSPI_ROLE_PASSWORD_TEXT || role == ATSPI_ROLE_TERMINAL || role == ATSPI_ROLE_INVALID)
        return ref<AtspiAccessible>(nullptr);
    if (allowedRole(role) && safeStates(node.get()))
        return node;
    const int count = atspi_accessible_get_child_count(node.get(), err.out());
    if (err || count <= 0)
        return ref<AtspiAccessible>(nullptr);
    for (int i = 0; i < count && budget > 0 && !deadline.hasExpired() && !cancelled; ++i) {
        auto child = ref(atspi_accessible_get_child_at_index(node.get(), i, err.out()));
        if (err || !child)
            continue;
        auto field = findField(std::move(child), cancelled, deadline, budget, depth + 1);
        if (field)
            return field;
    }
    return ref<AtspiAccessible>(nullptr);
}

Accessible focusedWebField(AtspiAccessible *app, bool &pasteable) {
    const int windows = atspi_accessible_get_child_count(app, nullptr);
    for (int i = 0; i < windows; ++i) {
        const auto window = ref(atspi_accessible_get_child_at_index(app, i, nullptr));
        const auto states = window ? ref(atspi_accessible_get_state_set(window.get())) : ref<AtspiStateSet>(nullptr);
        if (!states || !atspi_state_set_contains(states.get(), ATSPI_STATE_ACTIVE))
            continue;
        bool answered = false;
        auto field = ref(WebField::focused(window.get(), &answered));
        for (int retry = 0; !answered && retry < 2; ++retry)
            field = ref(WebField::focused(window.get(), &answered));
        if (field && WindowDriver::focusedField(field.get()))
            return field;
        pasteable &= answered && (!field || !WindowDriver::secretWebField(field.get()));
    }
    return ref<AtspiAccessible>(nullptr);
}

bool readMetrics(AtspiText *readable, int &caret, int &length, int &selections) {
    GErrorGuard err;
    selections = atspi_text_get_n_selections(readable, err.out());
    if (err || selections < 0)
        return false;
    caret = atspi_text_get_caret_offset(readable, err.out());
    if (err || caret < 0)
        return false;
    length = atspi_text_get_character_count(readable, err.out());
    if (err || length < caret)
        return false;
    return true;
}

// Some toolkits accept an edit now and apply it a frame later.
void awaitEdit(const std::atomic<bool> &cancelled, AtspiText *readable, int lengthBefore) {
    for (int attempt = 0; attempt < 20 && !cancelled; ++attempt) {
        if (atspi_text_get_character_count(readable, nullptr) != lengthBefore)
            return;
        QThread::msleep(50);
    }
}

bool readBackMatches(AtspiText *readable, int start, int end, const EncodedText &expected) {
    if (start < 0 || end < start || end - start != expected.codePoints)
        return false;
    if (expected.codePoints == 0)
        return true;
    GErrorGuard err;
    const auto raw = std::unique_ptr<gchar, decltype(&g_free)>(
        atspi_text_get_text(readable, start, end, err.out()), g_free);
    if (err || !raw)
        return false;
    const auto len = std::strlen(raw.get());
    if (!g_utf8_validate(raw.get(), static_cast<gssize>(len), nullptr))
        return false;
    if (g_utf8_strlen(raw.get(), static_cast<gssize>(len)) != expected.codePoints)
        return false;
    const auto actual = QString::fromUtf8(raw.get(), static_cast<qsizetype>(len));
    return normalizeSpaces(actual) == normalizeSpaces(expected.canonical);
}

FieldHandle pasteOnly() {
    FieldHandle handle;
    handle.pasteable = true;
    return handle;
}

FieldHandle locateField(const std::atomic<bool> &cancelled, const TargetIdentity *expected = nullptr) {
    const auto window = focusedWindow(cancelled);
    if (cancelled || !window.pid)
        return {};
    if (expected && (!expected->valid() || window.id != expected->windowId || window.pid != expected->pid))
        return {};
    if (window.terminal)
        return pasteOnly();
    const auto unseen = [&] { return window.chromium ? pasteOnly() : FieldHandle{}; };
    if (!Accessibility::connect())
        return unseen();
    atspi_set_timeout(100, 200);
    const auto desktop = ref(atspi_get_desktop(0));
    if (!desktop || cancelled)
        return unseen();
    atspi_accessible_clear_cache_single(desktop.get());
    GErrorGuard err;
    const int apps = atspi_accessible_get_child_count(desktop.get(), err.out());
    if (err || apps <= 0)
        return unseen();
    const QDeadlineTimer deadline(1000);
    int budget = 600;
    for (int i = 0; i < apps && !deadline.hasExpired() && !cancelled; ++i) {
        auto app = ref(atspi_accessible_get_child_at_index(desktop.get(), i, err.out()));
        if (err || !app)
            continue;
        atspi_accessible_clear_cache_single(app.get());
        const auto appPid = static_cast<qint64>(atspi_accessible_get_process_id(app.get(), err.out()));
        if (err || appPid != window.pid)
            continue;
        const std::unique_ptr<gchar, decltype(&g_free)> toolkit(atspi_accessible_get_toolkit_name(app.get(), err.out()), g_free);
        const bool web = toolkit && !std::strcmp(toolkit.get(), "Chromium");
        if (web)
            atspi_set_timeout(800, 800);
        bool pasteable = web;
        auto field = web ? focusedWebField(app.get(), pasteable) : findField(std::move(app), cancelled, deadline, budget, 0);
        if (web && !field)
            return pasteable ? pasteOnly() : FieldHandle{};
        if (!field || cancelled)
            continue;
        const auto fieldPid = static_cast<qint64>(atspi_accessible_get_process_id(field.get(), err.out()));
        if (err || fieldPid != window.pid)
            continue;
        const auto role = atspi_accessible_get_role(field.get(), err.out());
        if (err || (!web && !allowedRole(role)))
            return {};
        const auto *obj = ATSPI_OBJECT(field.get());
        if (!obj || !obj->path || !*obj->path || !obj->app || !obj->app->bus_name || !*obj->app->bus_name)
            return {};
        TargetIdentity id{window.id, window.pid, QByteArray(obj->app->bus_name), QByteArray(obj->path), role,
                          expected && expected->refusesEdits};
        if (expected && !(id == *expected))
            return {};
        auto readable = ref(atspi_accessible_get_text_iface(field.get()));
        auto editable = ref(atspi_accessible_get_editable_text_iface(field.get()));
        if ((web || id.refusesEdits) && readable) {
            if (atspi_text_get_n_selections(readable.get(), err.out()) != 0 || err)
                return pasteOnly();
            auto content = WebField::text(field.get());
            auto before = WebField::beforeCaret(field.get());
            const int length = static_cast<int>(content.size());
            return {std::move(id), std::move(field), std::move(readable), std::move(editable), 0, length, true,
                    std::move(content), std::move(before)};
        }
        if (!readable || !editable)
            return {};
        int caret = -1;
        int length = -1;
        int selections = -1;
        if (!readMetrics(readable.get(), caret, length, selections))
            return {};
        if (selections != 0)
            return pasteOnly();
        return {std::move(id), std::move(field), std::move(readable), std::move(editable), caret, length, false, {}, {}};
    }
    return deadline.hasExpired() ? FieldHandle{} : unseen();
}
}

struct TextTarget::Session {
    TargetIdentity target;
    QByteArray window;
    int caret = -1;
    int length = -1;
    QString owned;
    QString content;
    QString before;

    bool press(const std::atomic<bool> &cancelled, AtspiAccessible *field, const QString &mods, const QString &key, int count = 1) const {
        const auto address = QString::fromUtf8(target.windowId.left(target.windowId.indexOf('/')));
        return !cancelled && (target.refusesEdits ? safeField(field) : WindowDriver::focusedField(field))
            && WindowDriver::pressKey(address, target.pid, mods, key, count);
    }

    void remember(const FieldHandle &field) {
        caret = field.caret;
        length = field.length;
        content = field.content;
        before = field.before;
    }

    bool insertWeb(const std::atomic<bool> &cancelled, const FieldHandle &handle, const QString &text) {
        const bool inserted = WebField::insert(handle.field.get(), text, false,
            [&](const QString &mods, const QString &key) { return press(cancelled, handle.field.get(), mods, key); }, nullptr);
        const auto lastLine = text.section('\n', -1);
        auto after = locateField(cancelled, &target);
        for (int attempt = 0; inserted && after && attempt < 20 && !after.before.endsWith(lastLine); ++attempt) {
            QThread::msleep(50);
            after = locateField(cancelled, &target);
        }
        if (!inserted || !after) {
            resetTracking();
            return inserted;
        }
        remember(after);
        owned.append(text);
        return true;
    }

    // Rune before anomalyco/rune#13004 lists fields as editable and then refuses the edit.
    bool insertRefused(const std::atomic<bool> &cancelled, const FieldHandle &tried, const QString &text) {
        const auto unchanged = [&tried] {
            int liveCaret = -1;
            int liveLength = -1;
            int liveSelections = -1;
            return readMetrics(tried.readable.get(), liveCaret, liveLength, liveSelections)
                && liveCaret == tried.caret && liveLength == tried.length && liveSelections == 0;
        };
        if (!unchanged()) {
            resetTracking();
            return false;
        }
        const auto kept = owned;
        target.refusesEdits = true;
        if (const auto handle = locateField(cancelled, &target)) {
            remember(handle);
            if (insertWeb(cancelled, handle, text))
                return true;
        }
        target.refusesEdits = false;
        resetTracking();
        if (unchanged()) {
            owned = kept;
            caret = tried.caret;
            length = tried.length;
        }
        return false;
    }

    bool editWeb(const std::atomic<bool> &cancelled, const FieldHandle &handle, const QString &remove, const QString &append) {
        if (handle.before != before || handle.content != content) {
            if (!remove.isEmpty())
                return false;
            owned.clear();
            remember(handle);
        }
        if (!remove.isEmpty()) {
            if (remove.size() > 2000 || !owned.endsWith(remove) || !before.endsWith(remove)
                || !press(cancelled, handle.field.get(), {}, "BackSpace", static_cast<int>(remove.toUcs4().size())))
                return false;
            const int expected = static_cast<int>(content.size() - remove.size());
            for (int attempt = 0; attempt < 40 && WebField::text(handle.field.get()).size() != expected; ++attempt)
                QThread::msleep(50);
            const auto after = locateField(cancelled, &target);
            if (!after || after.length != expected) {
                resetTracking();
                return false;
            }
            owned.chop(remove.size());
            remember(after);
        }
        return append.isEmpty() ? !cancelled : insertWeb(cancelled, handle, append);
    }

    void resetTracking() {
        owned.clear();
        content.clear();
        before.clear();
        caret = -1;
        length = -1;
    }

    // Pastes where accessibility can't edit. The input method tells passwords apart in Chromium, but not in GTK.
    bool paste(const std::atomic<bool> &cancelled, const QString &text) const {
        const auto focused = focusedWindow(cancelled);
        if (!focused.pid || focused.id != window)
            return false;
        const auto accepts = [&] {
            return focused.terminal ? Terminal::acceptsText(focused.pid)
                                    : InputMethod::hasFocusedField(focused.app) && !Terminal::asksForPassword(focused.pid);
        };
        // A line break could run what was dictated so far as a command.
        static const QRegularExpression lineBreaks("\\s*[\\r\\n]+\\s*");
        ClipboardLoan loan;
        if (!accepts() || !loan.take(focused.terminal ? QString(text).replace(lineBreaks, " ") : text, nullptr))
            return false;
        return loan.paste([&] {
            return !cancelled && accepts()
                && WindowDriver::pressKey(QString::fromUtf8(window.left(window.indexOf('/'))), focused.pid,
                                          focused.terminal ? "CTRL SHIFT" : "CTRL", "v");
        });
    }

    void capture(const std::atomic<bool> &cancelled, const QByteArray &expectedWindow) {
        if (cancelled)
            return;
        window = expectedWindow.isEmpty() ? focusedWindow(cancelled).id : expectedWindow;
        if (auto handle = locateField(cancelled)) {
            if (handle.identity.windowId != window)
                return;
            remember(handle);
            target = std::move(handle.identity);
        }
    }

    bool insert(const std::atomic<bool> &cancelled, const QString &text) {
        const auto encoded = encodeText(text);
        if (!encoded.valid || encoded.codePoints == 0)
            return false;
        window = focusedWindow(cancelled).id;
        auto handle = locateField(cancelled);
        if (!handle)
            return handle.pasteable && paste(cancelled, text);
        target = handle.identity;
        remember(handle);
        if (handle.web)
            return insertWeb(cancelled, handle, text);
        if (encoded.codePoints > std::numeric_limits<int>::max() - handle.length)
            return false;
        AtspiRole liveRole = ATSPI_ROLE_INVALID;
        if (focusedWindow(cancelled).id != target.windowId || cancelled
            || !safeField(handle.field.get(), &liveRole) || liveRole != target.role)
            return false;
        GErrorGuard err;
        if (!atspi_editable_text_insert_text(handle.editable.get(), handle.caret,
                encoded.utf8.constData(), encoded.utf8.size(), err.out()) || err)
            return insertRefused(cancelled, handle, text);
        // GTK can leave the caret before the insertion.
        int afterCaret = -1;
        int afterLength = -1;
        int afterSelections = -1;
        const int expectedLength = handle.length + encoded.codePoints;
        const int expectedCaret = handle.caret + encoded.codePoints;
        awaitEdit(cancelled, handle.readable.get(), handle.length);
        if (!cancelled && readMetrics(handle.readable.get(), afterCaret, afterLength, afterSelections)
            && afterLength == expectedLength && afterCaret == handle.caret) {
            atspi_text_set_caret_offset(handle.readable.get(), expectedCaret, err.out());
            if (!err)
                readMetrics(handle.readable.get(), afterCaret, afterLength, afterSelections);
        }
        if (afterLength == expectedLength && afterCaret == expectedCaret && afterSelections == 0
            && readBackMatches(handle.readable.get(), handle.caret, afterCaret, encoded)) {
            caret = afterCaret;
            length = afterLength;
            owned.append(encoded.canonical);
            return true;
        }
        resetTracking();
        return afterLength != handle.length;
    }

    bool edit(const std::atomic<bool> &cancelled, const QString &remove, const QString &append) {
        if (cancelled)
            return false;
        if (!target.valid())
            return remove.isEmpty() && !append.isEmpty() && locateField(cancelled).pasteable && paste(cancelled, append);
        const auto toRemove = encodeText(remove);
        const auto toAppend = encodeText(append);
        if (!toRemove.valid || !toAppend.valid)
            return false;

        auto handle = locateField(cancelled, &target);
        if (!handle || cancelled)
            return false;
        if (handle.web)
            return editWeb(cancelled, handle, remove, append);

        int currentCaret = handle.caret;
        int currentLength = handle.length;

        if (toRemove.codePoints > 0) {
            if (caret < 0 || length < caret)
                return false;
            if (currentCaret != caret || currentLength != length)
                return false;
            if (currentCaret < toRemove.codePoints || !owned.endsWith(toRemove.canonical))
                return false;
            const int start = currentCaret - toRemove.codePoints;
            if (!readBackMatches(handle.readable.get(), start, currentCaret, toRemove))
                return false;
            AtspiRole liveRole = ATSPI_ROLE_INVALID;
            if (cancelled || focusedWindow(cancelled).id != target.windowId
                || !safeField(handle.field.get(), &liveRole) || liveRole != target.role)
                return false;

            GErrorGuard err;
            const gboolean deleted = atspi_editable_text_delete_text(handle.editable.get(), start, currentCaret, err.out());
            if (deleted && !err)
                awaitEdit(cancelled, handle.readable.get(), currentLength);
            int afterCaret = -1;
            int afterLength = -1;
            int afterSelections = -1;
            const bool readableAfter = readMetrics(handle.readable.get(), afterCaret, afterLength, afterSelections);
            const int expectedLength = currentLength - toRemove.codePoints;
            if (!deleted || err) {
                if (!readableAfter || afterCaret != currentCaret || afterLength != currentLength || afterSelections != 0
                    || !readBackMatches(handle.readable.get(), start, currentCaret, toRemove))
                    resetTracking();
                return false;
            }
            if (!readableAfter || afterLength != expectedLength || afterSelections != 0) {
                resetTracking();
                return false;
            }
            if (afterCaret != start) {
                if (cancelled || !atspi_text_set_caret_offset(handle.readable.get(), start, err.out()) || err
                    || !readMetrics(handle.readable.get(), afterCaret, afterLength, afterSelections)
                    || afterCaret != start || afterLength != expectedLength || afterSelections != 0) {
                    resetTracking();
                    return false;
                }
            }
            owned.chop(toRemove.canonical.size());
            caret = start;
            length = expectedLength;
            currentCaret = start;
            currentLength = expectedLength;
        } else if (currentCaret != caret || currentLength != length) {
            owned.clear();
            caret = currentCaret;
            length = currentLength;
        }

        if (toAppend.codePoints == 0)
            return !cancelled;

        if (toAppend.codePoints > std::numeric_limits<int>::max() - currentLength)
            return false;
        AtspiRole liveRole = ATSPI_ROLE_INVALID;
        if (cancelled || focusedWindow(cancelled).id != target.windowId
            || !safeField(handle.field.get(), &liveRole) || liveRole != target.role)
            return false;
        int preCaret = -1;
        int preLength = -1;
        int preSelections = -1;
        if (!readMetrics(handle.readable.get(), preCaret, preLength, preSelections)
            || preSelections != 0 || preCaret != currentCaret || preLength != currentLength)
            return false;

        GErrorGuard err;
        const gboolean inserted = atspi_editable_text_insert_text(
            handle.editable.get(), currentCaret, toAppend.utf8.constData(), toAppend.utf8.size(), err.out());
        if (!inserted || err) {
            handle.caret = currentCaret;
            handle.length = currentLength;
            return insertRefused(cancelled, handle, append);
        }
        awaitEdit(cancelled, handle.readable.get(), currentLength);
        int afterCaret = -1;
        int afterLength = -1;
        int afterSelections = -1;
        const bool readableAfter = readMetrics(handle.readable.get(), afterCaret, afterLength, afterSelections);
        const int expectedLength = currentLength + toAppend.codePoints;
        const int expectedCaret = currentCaret + toAppend.codePoints;
        if (!readableAfter || afterLength != expectedLength) {
            resetTracking();
            return false;
        }
        // GTK can leave the caret before the insertion.
        if (afterCaret == currentCaret && !cancelled) {
            atspi_text_set_caret_offset(handle.readable.get(), expectedCaret, err.out());
            if (err || !readMetrics(handle.readable.get(), afterCaret, afterLength, afterSelections)) {
                resetTracking();
                return false;
            }
        }
        if (afterLength != expectedLength || afterCaret != expectedCaret || afterSelections != 0) {
            resetTracking();
            return false;
        }
        caret = afterCaret;
        length = afterLength;
        if (readBackMatches(handle.readable.get(), currentCaret, afterCaret, toAppend))
            owned.append(toAppend.canonical);
        else
            owned.clear();
        return true;
    }
};

TextTarget::TextTarget() {
    m_pool.setMaxThreadCount(1);
    m_pool.setExpiryTimeout(-1);
}

TextTarget::~TextTarget() {
    cancel();
    m_pool.waitForDone();
}

void TextTarget::capture(const QJsonObject &window) {
    cancel();
    auto guard = std::make_shared<std::atomic<bool>>(false);
    auto session = std::make_shared<Session>();
    m_cancelled = guard;
    m_session = session;
    const auto expected = window.isEmpty() ? QByteArray{}
        : window["address"].toString().toUtf8() + '/' + QByteArray::number(window["pid"].toInteger());
    m_capture = QtConcurrent::run(&m_pool, [session = std::move(session), guard = std::move(guard), expected] {
        session->capture(*guard, expected);
    });
}

void TextTarget::insert(const QString &text) {
    cancel();
    m_cancelled = std::make_shared<std::atomic<bool>>(false);
    auto guard = m_cancelled;
    auto future = QtConcurrent::run(&m_pool, [guard, text] {
        return Session{}.insert(*guard, text);
    });
    track(std::move(future), std::move(guard), &TextTarget::finished);
}

void TextTarget::edit(const QString &remove, const QString &append) {
    if (!m_cancelled)
        m_cancelled = std::make_shared<std::atomic<bool>>(false);
    auto guard = m_cancelled;
    auto session = m_session;
    auto future = QtConcurrent::run(&m_pool, [session = std::move(session), guard, remove, append] {
        return session && session->edit(*guard, remove, append);
    });
    track(std::move(future), std::move(guard), &TextTarget::edited);
}

void TextTarget::cancel() {
    if (m_cancelled) {
        m_cancelled->store(true);
        m_cancelled.reset();
    }
    m_session.reset();
    const auto tasks = std::exchange(m_tasks, {});
    for (auto *task : tasks) {
        task->disconnect(this);
        task->deleteLater();
    }
}

void TextTarget::track(QFuture<bool> future, std::shared_ptr<std::atomic<bool>> guard,
    void (TextTarget::*signal)(bool)) {
    auto *task = new QFutureWatcher<bool>(this);
    m_tasks.append(task);
    connect(task, &QFutureWatcher<bool>::finished, this, [this, task, guard = std::move(guard), signal] {
        m_tasks.removeOne(task);
        const bool ok = task->result();
        task->deleteLater();
        if (!guard || !guard->load())
            (this->*signal)(ok);
    });
    task->setFuture(std::move(future));
}
