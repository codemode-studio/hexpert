#include <gio/gio.h>
#include "accessibility.h"
#include "texttarget.h"

#include <QFile>
#include <QProcess>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

// Stands in for the accessibility registry and its apps, answering from its own thread and sending events all the while.
class App {
public:
    explicit App(const QByteArray &address)
        : m_bus(g_dbus_connection_new_for_address_sync(address.constData(),
              GDBusConnectionFlags(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
              nullptr, nullptr, nullptr)) {
        g_dbus_connection_add_filter(m_bus, answer, nullptr, nullptr);
        g_variant_unref(g_dbus_connection_call_sync(m_bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
            "RequestName", g_variant_new("(su)", "org.a11y.atspi.Registry", 0), nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr));
    }
    ~App() {
        g_dbus_connection_close_sync(m_bus, nullptr, nullptr);
        g_object_unref(m_bus);
    }

private:
    static QByteArray path(int app) { return "/org/a11y/atspi/accessible/" + QByteArray::number(app); }

    static GVariant *list(const char *type, const char *format, const char *name) {
        GVariantBuilder apps;
        g_variant_builder_init(&apps, G_VARIANT_TYPE(type));
        for (int i = 0; i < 20; ++i)
            g_variant_builder_add_parsed(&apps, format, name, path(i).constData());
        return g_variant_new("(@*)", g_variant_builder_end(&apps));
    }

    static GDBusMessage *answer(GDBusConnection *bus, GDBusMessage *message, gboolean incoming, gpointer) {
        if (!incoming || g_dbus_message_get_message_type(message) != G_DBUS_MESSAGE_TYPE_METHOD_CALL)
            return message;
        const QByteArray member = g_dbus_message_get_member(message);
        const auto *name = g_dbus_connection_get_unique_name(bus);
        auto *reply = g_dbus_message_new_method_reply(message);
        if (member == "GetChildren")
            g_dbus_message_set_body(reply, list("a(so)", "(%s, %o)", name));
        else if (member == "GetItems")
            g_dbus_message_set_body(reply, list("a((so)(so)(so)iiassusau)",
                "((%s, %o), ('', objectpath '/org/a11y/atspi/null'), ('', objectpath '/org/a11y/atspi/null'), 0, 0, @as [], 'App', uint32 23, '', [uint32 0, 0])", name));
        else if (member == "GetChildAtIndex") {
            int index = 0;
            g_variant_get(g_dbus_message_get_body(message), "(i)", &index);
            g_dbus_message_set_body(reply, g_variant_new("((so))", name, path(index).constData()));
        } else if (member == "GetApplicationBusAddress")
            g_dbus_message_set_body(reply, g_variant_new("(s)", ""));
        else
            g_dbus_message_set_body(reply, g_variant_new("(v)", g_variant_new_int32(20)));
        g_dbus_connection_send_message(bus, reply, G_DBUS_SEND_MESSAGE_FLAGS_NONE, nullptr, nullptr);
        for (int i = 0; i < 5; ++i)
            g_dbus_connection_emit_signal(bus, nullptr, path(i % 20).constData(), "org.a11y.atspi.Event.Object", "StateChanged",
                g_variant_new_parsed("('focused', 1, 0, <0>, @a{sv} {})"), nullptr);
        g_object_unref(reply);
        g_object_unref(message);
        return nullptr;
    }

    GDBusConnection *m_bus;
};

class AccessibilityTest : public QObject {
    Q_OBJECT

private slots:
    void dictationSurvivesAnUnreachableBusAndBusyApps() {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QFile hyprctl(folder.filePath("hyprctl"));
        QVERIFY(hyprctl.open(QIODevice::WriteOnly));
        hyprctl.write("#!/bin/sh\necho '{\"address\":\"0x1\",\"pid\":4242,\"class\":\"editor\",\"initialClass\":\"editor\",\"title\":\"Notes\"}'\n");
        hyprctl.close();
        QVERIFY(hyprctl.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        const auto path = qgetenv("PATH");
        qputenv("PATH", folder.path().toUtf8() + ':' + path);
        qputenv("HYPRLAND_INSTANCE_SIGNATURE", "test");
        const auto address = "unix:path=" + folder.filePath("bus").toUtf8();
        qputenv("AT_SPI_BUS_ADDRESS", address);

        TextTarget target;
        for (int dictation = 0; dictation < 2; ++dictation) {
            QSignalSpy finished(&target, &TextTarget::finished);
            target.capture();
            target.insert("Hello");
            QVERIFY(finished.wait(5000));
            QCOMPARE(finished.first().first().toBool(), false);
        }

        QProcess bus;
        const auto stop = qScopeGuard([&bus] {
            bus.kill();
            bus.waitForFinished();
        });
        bus.start("dbus-daemon", {"--session", "--nofork", "--print-address", "--address=" + address});
        QVERIFY(bus.waitForReadyRead(5000));
        QVERIFY(Accessibility::connect());

        const App app(address);
        for (int dictation = 0; dictation < 250; ++dictation) {
            QSignalSpy finished(&target, &TextTarget::finished);
            target.insert("Hello");
            QVERIFY(finished.wait(5000));
        }
    }
};

QTEST_GUILESS_MAIN(AccessibilityTest)
#include "accessibility_test.moc"
