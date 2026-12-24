#include "hiddendesktop.h"

#include "actions.h"
#include "assistant.h"
#include "computeruse.h"
#include "desktop.h"
#include "habits.h"
#include "history.h"
#include "settings.h"
#include "storage.h"
#include "toolbroker.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"

#include <QApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QThread>
#include <csignal>
#include <cstring>
#include <functional>
#include <iostream>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

namespace {
constexpr auto marker = "HEXPERT_HIDDEN_DESKTOP";
constexpr const char *folders[] = {"XDG_DATA_HOME", "XDG_DATA_DIRS", "XDG_CONFIG_DIRS"};
#ifdef __aarch64__
constexpr auto loader = "/lib/ld-linux-aarch64.so.1";
#else
constexpr auto loader = "/lib64/ld-linux-x86-64.so.2";
#endif

QByteArray kept(const char *folder) { return QByteArray("HEXPERT_") + folder; }

QString swayCompat() {
    const auto here = QCoreApplication::applicationDirPath();
    for (const auto *place : {"/hexpert-sway.so", "/../lib/hexpert/hexpert-sway.so", "/../lib64/hexpert/hexpert-sway.so"})
        if (QFileInfo::exists(here + place))
            return QDir::cleanPath(here + place);
    return {};
}

constexpr auto dataKey = "HEXPERT_USER_DATA";
QString profile() { return HiddenDesktop::userData() + "/browser"; }

qint64 browserProcess() {
    const auto lock = QFile::symLinkTarget(profile() + "/SingletonLock").section('/', -1);
    const auto pid = lock.section('-', -1).toLongLong();
    return pid > 1 && ::kill(pid_t(pid), 0) == 0 ? pid : 0;
}

void send(const QJsonObject &message) {
    std::cout << QJsonDocument(message).toJson(QJsonDocument::Compact).constData() << std::endl;
}

// Hyprland passes keys on only when its seat has a keyboard, and this desktop has no real one.
class Keyboard {
public:
    Keyboard() {
        if (!(m_display = wl_display_connect(nullptr)))
            return;
        static constexpr wl_registry_listener listener{
            [](void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t) {
                auto &self = *static_cast<Keyboard *>(data);
                if (!std::strcmp(interface, wl_seat_interface.name) && !self.m_seat)
                    self.m_seat = static_cast<wl_seat *>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
                else if (!std::strcmp(interface, zwp_virtual_keyboard_manager_v1_interface.name))
                    self.m_manager = static_cast<zwp_virtual_keyboard_manager_v1 *>(
                        wl_registry_bind(registry, name, &zwp_virtual_keyboard_manager_v1_interface, 1));
            },
            [](void *, wl_registry *, uint32_t) {}};
        wl_registry_add_listener(wl_display_get_registry(m_display), &listener, this);
        wl_display_roundtrip(m_display);
        if (!m_seat || !m_manager)
            return;
        const QByteArray keymap = "xkb_keymap { xkb_keycodes { include \"evdev+aliases(qwerty)\" }; xkb_types { include \"complete\" }; "
            "xkb_compat { include \"complete\" }; xkb_symbols { include \"pc+us+inet(evdev)\" }; };";
        const int file = memfd_create("hexpert-keymap", MFD_CLOEXEC);
        const auto size = keymap.size() + 1;
        if (::write(file, keymap.constData(), size) == size) {
            auto *keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(m_manager, m_seat);
            zwp_virtual_keyboard_v1_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, file, uint32_t(size));
            zwp_virtual_keyboard_v1_modifiers(keyboard, 0, 0, 0, 0);
            m_ready = wl_display_roundtrip(m_display) >= 0;
        }
        ::close(file);
    }
    ~Keyboard() {
        if (m_display)
            wl_display_disconnect(m_display);
    }
    bool ready() const { return m_ready; }

private:
    wl_display *m_display = nullptr;
    wl_seat *m_seat = nullptr;
    zwp_virtual_keyboard_manager_v1 *m_manager = nullptr;
    bool m_ready = false;
};

