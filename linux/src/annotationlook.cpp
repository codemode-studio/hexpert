#include "annotationlook.h"
#include "apps.h"
#include "desktop.h"
#include "screenreader.h"
#include "windowcapture.h"
#include "windowdriver.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <cstdio>

namespace {
QJsonObject element(const QString &role, const QString &label, const QRect &frame) {
    return {{"role", role}, {"label", label.simplified().left(80)}, {"frame", QJsonArray{frame.x(), frame.y(), frame.width(), frame.height()}}};
}

// An app in development often doesn't say what it is called, so its program names it.
QJsonObject namelessWindow() {
    auto window = WindowDriver::activeWindow();
    if (!window["class"].toString().isEmpty() || Desktop::protectedWindow(window) || !WindowDriver::isSafeWindowMetadata(window, nullptr, true))
        return {};
    const auto process = WindowDriver::verifyProcess(window["pid"].toInteger());
    if (!process.valid)
        return {};
    window.insert("app", QFileInfo(process.executable).fileName());
    window.insert("executable", process.executable);
    window.insert("start_time", process.startTime);
    window.insert("window_id", WindowDriver::windowId(window, process.startTime));
    return window;
}

QJsonObject look(const Apps &apps, const QString &path) {
    auto window = namelessWindow();
    for (const auto &candidate : apps.targets({{"enabled", true}, {"autonomy", "autonomous"}}))
        if (candidate["active"].toBool())
            window = candidate;
    WindowDriver::PinnedTarget pinned;
    QImage image;
    QString error;
    QJsonArray controls;
    bool hidden = false;
    if (window.isEmpty() || !WindowCapture::image(window, pinned, image, &error, &hidden, nullptr, &controls, true)
        || pinned.winW <= 0 || pinned.winH <= 0)
        return {};
    QJsonArray elements;
    if (hidden) {
        const auto lines = ScreenReader::recognize(image, &error);
        if (!error.isEmpty() || ScreenReader::asksForPassword(lines))
            return {};
        const double scale = double(pinned.winW) / image.width();
        for (const auto &line : lines)
            elements.append(element("text", line.text, QRectF(pinned.winX + line.box.x() * scale, pinned.winY + line.box.y() * scale,
                                                              line.box.width() * scale, line.box.height() * scale).toRect()));
    } else
        for (const QJsonValue control : controls)
            elements.append(element(control["role"].toString(), control["name"].toString(),
                                    {pinned.winX + control["x"].toInt(), pinned.winY + control["y"].toInt(), control["w"].toInt(), control["h"].toInt()}));
    if (!image.save(path, "JPG", 90))
        return {};
    return {{"app", window["app"]}, {"title", pinned.title}, {"elements", elements},
            {"frame", QJsonArray{pinned.winX, pinned.winY, pinned.winW, pinned.winH}}};
}
}

int AnnotationLook::serve() {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly))
        return 1;
    const Apps apps;
    for (QByteArray line; !(line = input.readLine()).isEmpty();) {
        const auto path = QJsonDocument::fromJson(line).object()["picture"].toString();
        const auto reply = QJsonDocument(look(apps, path)).toJson(QJsonDocument::Compact) + '\n';
        if (std::fwrite(reply.constData(), 1, size_t(reply.size()), stdout) != size_t(reply.size()) || std::fflush(stdout))
            return 1;
    }
    return 0;
}
