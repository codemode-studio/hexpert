#include "workspaces.h"

#include "ext-workspace-v1-client-protocol.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QThread>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <vector>
#include <wayland-client.h>
#include <xcb/xcb.h>

namespace {
constexpr int timeoutMs = 600;

QString tr(const char *text) { return QCoreApplication::translate("Backend", text); }

struct Target {
    QString command;
    int number = 0;

    QString missing() const {
        if (command == "number")
            return tr("There’s no workspace %1.").arg(number);
        if (command == "next")
            return tr("There’s no next workspace.");
        return command == "previous" ? tr("There’s no previous workspace.") : tr("There’s no last workspace to go back to.");
    }

    // For desktops that only list their workspaces, in order.
    std::optional<int> pick(int active, int count) const {
        const int index = command == "number" ? number - 1 : command == "next" ? active + 1 : command == "previous" ? active - 1 : -1;
        return index >= 0 && index < count ? std::optional(index) : std::nullopt;
    }
};

// Nothing when the desktop doesn't work this way, otherwise the same as Workspaces::change.
using Outcome = std::optional<QString>;

QString failed() { return tr("Could not switch workspaces."); }

std::optional<QByteArray> run(const QString &program, const QStringList &args) {
    QProcess process;
    process.start(program, args);
    if (!process.waitForFinished(timeoutMs)) {
        process.kill();
        process.waitForFinished(250);
        return std::nullopt;
    }
    return process.exitCode() ? std::nullopt : std::optional(process.readAllStandardOutput().trimmed());
}

struct Compositor {
    const char *session, *program;
    QStringList list;
    // Asks for a number, the next, the previous and the last one shown.
    QStringList number, next, previous, last;
};

QJsonValue shown(const Compositor &compositor) {
    const auto reply = QJsonDocument::fromJson(run(compositor.program, compositor.list).value_or(QByteArray{}));
    if (reply.isObject())
        return reply["address"];
    for (const QJsonValue workspace : reply.array())
        if (workspace["focused"].toBool() || workspace["is_focused"].toBool())
            return workspace["id"];
    return {};
}

Outcome throughCompositor(const Target &target) {
    // Omarchy gives every monitor its own workspaces 1 to 10, which only its own helper knows how to number.
    const auto hyprland = [](const char *workspace) {
        return QStringList{"eval", QString("hl.dispatch(hl.dsp.focus({workspace='%1'}))").arg(workspace)};
    };
    const QString numbered = "if o and o.workspaces and o.workspaces.focus then hl.dispatch(o.workspaces.focus(%1)) "
                             "else hl.dispatch(hl.dsp.focus({workspace='%1'})) end";
    const QStringList list{"-t", "get_workspaces"};
    const auto sway = [&](const char *session, const char *program) {
        return Compositor{session, program, list, {"workspace number %1"}, {"workspace next_on_output"},
                          {"workspace prev_on_output"}, {"workspace back_and_forth"}};
    };
    const Compositor compositors[]{
        {"HYPRLAND_INSTANCE_SIGNATURE", "hyprctl", {"-j", "activeworkspace"}, {"eval", numbered},
         hyprland("m+1"), hyprland("m-1"), hyprland("previous_per_monitor")},
        sway("SWAYSOCK", "swaymsg"),
        sway("I3SOCK", "i3-msg"),
        {"NIRI_SOCKET", "niri", {"msg", "-j", "workspaces"}, {"msg", "action", "focus-workspace", "%1"},
         {"msg", "action", "focus-workspace-down"}, {"msg", "action", "focus-workspace-up"}, {"msg", "action", "focus-workspace-previous"}},
    };
    const auto compositor = std::find_if(std::begin(compositors), std::end(compositors),
                                         [](const Compositor &each) { return !qEnvironmentVariableIsEmpty(each.session); });
    if (compositor == std::end(compositors))
        return std::nullopt;
    if (target.command == "number") {
        auto args = compositor->number;
        args.last().replace("%1", QString::number(target.number));
        return run(compositor->program, args) ? QString{} : failed();
    }
    const auto before = shown(*compositor);
    const auto args = target.command == "next" ? compositor->next : target.command == "previous" ? compositor->previous : compositor->last;
    if (!run(compositor->program, args))
        return failed();
    return shown(*compositor) == before ? target.missing() : QString{};
}

Outcome throughKWin(const Target &target) {
    const auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected() || !bus.interface()->isServiceRegistered("org.kde.KWin"))
        return std::nullopt;
    const auto call = [&bus](const QString &method, const QVariantList &args = {}) {
        auto message = QDBusMessage::createMethodCall("org.kde.KWin", "/KWin", "org.kde.KWin", method);
        message.setArguments(args);
        return bus.call(message, QDBus::Block, timeoutMs);
    };
    const auto shown = [&call] { return call("currentDesktop").arguments().value(0).toInt(); };
    if (target.command == "last")
        return target.missing();
    const int before = shown();
    const auto reply = target.command == "number" ? call("setCurrentDesktop", {target.number})
                                                  : call(target.command == "next" ? "nextDesktop" : "previousDesktop");
    if (reply.type() != QDBusMessage::ReplyMessage)
        return failed();
    const int now = shown();
    return (target.command == "number" ? now == target.number : now != before) ? QString{} : target.missing();
}