int fail(const QString &problem) {
    send({{"type", "done"}, {"error", problem}});
    return 1;
}

bool write(const QString &path, const QByteArray &text) {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).path()) && file.open(QIODevice::WriteOnly) && file.write(text) == text.size();
}

bool eventually(const std::function<bool()> &ready, int milliseconds = 8000) {
    QElapsedTimer waited;
    waited.start();
    while (!ready()) {
        if (waited.hasExpired(milliseconds))
            return false;
        QThread::msleep(15);
    }
    return true;
}

bool spawn(const QString &program, const QStringList &arguments, const QList<QPair<QString, QString>> &extra = {}) {
    QProcess process;
    auto environment = QProcessEnvironment::systemEnvironment();
    for (const auto &[name, value] : extra)
        environment.insert(name, value);
    process.setProcessEnvironment(environment);
    process.setProgram(program);
    process.setArguments(arguments);
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    return process.startDetached();
}

// Starts accessibility without the user's service manager, which this desktop can't reach.
bool shareControls() {
    auto bus = QDBusConnection::connectToBus(qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS"), "hidden-desktop");
    const auto call = [&bus](const QString &interface, const QString &method, const QVariantList &arguments) {
        auto message = QDBusMessage::createMethodCall("org.a11y.Bus", "/org/a11y/bus", interface, method);
        message.setArguments(arguments);
        return bus.call(message, QDBus::Block, 4000).type() == QDBusMessage::ReplyMessage;
    };
    return call("org.a11y.Bus", "GetAddress", {}) && spawn("/usr/lib/at-spi2-registryd", {})
        && call("org.freedesktop.DBus.Properties", "Set",
                {"org.a11y.Status", "IsEnabled", QVariant::fromValue(QDBusVariant(true))});
}

const char busConfig[] = R"(<busconfig><type>session</type><listen>unix:path=%1/bus</listen><auth>EXTERNAL</auth>
<servicedir>%1/services</servicedir><policy context="default"><allow send_destination="*" eavesdrop="true"/>
<allow eavesdrop="true"/><allow own="*"/></policy></busconfig>
)";

const char swayConfig[] = R"(output HEADLESS-1 resolution 1600x1000
seat seat0 fallback true
xwayland disable
default_border none
default_floating_border none
)";

const char hyprlandConfig[] = R"(hl.config({
    misc = { disable_watchdog_warning = true, disable_hyprland_logo = true, disable_splash_rendering = true, disable_autoreload = true },
    ecosystem = { no_update_news = true, no_donation_nag = true },
    animations = { enabled = false }, xwayland = { enabled = false },
    general = { gaps_in = 0, gaps_out = 0, border_size = 0 },
})
hl.monitor({ output = "WAYLAND-1", mode = "preferred", position = "auto", scale = 1 })
)";

const char browserEntry[] = R"([Desktop Entry]
Type=Application
Name=Browser
Exec=%1 %2 %U
MimeType=x-scheme-handler/http;x-scheme-handler/https;text/html;
StartupWMClass=background-browser
Categories=Network;WebBrowser;
)";
}

bool HiddenDesktop::available() {
    static const bool tools = [] {
        for (const auto *tool : {"sway", "Hyprland", "hyprctl", "systemd-run", "dbus-daemon"})
            if (QStandardPaths::findExecutable(tool).isEmpty())
                return false;
        return QFileInfo::exists(loader) && !swayCompat().isEmpty();
    }();
    return tools && !browser().isEmpty();
}

bool HiddenDesktop::active() { return qEnvironmentVariableIsSet(marker); }

QString HiddenDesktop::browser() {
    // The programs themselves. The commands on the path are scripts that add the user's own flags and extensions.
    for (const auto *path : {"/usr/lib/chromium/chromium", "/opt/google/chrome/chrome", "/opt/brave-bin/brave",
                             "/opt/vivaldi/vivaldi-bin", "/opt/microsoft/msedge/msedge"})
        if (QFileInfo(path).isExecutable())
            return path;
    return {};
}

