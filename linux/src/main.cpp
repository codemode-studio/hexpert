#include <LayerShellQt/Window>
#include <QApplication>
#include <QDBusConnection>
#include <QIcon>
#include <QKeySequence>
#include <QLockFile>
#include <QStandardPaths>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScreen>
#include <QTimer>
#include <QUrl>

#include "backend.h"
#include "hiddendesktop.h"
#include "actionjob.h"
#include "annotationlook.h"
#include "clipboard.h"
#include "commands.h"
#include "theme.h"
#include "replytext.h"
#include "translator.h"
#include "tray.h"
#include <functional>

namespace {
struct PointerWatch : QObject {
    using QObject::QObject;
    bool eventFilter(QObject *, QEvent *event) override {
        if (event->type() == QEvent::Enter) {
            over = true;
            entered();
        } else if (event->type() == QEvent::Leave) {
            over = false;
        }
        return false;
    }
    std::function<void()> entered = [] {};
    bool over = false;
};
}

int main(int argc, char *argv[]) {
    const auto first = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString{};
    if (first == "--clipboard-loan")
        return ClipboardLoan::serve();
    if (first == "--hidden-desktop") {
        QCoreApplication setup(argc, argv);
        return HiddenDesktop::start();
    }
    if (first == "--hidden-task")
        return HiddenDesktop::run(argc, argv);
    if (first == "--action-worker") {
        QCoreApplication worker(argc, argv);
        return argc == 3 ? ActionJob::worker(atoi(argv[2])) : 1;
    }
    if (first == "--annotation-look") {
        QCoreApplication look(argc, argv);
        return AnnotationLook::serve();
    }
    if (first == "mcp" || first == "assistant-tools" || first == "meetings" || first == "--help"
        || first == "transcripts" || first == "meeting-tools") {
        qputenv("LC_ALL", "C.UTF-8");
        QCoreApplication cli(argc, argv);
        return Commands::run(cli.arguments().mid(1));
    }
    QApplication app(argc, argv);
    app.setApplicationName("hexpert");
    app.setApplicationDisplayName("Hexpert");
    const bool offscreen = app.platformName() == "offscreen";
    const QStringList actions{"--settings", "--setup", "--show", "--hide", "--toggle", "--hidden"};
    if (!first.isEmpty() && !actions.contains(first)) {
        qCritical("Unknown option. See hexpert --help.");
        return 1;
    }
    QLockFile lock(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + "/hexpert.lock");
    if (!offscreen && !lock.tryLock()) {
        if (first == "--hidden")
            return 0;
        const auto reply = Control::call(first.isEmpty() ? "show" : first.mid(2));
        if (reply.contains("error"))
            qCritical("%s", qPrintable(reply.value("error").toString()));
        return reply.value("ok").toBool() ? 0 : 1;
    }
    if (offscreen)
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    if (!offscreen && (app.platformName() != "wayland" || qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE"))) {
        qCritical("Hexpert requires Hyprland with Lua layer rules.");
        return 1;
    }

    app.setDesktopFileName("hexpert");
    app.setWindowIcon(QIcon::fromTheme("hexpert", QIcon(":/idle.png")));

    QQuickStyle::setStyle("Material");
    auto font = app.font();
    font.setFamily("monospace");
    app.setFont(font);

    Translator translator;
    app.installTranslator(&translator);

    if (!offscreen && !MeetingArchive::recover())
        qWarning("An interrupted meeting could not be repaired.");
    Theme theme;
    Backend backend;
    if (!offscreen && !backend.desktop()->configure()) {
        qCritical("Hyprland could not install the Hexpert window rules.");
        return 1;
    }

    ReplyText replyText;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("replyText", &replyText);
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;

    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    if (!window)
        return 1;

    auto *panels = window->property("panelWindow").value<QQuickWindow *>();
    auto *reply = window->property("responseWindow").value<QQuickWindow *>();
    auto *cursor = window->property("cursorWindow").value<QQuickWindow *>();
    auto *ink = window->property("inkWindow").value<QQuickWindow *>();
    if (!panels || !reply || !cursor || !ink)
        return 1;
    if (!offscreen) {
        QDBusConnection::systemBus().connect("org.freedesktop.login1", "/org/freedesktop/login1",
            "org.freedesktop.login1.Manager", "PrepareForSleep", &backend, SLOT(prepareForSleep(bool)));
        using Layer = LayerShellQt::Window;
        for (auto *panel : {window, panels, reply, cursor, ink}) {
            auto *surface = Layer::get(panel);
            surface->setScope(panel == cursor ? "hexpert-cursor" : panel == ink ? "hexpert-ink" : "hexpert");
            surface->setLayer(Layer::LayerOverlay);
            surface->setAnchors(Layer::Anchors(Layer::AnchorTop) | Layer::AnchorLeft);
            surface->setExclusiveZone(-1);
            surface->setActivateOnShow(false);
            surface->setKeyboardInteractivity(Layer::KeyboardInteractivityNone);
        }
        QObject::connect(backend.actions(), &Actions::highlighted, cursor, [cursor, window, &backend](QRectF bounds) {
            if (!window->isVisible() || backend.preferences()->hideFromSharing() || bounds.isEmpty()
                || !backend.actions()->policy()["showCursor"].toBool())
                return cursor->hide();
            const auto tip = bounds.topLeft() + QPointF(std::min(24., bounds.width() / 2), std::min(16., bounds.height() / 2));
            auto *screen = QGuiApplication::screenAt(tip.toPoint());
            if (!screen)
                return cursor->hide();
            if (cursor->screen() != screen) {
                cursor->hide();
                cursor->setScreen(screen);
            }
            const auto point = tip.toPoint() - screen->geometry().topLeft() - QPoint(6, 5);
            Layer::get(cursor)->setMargins({point.x(), point.y(), 0, 0});
            QMetaObject::invokeMethod(cursor, "point");
        });
        QObject::connect(backend.preferences(), &Settings::changed, cursor, &QWindow::hide);
        QObject::connect(backend.annotator(), &Annotator::moved, ink, [ink](const QPoint &at) {
            auto *screen = QGuiApplication::screenAt(at);
            if (!screen || (ink->isVisible() && ink->screen() == screen))
                return;
            ink->hide();
            ink->setScreen(screen);
            ink->setGeometry(screen->geometry());
            ink->show();
        });
        QObject::connect(backend.annotator(), &Annotator::ended, ink, &QWindow::hide);
        // Hyprland hands on-demand focus to the window under the pointer, so the field holds the keyboard until the
        // pointer is over Hexpert.
        auto *pointer = new PointerWatch(&app);
        window->installEventFilter(pointer);
        panels->installEventFilter(pointer);
        reply->installEventFilter(pointer);
        const auto field = [window, panels, reply, &backend]() -> QQuickWindow * {
            return backend.state() != Backend::Editing ? nullptr : window->property("followingUp").toBool() ? reply : panels;
        };
        const auto relax = [field, pointer] {
            if (auto *typing = field(); typing && pointer->over && typing->isActive())
                Layer::get(typing)->setKeyboardInteractivity(Layer::KeyboardInteractivityOnDemand);
        };
        pointer->entered = relax;
        for (auto *panel : {panels, reply})
            QObject::connect(panel, &QWindow::activeChanged, panel, relax);
        QObject::connect(&backend, &Backend::changed, panels, [field, relax, held = QPointer<QQuickWindow>()]() mutable {
            auto *now = field();
            if (held == now)
                return;
            if (held)
                Layer::get(held)->setKeyboardInteractivity(Layer::KeyboardInteractivityNone);
            if (now)
                Layer::get(now)->setKeyboardInteractivity(Layer::KeyboardInteractivityExclusive);
            held = now;
            relax();
        });
        QObject::connect(&theme, &Theme::customEvent, backend.desktop(), &Desktop::event);
        QObject::connect(&theme, &Theme::activeWindowChanged, backend.desktop(), &Desktop::activeWindowChanged);
        QObject::connect(&theme, &Theme::workspaceChanged, backend.placement(), &OverlayPosition::refreshWorkspace);
        QObject::connect(&theme, &Theme::workAreaChanged, backend.placement(), &OverlayPosition::refreshBounds);
        QObject::connect(backend.desktop(), &Desktop::failed, &app, [&app] { app.exit(1); });
        QObject::connect(&theme, &Theme::compositorReloaded, window, [&app, &backend] {
            if (!backend.desktop()->configure(true)) {
                qCritical("Hyprland could not restore the Hexpert window rules.");
                app.exit(1);
            }
        });
    }
    backend.placement()->attach(window, panels, reply);
    auto activate = [&backend, window](const QString &action) {
        if (action == "setup") {
            emit backend.setupRequested();
            return;
        }
        if (action == "settings") {
            emit backend.settingsRequested();
            return;
        }
        const bool visible = action == "show" || (action == "toggle" && !window->isVisible());
        if (!visible && window->isVisible())
            backend.cancel();
        backend.placement()->setShown(visible);
    };
    QObject::connect(backend.control(), &Control::activate, window, activate);
    if (!offscreen && !backend.control()->listen())
        qWarning("Could not listen for Hexpert commands.");
    if (!offscreen)
        backend.setup()->refresh();
    const auto &config = backend.preferences()->data();
    if (first == "--setup" || (first.isEmpty() && !config["setupComplete"].toBool()))
        QTimer::singleShot(0, &backend, &Backend::setupRequested);
    else if (first != "--hidden" && first != "--hide")
        window->show();
    if (first == "--settings")
        QTimer::singleShot(0, &backend, &Backend::settingsRequested);
    Tray tray(*window, backend, theme, translator);
    if (!offscreen) {
        app.setQuitOnLastWindowClosed(false);
        tray.show();
    }

    if (const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT"); offscreen && !shot.isEmpty()) {
        auto target = [window, panels] {
            auto *settings = window->property("settings").value<QQuickWindow *>();
            if (settings && settings->isVisible())
                return settings;
            auto *setup = window->property("setup").value<QQuickWindow *>();
            return setup && setup->isVisible() ? setup : panels->isVisible() ? panels : window;
        };
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [target, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : target()->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") == 0
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        break;
                    }
                }
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS") ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS") : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [target, shot] {
            target()->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }

    return app.exec();
}