struct Listing {
    struct Workspace {
        ext_workspace_handle_v1 *handle;
        QString name;
        std::vector<uint32_t> position;
        uint32_t state = 0;
    };
    struct Group {
        ext_workspace_group_handle_v1 *handle;
        std::vector<wl_output *> screens;
        std::vector<ext_workspace_handle_v1 *> workspaces;
    };
    struct Screen {
        wl_output *output;
        QString name;
    };

    wl_display *display = nullptr;
    wl_registry *registry = nullptr;
    ext_workspace_manager_v1 *manager = nullptr;
    uint32_t managerName = 0;
    std::vector<std::unique_ptr<Workspace>> workspaces;
    std::vector<std::unique_ptr<Group>> groups;
    std::vector<std::unique_ptr<Screen>> screens;

    ~Listing() {
        for (const auto &workspace : workspaces)
            ext_workspace_handle_v1_destroy(workspace->handle);
        for (const auto &group : groups)
            ext_workspace_group_handle_v1_destroy(group->handle);
        for (const auto &screen : screens)
            wl_output_destroy(screen->output);
        if (manager)
            ext_workspace_manager_v1_destroy(manager);
        if (registry)
            wl_registry_destroy(registry);
        if (display)
            wl_display_disconnect(display);
    }

    bool load() {
        if (qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") || !(display = wl_display_connect(nullptr)))
            return false;
        static const wl_registry_listener globals{
            [](void *data, wl_registry *registry, uint32_t name, const char *type, uint32_t version) {
                auto &self = *static_cast<Listing *>(data);
                if (!std::strcmp(type, ext_workspace_manager_v1_interface.name))
                    self.managerName = name;
                else if (!std::strcmp(type, wl_output_interface.name) && version >= WL_OUTPUT_NAME_SINCE_VERSION)
                    self.add(static_cast<wl_output *>(wl_registry_bind(registry, name, &wl_output_interface, WL_OUTPUT_NAME_SINCE_VERSION)));
            },
            [](void *, wl_registry *, uint32_t) {}};
        registry = wl_display_get_registry(display);
        wl_registry_add_listener(registry, &globals, this);
        if (wl_display_roundtrip(display) < 0 || !managerName)
            return false;
        // Bound after the screens, so the groups can say which ones they are on.
        manager = static_cast<ext_workspace_manager_v1 *>(wl_registry_bind(registry, managerName, &ext_workspace_manager_v1_interface, 1));
        static const ext_workspace_manager_v1_listener listener{
            [](void *data, ext_workspace_manager_v1 *, ext_workspace_group_handle_v1 *group) { static_cast<Listing *>(data)->add(group); },
            [](void *data, ext_workspace_manager_v1 *, ext_workspace_handle_v1 *workspace) { static_cast<Listing *>(data)->add(workspace); },
            [](void *, ext_workspace_manager_v1 *) {},
            [](void *, ext_workspace_manager_v1 *) {}};
        ext_workspace_manager_v1_add_listener(manager, &listener, this);
        return wl_display_roundtrip(display) >= 0 && wl_display_roundtrip(display) >= 0;
    }

    void add(wl_output *output) {
        static const wl_output_listener listener{
            [](void *, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t, const char *, const char *, int32_t) {},
            [](void *, wl_output *, uint32_t, int32_t, int32_t, int32_t) {},
            [](void *, wl_output *) {},
            [](void *, wl_output *, int32_t) {},
            [](void *data, wl_output *, const char *name) { static_cast<Screen *>(data)->name = QString::fromUtf8(name); },
            [](void *, wl_output *, const char *) {}};
        screens.push_back(std::make_unique<Screen>(Screen{output, {}}));
        wl_output_add_listener(output, &listener, screens.back().get());
    }

    void add(ext_workspace_group_handle_v1 *handle) {
        static const ext_workspace_group_handle_v1_listener listener{
            [](void *, ext_workspace_group_handle_v1 *, uint32_t) {},
            [](void *data, ext_workspace_group_handle_v1 *, wl_output *output) { static_cast<Group *>(data)->screens.push_back(output); },
            [](void *, ext_workspace_group_handle_v1 *, wl_output *) {},
            [](void *data, ext_workspace_group_handle_v1 *, ext_workspace_handle_v1 *workspace) {
                static_cast<Group *>(data)->workspaces.push_back(workspace);
            },
            [](void *, ext_workspace_group_handle_v1 *, ext_workspace_handle_v1 *) {},
            [](void *, ext_workspace_group_handle_v1 *) {}};
        groups.push_back(std::make_unique<Group>(Group{handle, {}, {}}));
        ext_workspace_group_handle_v1_add_listener(handle, &listener, groups.back().get());
    }

    void add(ext_workspace_handle_v1 *handle) {
        static const ext_workspace_handle_v1_listener listener{
            [](void *, ext_workspace_handle_v1 *, const char *) {},
            [](void *data, ext_workspace_handle_v1 *, const char *name) { static_cast<Workspace *>(data)->name = QString::fromUtf8(name); },
            [](void *data, ext_workspace_handle_v1 *, wl_array *position) {
                const auto *first = static_cast<const uint32_t *>(position->data);
                static_cast<Workspace *>(data)->position.assign(first, first + position->size / sizeof(uint32_t));
            },
            [](void *data, ext_workspace_handle_v1 *, uint32_t state) { static_cast<Workspace *>(data)->state = state; },
            [](void *, ext_workspace_handle_v1 *, uint32_t) {},
            [](void *, ext_workspace_handle_v1 *) {}};
        workspaces.push_back(std::make_unique<Workspace>(Workspace{handle, {}, {}}));
        ext_workspace_handle_v1_add_listener(handle, &listener, workspaces.back().get());
    }

    // The workspaces of the group on `screen`, or of the first one, in order.
    std::vector<const Workspace *> on(const QString &screen) const {
        const auto here = std::find_if(groups.begin(), groups.end(), [&](const auto &group) {
            return std::any_of(screens.begin(), screens.end(), [&](const auto &each) {
                return each->name == screen && std::count(group->screens.begin(), group->screens.end(), each->output);
            });
        });
        const auto *group = here != groups.end() ? here->get() : groups.empty() ? nullptr : groups.front().get();
        std::vector<const Workspace *> found;
        for (const auto &workspace : workspaces)
            if (group && !(workspace->state & EXT_WORKSPACE_HANDLE_V1_STATE_HIDDEN)
                && std::count(group->workspaces.begin(), group->workspaces.end(), workspace->handle))
                found.push_back(workspace.get());
        std::stable_sort(found.begin(), found.end(), [](const auto *a, const auto *b) { return a->position < b->position; });
        return found;
    }
};

Outcome throughWayland(const Target &target, const QString &screen) {
    Listing listing;
    if (!listing.load())
        return std::nullopt;
    const auto workspaces = listing.on(screen);
    const auto active = std::find_if(workspaces.begin(), workspaces.end(),
                                     [](const auto *each) { return each->state & EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE; });
    const auto index = target.pick(int(active - workspaces.begin()), int(workspaces.size()));
    if (!index)
        return target.missing();
    ext_workspace_handle_v1_activate(workspaces[*index]->handle);
    ext_workspace_manager_v1_commit(listing.manager);
    return wl_display_roundtrip(listing.display) < 0 ? failed() : QString{};
}

// The window manager hint every X11 desktop follows. GNOME follows it on Wayland too, through Xwayland.
Outcome throughX11(const Target &target) {
    if (qEnvironmentVariableIsEmpty("DISPLAY"))
        return std::nullopt;
    const std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> x(xcb_connect(nullptr, nullptr), xcb_disconnect);
    if (xcb_connection_has_error(x.get()))
        return std::nullopt;
    const auto root = xcb_setup_roots_iterator(xcb_get_setup(x.get())).data->root;
    const auto atom = [&x](const char *name) {
        auto *reply = xcb_intern_atom_reply(x.get(), xcb_intern_atom(x.get(), true, uint16_t(std::strlen(name)), name), nullptr);
        const auto value = reply ? reply->atom : xcb_atom_t(XCB_ATOM_NONE);
        std::free(reply);
        return value;
    };
    const auto read = [&](xcb_window_t window, xcb_atom_t property) {
        auto *reply = xcb_get_property_reply(x.get(), xcb_get_property(x.get(), false, window, property, XCB_ATOM_CARDINAL, 0, 1), nullptr);
        const auto value = reply && xcb_get_property_value_length(reply) == 4
            ? std::optional(int(*static_cast<uint32_t *>(xcb_get_property_value(reply)))) : std::nullopt;
        std::free(reply);
        return value;
    };
    const auto current = atom("_NET_CURRENT_DESKTOP");
    const auto count = read(root, atom("_NET_NUMBER_OF_DESKTOPS"));
    if (!count)
        return std::nullopt;
    auto active = read(root, current);
    if (!active && target.command != "number") {
        // GNOME leaves the hint out until the first switch, but marks each new window with the workspace it opened on.
        const auto probe = xcb_generate_id(x.get());
        xcb_create_window(x.get(), XCB_COPY_FROM_PARENT, probe, root, 0, 0, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, 0, nullptr);
        constexpr uint32_t startMinimized[9]{2, 0, 3};
        xcb_change_property(x.get(), XCB_PROP_MODE_REPLACE, probe, XCB_ATOM_WM_HINTS, XCB_ATOM_WM_HINTS, 32, 9, startMinimized);
        xcb_map_window(x.get(), probe);
        xcb_flush(x.get());
        for (int waited = 0; !active && waited < timeoutMs; waited += 20) {
            QThread::msleep(20);
            active = read(probe, atom("_NET_WM_DESKTOP"));
        }
        xcb_destroy_window(x.get(), probe);
        if (!active)
            return failed();
    }
    const auto index = target.pick(active.value_or(0), *count);
    if (!index)
        return target.missing();
    xcb_client_message_event_t event{};
    event.response_type = XCB_CLIENT_MESSAGE;
    event.format = 32;
    event.window = root;
    event.type = current;
    event.data.data32[0] = uint32_t(*index);
    auto *error = xcb_request_check(x.get(), xcb_send_event_checked(x.get(), false, root,
        XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY | XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT, reinterpret_cast<const char *>(&event)));
    const bool sent = !error;
    std::free(error);
    return sent ? QString{} : failed();
}
}

QString Workspaces::change(const QJsonObject &decision, const QString &screen) {
    const Target target{decision["command"].toString(), decision["number"].toInt()};
    auto outcome = throughCompositor(target);
    if (!outcome)
        outcome = throughKWin(target);
    if (!outcome)
        outcome = throughWayland(target, screen);
    if (!outcome)
        outcome = throughX11(target);
    return outcome.value_or(tr("Hexpert can’t switch workspaces on this desktop."));
}
