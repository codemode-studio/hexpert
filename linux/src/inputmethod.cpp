#include "inputmethod.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QRegularExpression>

namespace {
// From fcitx5's CapabilityFlag.
constexpr quint64 password = 1ULL << 3;
constexpr quint64 terminal = 1ULL << 32;
constexpr quint64 sensitive = 1ULL << 36;
constexpr quint64 disabled = 1ULL << 40;
}

QByteArray InputMethod::focusedField(const QString &app) {
    const auto call = QDBusMessage::createMethodCall("org.fcitx.Fcitx5", "/controller", "org.fcitx.Fcitx.Controller1", "DebugInfo");
    const auto reply = QDBusConnection::sessionBus().call(call, QDBus::Block, 400);
    return reply.type() == QDBusMessage::ReplyMessage ? focusedField(app, reply.arguments().value(0).toString()) : QByteArray{};
}

QByteArray InputMethod::focusedField(const QString &app, const QString &contexts) {
    static const QRegularExpression focused(R"(^\s*IC \[(\w+)\] program:(.*) frontend:\S+ cap:([0-9a-f]+) focus:1$)",
                                            QRegularExpression::MultilineOption);
    for (auto matches = focused.globalMatch(contexts); matches.hasNext();) {
        const auto match = matches.next();
        bool known = false;
        const auto kind = match.captured(3).toULongLong(&known, 16);
        if (!app.isEmpty() && match.captured(2) == app)
            return known && !(kind & (password | terminal | sensitive | disabled)) ? match.captured(1).toLatin1() : QByteArray{};
    }
    return {};
}