// This browser is Hexpert's own, so it can be asked to share its controls. That makes it quick and exact to read.
QStringList HiddenDesktop::browserArguments() {
    return {"--user-data-dir=" + profile(), "--class=background-browser", "--password-store=basic", "--no-first-run", "--no-default-browser-check",
            "--force-renderer-accessibility", "--ozone-platform=wayland"};
}

QString HiddenDesktop::userData() { return qEnvironmentVariable(dataKey, Storage::root()); }

bool HiddenDesktop::browserOpen() { return browserProcess() > 0; }

void HiddenDesktop::restoreFolders(QProcessEnvironment &environment) {
    for (const auto *folder : folders) {
        environment.remove(folder);
        if (const auto before = qEnvironmentVariable(kept(folder)); !before.isEmpty())
            environment.insert(folder, before);
    }
}

int HiddenDesktop::start() {
    const auto runtime = qEnvironmentVariable("RUNTIME_DIRECTORY");
    if (runtime.isEmpty() || !available())
        return fail("The hidden desktop is unavailable.");
    const auto data = runtime + "/data";
    const auto program = browser();
    const auto file = [&](const QString &name) { return runtime + '/' + name; };
    const QByteArray handlers = "x-scheme-handler/http=background-browser.desktop%1\nx-scheme-handler/https=background-browser.desktop%1\n";
    auto cache = handlers, defaults = handlers;
    if (!Storage::ensureDirectory(profile())
        || !QFile::copy("/usr/share/dbus-1/services/org.a11y.Bus.service",
            QDir().mkpath(file("services")) ? file("services/org.a11y.Bus.service") : QString{})
        || !write(file("bus.conf"), QString(busConfig).arg(runtime).toUtf8())
        || !write(file("sway.conf"), swayConfig) || !write(file("hyprland.lua"), hyprlandConfig)
        || !write(data + "/applications/background-browser.desktop", QString(browserEntry)
            .arg(program, browserArguments().join(' ')).toUtf8())
        || !write(data + "/applications/mimeapps.list", "[Default Applications]\n" + defaults.replace("%1", ""))
        || !write(data + "/applications/mimeinfo.cache", "[MIME Cache]\n" + cache.replace("%1", ";")))
        return fail("The hidden desktop could not be prepared.");

    // The core handler treats a limit of one byte as "don't save", so a crash here never notifies the user.
    const rlimit quiet{1, 1};
    setrlimit(RLIMIT_CORE, &quiet);
    for (const auto *name : {"DISPLAY", "WAYLAND_DISPLAY", "HYPRLAND_INSTANCE_SIGNATURE", "PIPEWIRE_REMOTE", "AT_SPI_BUS_ADDRESS"})
        qunsetenv(name);
    for (const auto *folder : folders)
        qputenv(kept(folder), qgetenv(folder));
    qputenv(dataKey, userData().toUtf8());
    qputenv(marker, "1");
    qputenv("XDG_RUNTIME_DIR", runtime.toUtf8());
    for (const auto *folder : folders)
        qputenv(folder, data.toUtf8());
    // Libraries look for their settings next to the app list, and stop the program when they can't find them.
    qputenv("GSETTINGS_SCHEMA_DIR", "/usr/share/glib-2.0/schemas");
    qputenv("DBUS_SESSION_BUS_ADDRESS", ("unix:path=" + file("bus")).toUtf8());
    qputenv("XDG_CURRENT_DESKTOP", "Hyprland");

    if (!spawn("dbus-daemon", {"--config-file=" + file("bus.conf"), "--nofork"})
        || !spawn(loader, {"--preload", swayCompat(), QStandardPaths::findExecutable("sway"), "-c", file("sway.conf")},
                  {{"WLR_BACKENDS", "headless"}, {"WLR_LIBINPUT_NO_DEVICES", "1"}})
        || !eventually([&] { return QFileInfo::exists(file("wayland-1")) && QFileInfo::exists(file("bus")); })
        || !spawn("Hyprland", {"--config", file("hyprland.lua")},
                  {{"WAYLAND_DISPLAY", "wayland-1"}, {"AQ_DRM_DEVICES", "/dev/null"}, {"HYPRLAND_NO_SD_NOTIFY", "1"},
                   {"HYPRLAND_NO_SD_VARS", "1"}, {"HYPRLAND_NO_SD_TARGET", "1"}, {"HYPRLAND_NO_CRASHREPORTER", "1"}})
        || !eventually([&] { return QFileInfo::exists(file("wayland-2")); }))
        return fail("The hidden desktop didn't start.");
    qputenv("WAYLAND_DISPLAY", "wayland-2");
    qputenv("HYPRLAND_INSTANCE_SIGNATURE", QDir(file("hypr")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).value(0).toUtf8());
    if (!eventually([] { return Desktop::query({"-j", "monitors"}).contains("WAYLAND-1"); })
        || !shareControls() || !spawn(program, browserArguments() + QStringList{"about:blank"})
        || !eventually([] { return !Desktop::windows().isEmpty(); }, 15000))
        return fail("The browser didn't open on the hidden desktop.");
    const auto self = QFile::encodeName(QCoreApplication::applicationFilePath());
    execl(self.constData(), self.constData(), "--hidden-task", nullptr);
    return fail("The hidden desktop didn't start.");
}

int HiddenDesktop::run(int &argc, char **argv) {
    if (!active())
        return 1;
    QApplication app(argc, argv);
    app.setApplicationName("hexpert");
    app.setQuitOnLastWindowClosed(false);
    Settings settings;
    Desktop desktop(settings);
    History history(settings);
    Habits habits(settings);
    Actions actions(settings, desktop, habits);
    ToolBroker broker(actions);
    Assistant assistant(settings, history, Assistant::Personal, &broker);
    const Keyboard keyboard;
    if (!keyboard.ready() || !desktop.configure())
        return fail("The hidden desktop didn't start.");

    const auto finish = [&](const QString &answer, const QString &error) {
        // Closing it properly saves the sites the user is signed in to.
        if (const auto process = browserProcess()) {
            ::kill(pid_t(process), SIGTERM);
            eventually([] { return !browserOpen(); }, 2500);
        }
        send({{"type", "done"}, {"answer", answer}, {"error", error}, {"provider", assistant.cards().value(0).toMap()["responses"].toList().value(0).toMap()["id"].toString()}});
        app.quit();
    };
    QObject::connect(&assistant, &Assistant::finished, &app, [&] {
        if (!assistant.busy() && !actions.needsAnswer())
            finish(assistant.answer(), assistant.error());
    }, Qt::QueuedConnection);
    QObject::connect(&actions, &Actions::prompted, &app, [&] {
        send({{"type", "question"}, {"text", actions.question()}, {"choices", QJsonArray::fromStringList(actions.choices())}});
    });
    QObject::connect(&assistant, &Assistant::changed, &app, [&, shown = QString{}]() mutable {
        if (shown == assistant.activity())
            return;
        shown = assistant.activity();
        send({{"type", "activity"}, {"text", shown}});
    });

    QSocketNotifier input(STDIN_FILENO, QSocketNotifier::Read);
    QByteArray received;
    QObject::connect(&input, &QSocketNotifier::activated, &app, [&] {
        char bytes[4096];
        const auto count = ::read(STDIN_FILENO, bytes, sizeof bytes);
        if (count <= 0) {
            input.setEnabled(false);
            assistant.stop();
            return finish({}, {});
        }
        received.append(bytes, count);
        for (int end; (end = received.indexOf('\n')) >= 0; received.remove(0, end + 1)) {
            const auto message = QJsonDocument::fromJson(received.left(end)).object();
            if (message.contains("task")) {
                const QJsonObject context{{"expectsInput", true}, {"initialWindow", ComputerUse::target(actions.policy(), {})}};
                if (!assistant.ask(message["task"].toString(), "task", {}, context))
                    finish({}, "No assistant is available.");
            } else if (message.contains("answer"))
                actions.answer(message["answer"].toString());
            else if (message.contains("decline"))
                actions.decline();
        }
    });
    return app.exec();
}
