#include "screenreader.h"
#include "clipboard.h"
#include "desktop.h"
#include "virtualpointer.h"
#include "windowcapture.h"
#include "windowdriver.h"
#include "windowgesture.h"

#include <QDeadlineTimer>
#include <QFile>
#include <QJsonArray>
#include <QMap>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>
#include <QtConcurrentMap>
#include <sys/mman.h>
#include <algorithm>
#include <array>
#include <memory>

namespace {
constexpr int overlap = 48;
constexpr int contrast = 2;
constexpr int grid = 8;
constexpr int faintest = 215;
constexpr int smallest = 4;
constexpr int plain = 4;
constexpr int smallestIcon = 9;
constexpr int largestIcon = 34;
constexpr int mostIcons = 40;
constexpr int patternPercent = 65;
constexpr int stripHeight = 120;
constexpr int mostStrips = 12;
constexpr int signatureColumns = 6, signatureRows = 2, signatureTolerance = 26;
constexpr auto prefix = "screen:";

QJsonObject fail(const QString &error, bool uncertain = false) {
    QJsonObject result{{"error", error}};
    if (uncertain)
        result.insert("uncertain", true);
    return result;
}

uchar near(const QImage &map, int x, int y) {
    return map.constScanLine((y + grid / 2) / grid)[(x + grid / 2) / grid];
}

// Runs over the rows on every core.
template <typename Row>
void eachRow(int height, Row row) {
    QList<int> starts;
    const int step = std::max(1, height / (4 * QThread::idealThreadCount()));
    for (int y = 0; y < height; y += step)
        starts.append(y);
    QtConcurrent::blockingMap(starts, [&](int start) {
        for (int y = start; y < std::min(height, start + step); ++y)
            row(y);
    });
}

template <typename Level>
QImage sampled(const QSize &size, int reach, double share, Level level) {
    QImage result(size.width() / grid + 1, size.height() / grid + 1, QImage::Format_Grayscale8);
    auto *const rows = result.bits();
    const auto stride = result.bytesPerLine();
    eachRow(result.height(), [&](int row) {
        std::vector<uchar> nearby;
        auto *out = rows + row * stride;
        for (int column = 0; column < result.width(); ++column) {
            nearby.clear();
            for (int y = std::max(0, row * grid - reach); y < std::min(size.height(), row * grid + reach); y += reach / 4)
                for (int x = std::max(0, column * grid - reach); x < std::min(size.width(), column * grid + reach); x += reach / 6)
                    nearby.push_back(level(x, y));
            const auto at = nearby.begin() + qsizetype(nearby.size() * share);
            std::nth_element(nearby.begin(), at, nearby.end());
            out[column] = *at;
        }
    });
    return result;
}

// A text cursor touches the last word and spoils it, and the side of a box reads as a bracket. No letter is that thin
// for its height.
void removeUprights(QImage &page) {
    const int width = page.width(), height = page.height();
    const auto ink = [&](int x, int y) { return x >= 0 && x < width && page.constScanLine(y)[x] <= faintest; };
    QList<QRect> uprights;
    for (int x = 0; x < width; ++x)
        for (int y = 0; y < height; ++y) {
            const int top = y;
            while (y < height && ink(x, y))
                ++y;
            const int tall = y - top;
            if (tall < 14)
                continue;
            const auto continues = [&](int column) {
                int rows = 0;
                for (int row = top; row < y; ++row)
                    rows += ink(column, row);
                return rows * 4 > tall;
            };
            const int across = 1 + continues(x - 1) + continues(x + 1) + continues(x - 2) + continues(x + 2);
            if (across == 1 || (across == 2 && tall >= 18))
                uprights.append({x, top, 1, tall});
        }
    for (const auto &line : uprights)
        for (int row = line.top(); row <= line.bottom(); ++row)
            page.scanLine(row)[line.x()] = 255;
}

// Dotted wallpapers read as thousands of tiny letters. Nothing smaller than a letter is kept.
// Also returns the shapes about the size of an icon.
QList<QRect> removeSpecks(QImage &page, const QImage &texture) {
    QList<QRect> shapes;
    const int width = page.width(), height = page.height();
    std::vector<uchar> seen(size_t(width) * height);
    std::vector<int> shape;
    for (int start = 0; start < width * height; ++start) {
        if (seen[start] || page.constScanLine(start / width)[start % width] > faintest)
            continue;
        shape.assign(1, start);
        seen[start] = 1;
        int left = width, right = 0, top = height, bottom = 0;
        for (size_t i = 0; i < shape.size(); ++i) {
            const int x = shape[i] % width, y = shape[i] / width;
            left = std::min(left, x), right = std::max(right, x), top = std::min(top, y), bottom = std::max(bottom, y);
            for (const auto &[dx, dy] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
                const int nx = x + dx, ny = y + dy;
                if (nx < 0 || ny < 0 || nx >= width || ny >= height)
                    continue;
                const int next = ny * width + nx;
                if (seen[next] || page.constScanLine(ny)[nx] > faintest)
                    continue;
                seen[next] = 1;
                shape.push_back(next);
            }
        }
        if (right - left < smallest && bottom - top < smallest && near(texture, left, top) > plain)
            for (const int at : shape)
                page.scanLine(at / width)[at % width] = 255;
        else if (right - left < largestIcon && bottom - top < largestIcon && near(texture, left, top) <= plain)
            shapes.append(QRect(QPoint(left, top), QPoint(right, bottom)));
    }
    return shapes;
}

// Coloured buttons and dark themes read poorly, so each area is compared with its own background to get dark text on white.
QImage legible(const QImage &image, int enlarge, QList<QRect> *shapes = nullptr) {
    const auto gray = image.convertToFormat(QImage::Format_Grayscale8);
    const auto background = sampled(gray.size(), 12, 0.5, [&](int x, int y) { return gray.constScanLine(y)[x]; });
    const auto difference = [&](int x, int y) { return qAbs(gray.constScanLine(y)[x] - near(background, x, y)); };
    const auto spread = [&](double share) { return sampled(gray.size(), 24, share, [&](int x, int y) { return uchar(difference(x, y)); }); };
    const auto texture = spread(0.75), dense = spread(0.6);
    QImage result(gray.size(), QImage::Format_Grayscale8);
    auto *const rows = result.bits();
    const auto stride = result.bytesPerLine();
    eachRow(gray.height(), [&](int y) {
        auto *out = rows + y * stride;
        for (int x = 0; x < gray.width(); ++x) {
            const int ink = 255 - std::clamp((difference(x, y) - near(dense, x, y) * patternPercent / 100) * contrast, 0, 255);
            out[x] = ink > faintest ? 255 : ink;
        }
    });
    removeUprights(result);
    const auto found = removeSpecks(result, texture);
    if (shapes)
        *shapes = found;
    return result.scaled(result.size() * enlarge, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

QByteArray signature(const QImage &image, const QRect &box) {
    const auto small = image.copy(box).convertToFormat(QImage::Format_Grayscale8)
                           .scaled(signatureColumns, signatureRows, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                           .convertToFormat(QImage::Format_Grayscale8);
    QByteArray result;
    for (int y = 0; y < small.height(); ++y)
        result.append(reinterpret_cast<const char *>(small.constScanLine(y)), small.width());
    return result;
}

QStringList words(const QString &text) {
    static const QRegularExpression separator("[^\\p{L}\\p{N}]+");
    auto result = text.toCaseFolded().split(separator, Qt::SkipEmptyParts);
    result.removeIf([](const QString &word) { return word.size() < 3; });
    return result;
}

// An icon is often drawn as separate strokes, so shapes that touch or nearly touch belong together.
QList<ScreenReader::Line> icons(QList<QRect> shapes, const QList<ScreenReader::Line> &lines) {
    shapes.removeIf([&](const QRect &shape) {
        return std::any_of(lines.begin(), lines.end(), [&](const auto &line) { return line.box.adjusted(-2, -3, 2, 3).intersects(shape); });
    });
    for (bool merged = true; merged;) {
        merged = false;
        for (int i = 0; i < shapes.size(); ++i)
            for (int j = shapes.size() - 1; j > i; --j)
                if (shapes[i].adjusted(-3, -3, 3, 3).intersects(shapes[j])) {
                    shapes[i] |= shapes.takeAt(j);
                    merged = true;
                }
    }
    QList<ScreenReader::Line> result;
    for (const auto &shape : shapes) {
        const int longest = std::max(shape.width(), shape.height()), shortest = std::min(shape.width(), shape.height());
        if (shortest < smallestIcon || longest > largestIcon || longest > 2 * shortest || result.size() >= mostIcons)
            continue;
        QString place = "icon";
        int nearest = 260;
        for (const auto &line : lines) {
            if (qAbs(line.box.center().y() - shape.center().y()) > 14)
                continue;
            const bool after = shape.left() >= line.box.right();
            const int distance = after ? shape.left() - line.box.right() : line.box.left() - shape.right();
            if (distance >= 0 && distance < nearest) {
                nearest = distance;
                place = QString("icon %1 \"%2\"").arg(after ? "right of" : "left of", line.text.left(40));
            }
        }
        result.append({place, shape});
    }
    return result;
}

struct Band {
    std::unique_ptr<QFile> picture;
    std::unique_ptr<QProcess> process;
    int enlarge = 1;
    int top = 0;
    int from = 0;
    int to = 0;
};

void collect(const QByteArray &table, const Band &band, QList<ScreenReader::Line> &lines) {
    static const QRegularExpression readable("[\\p{L}\\p{N}]");
    QList<int> key;
    int right = 0;
    bool open = false;
    for (const auto &row : table.split('\n')) {
        const auto field = row.split('\t');
        if (field.size() < 12 || field[0] != "5")
            continue;
        const auto text = QString::fromUtf8(field[11]).trimmed();
        const QRect box(field[6].toInt() / band.enlarge, field[7].toInt() / band.enlarge + band.top,
                        field[8].toInt() / band.enlarge, field[9].toInt() / band.enlarge);
        const QList<int> line{field[2].toInt(), field[3].toInt(), field[4].toInt()};
        // Icons and borders come back as single letters, so those need to be certain.
        if (!text.contains(readable) || field[10].toDouble() < (text.size() == 1 ? 85 : 40)) {
            if (open && line == key && box.left() - right <= box.height())
                right = box.right();
            continue;
        }
        const bool continues = open && line == key && box.left() - right <= box.height() * 9 / 10;
        if (continues) {
            lines.last().text += ' ' + text;
            lines.last().box |= box;
        } else {
            if (open && (lines.last().box.center().y() < band.from || lines.last().box.center().y() >= band.to))
                lines.removeLast();
            lines.append({text, box});
        }
        open = true;
        key = line;
        right = box.right();
    }
    if (open && (lines.last().box.center().y() < band.from || lines.last().box.center().y() >= band.to))
        lines.removeLast();
}

struct View {
    WindowDriver::PinnedTarget window;
    QImage image;
    QList<ScreenReader::Line> lines;
    QList<ScreenReader::Line> symbols;

    QPoint onScreen(const QPoint &at) const {
        return {window.winX + at.x() * window.winW / image.width(), window.winY + at.y() * window.winH / image.height()};
    }
    QImage around(const QPoint &at) const {
        const int width = Desktop::patch * image.width() / window.winW, height = Desktop::patch * image.height() / window.winH;
        return image.copy(at.x() - width / 2, at.y() - height / 2, width, height);
    }
    QRect inWindow(const QRect &box) const {
        const double x = double(window.winW) / image.width(), y = double(window.winH) / image.height();
        return QRectF(box.x() * x, box.y() * y, box.width() * x, box.height() * y).toAlignedRect();
    }
};

bool look(const QJsonObject &window, View &view, QString &error) {
    if (!WindowCapture::image(window, view.window, view.image, &error))
        return false;
    view.lines = ScreenReader::recognize(view.image, &error, &view.symbols);
    if (!error.isEmpty())
        return false;
    if (ScreenReader::asksForPassword(view.lines)) {
        error = "This window asks for a password. The user has to do this part.";
        return false;
    }
    return true;
}

bool changed(const QImage &before, const QImage &after) {
    if (before.size() != after.size())
        return true;
    const QSize cells(before.width() / 16 + 1, before.height() / 16 + 1);
    const auto shrink = [&](const QImage &image) {
        return image.convertToFormat(QImage::Format_Grayscale8).scaled(cells, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
            .convertToFormat(QImage::Format_Grayscale8);
    };
    const auto a = shrink(before), b = shrink(after);
    int different = 0;
    for (int y = 0; y < cells.height(); ++y)
        for (int x = 0; x < cells.width(); ++x)
            different += qAbs(a.constScanLine(y)[x] - b.constScanLine(y)[x]) > 10;
    return different >= 3;
}

QJsonObject read(const View &view, const QJsonObject &args) {
    const auto wanted = args["query"].toString().toCaseFolded().split('|', Qt::SkipEmptyParts);
    const int most = std::clamp(args["max_controls"].toInt(200), 1, 300);
    const int longest = std::clamp(args["max_text"].toInt(16000), 256, 30000);
    QJsonArray controls;
    QStringList text;
    bool truncated = false;
    const auto add = [&](const ScreenReader::Line &line, const QString &role) {
        const auto folded = line.text.toCaseFolded();
        if (role != "icon" && !wanted.isEmpty() && std::none_of(wanted.begin(), wanted.end(), [&](const QString &term) { return folded.contains(term.trimmed()); }))
            return;
        if (controls.size() >= most) {
            truncated = true;
            return;
        }
        const auto box = view.inWindow(line.box);
        controls.append(QJsonObject{{"id", ScreenReader::controlId(view.image, line.box)}, {"name", line.text.left(200)}, {"role", role},
            {"bounds", QJsonObject{{"x", box.x()}, {"y", box.y()}, {"w", box.width()}, {"h", box.height()}}}});
    };
    for (const auto &icon : view.symbols)
        add(icon, "icon");
    for (const auto &line : view.lines) {
        text.append(line.text);
        add(line, "screen text");
    }
    const auto all = text.join('\n');
    return {{"ok", true}, {"source", "screen"}, {"window", view.window.summary()}, {"controls", controls},
            {"text", all.left(longest)}, {"truncated", truncated || all.size() > longest},
            {"note", "This app hides its controls, so Hexpert reads its picture. Every icon has a yellow number in the picture, and items lists "
                     "each number with every piece of text. Pass a number as id to click or type there. Only use computer_click_point for a "
                     "spot with no number. Each call takes seconds, so send the whole task as one computer_batch, including steps on screens you "
                     "can't see yet: name the text you expect there in query, such as a menu item or a field's placeholder. For example "
                     "[{action: click, id: \"4\"}, {action: click, query: \"Blank document\"}, {action: type, query: \"Write something\", text: \"Hi\", submit: true}, "
                     "{action: verify, text: \"Hi\"}]. Hexpert waits for each text and stops before a step whose text isn't there, "
                     "then shows you the window. What an icon does is a guess: after clicking one, name a text that only appears if you were right. "
                     "Hexpert won't send anything until one does. Each call returns a new picture with new numbers, so don't read again."}};
}

// The worker has no fonts, and a number only needs a few pixels.
void number(QImage &image, int value, const QPoint &at) {
    static constexpr std::array<ushort, 10> digits{075557, 026227, 071747, 071717, 055711, 074717, 074757, 071111, 075757, 075717};
    constexpr int dot = 2;
    const auto text = QString::number(value);
    const QRect label(QPoint(std::max(0, at.x()), std::max(0, at.y())), QSize(int(text.size()) * 4 * dot + dot, 7 * dot));
    const auto fill = [&](const QRect &area, QRgb colour) {
        const auto inside = area.intersected(image.rect());
        for (int y = inside.top(); y <= inside.bottom(); ++y)
            for (int x = inside.left(); x <= inside.right(); ++x)
                image.setPixel(x, y, colour);
    };
    fill(label, qRgb(255, 212, 0));
    for (int i = 0; i < text.size(); ++i)
        for (int bit = 0; bit < 15; ++bit)
            if (digits[text[i].digitValue()] >> (14 - bit) & 1)
                fill({label.left() + dot + (i * 4 + bit % 3) * dot, label.top() + dot + bit / 3 * dot, dot, dot}, qRgb(0, 0, 0));
}

// Clicking and typing can rename a window. It stays the same window for the rest of the action.
QJsonObject renamed(const QJsonObject &window) {
    const auto now = WindowDriver::activeWindow();
    auto result = window;
    if (now["address"] == window["address"] && now["pid"] == window["pid"] && now["class"] == window["class"])
        result.insert("title", now["title"]);
    return result;
}

QJsonObject type(const QJsonObject &window, View &view, const QJsonObject &args) {
    const auto text = args["text"].toString();
    if (text.isEmpty() || text.size() > 20000)
        return fail("Type between 1 and 20,000 characters.");
    ClipboardLoan loan;
    QString error;
    if (!loan.take(text, &error))
        return fail(error);
    const auto &target = view.window;
    if ((args["replace"].toBool() && !WindowDriver::pressKey(target.address, target.pid, "CTRL", "a"))
        || !WindowDriver::pressKey(target.address, target.pid, "CTRL", "v"))
        return fail("The window changed. Nothing was typed.");
    for (int attempt = 0; attempt < 4; ++attempt) {
        QThread::msleep(300);
        View after;
        if (!look(renamed(window), after, error))
            return fail(error, true);
        if (changed(view.image, after.image) && ScreenReader::shows(after.lines, text))
            return {{"ok", true}, {"typed", true}, {"window", target.summary()}};
    }
    return fail("Hexpert typed, but could not see the text appear. Take a screenshot before trying again.", true);
}
}

QList<ScreenReader::Line> ScreenReader::recognize(const QImage &image, QString *error, QList<Line> *symbols) {
    if (error)
        error->clear();
    const int enlarge = image.width() > 3200 ? 1 : 2;
    QList<QRect> shapes;
    const auto page = legible(image, enlarge, symbols ? &shapes : nullptr);
    const int count = std::clamp(std::min(image.height() / stripHeight, QThread::idealThreadCount() / 2), 1, mostStrips);
    std::vector<Band> bands;
    for (int i = 0; i < count; ++i) {
        Band band;
        band.enlarge = enlarge;
        band.from = image.height() * i / count;
        band.to = i + 1 == count ? image.height() + overlap : image.height() * (i + 1) / count;
        band.top = std::max(0, band.from - overlap);
        const int bottom = std::min(image.height(), band.to + overlap);
        // The picture stays in memory, so nothing on screen is ever written to disk.
        const int memory = memfd_create("hexpert-page", MFD_CLOEXEC);
        band.picture = std::make_unique<QFile>();
        if (memory < 0 || !band.picture->open(memory, QIODevice::ReadWrite, QFileDevice::AutoCloseHandle)) {
            if (error)
                *error = "Hexpert could not read this window.";
            return {};
        }
        page.copy(0, band.top * enlarge, page.width(), (bottom - band.top) * enlarge).save(band.picture.get(), "PGM");
        band.picture->flush();
        band.process = std::make_unique<QProcess>();
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("OMP_THREAD_LIMIT", "1");
        band.process->setProcessEnvironment(environment);
        band.process->setStandardErrorFile(QProcess::nullDevice());
        band.process->setStandardInputFile(QString("/proc/self/fd/%1").arg(memory));
        band.process->start("tesseract", {"stdin", "stdout", "-l", "eng", "--psm", "11", "--dpi", "192",
            "tsv"});
        bands.push_back(std::move(band));
    }
    QList<Line> lines;
    for (auto &band : bands) {
        if (!band.process->waitForFinished(8000) || band.process->exitStatus() != QProcess::NormalExit || band.process->exitCode()) {
            const bool missing = band.process->error() == QProcess::FailedToStart;
            for (auto &other : bands)
                other.process->kill();
            if (error)
                *error = missing ? "Install tesseract and its English data so Hexpert can read this app."
                                 : "Hexpert could not read this window.";
            return {};
        }
        collect(band.process->readAllStandardOutput(), band, lines);
    }
    std::stable_sort(lines.begin(), lines.end(), [](const Line &a, const Line &b) { return a.box.top() / 12 < b.box.top() / 12; });
    if (symbols)
        *symbols = icons(shapes, lines);
    return lines;
}

bool ScreenReader::asksForPassword(const QList<Line> &lines) {
    static const QRegularExpression label(
        R"(\b(password|passwort|passphrase|passcode|senha|contraseña|mot de passe|verification code|security code)\b)",
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    return std::any_of(lines.begin(), lines.end(), [](const Line &line) {
        return line.text.count(' ') < 4 && line.text.contains(label);
    });
}

bool ScreenReader::shows(const QList<Line> &lines, const QString &text) {
    const auto wanted = words(text.right(240));
    QString all;
    for (const auto &line : lines)
        all += line.text.toCaseFolded() + ' ';
    if (wanted.isEmpty())
        return all.contains(text.simplified().toCaseFolded());
    const auto found = std::count_if(wanted.begin(), wanted.end(), [&](const QString &word) { return all.contains(word); });
    return found * 10 >= wanted.size() * 6;
}

QString ScreenReader::controlId(const QImage &image, const QRect &box) {
    return QString("%1%2,%3,%4,%5:%6").arg(prefix).arg(box.x()).arg(box.y()).arg(box.width()).arg(box.height())
        .arg(QString::fromLatin1(signature(image, box).toHex()));
}

QRect ScreenReader::locate(const QImage &image, const QString &id) {
    static const QRegularExpression format("\\Ascreen:(\\d{1,5}),(\\d{1,5}),(\\d{1,5}),(\\d{1,5}):([0-9a-f]{24})\\z");
    const auto match = format.match(id);
    const QRect box(match.captured(1).toInt(), match.captured(2).toInt(), match.captured(3).toInt(), match.captured(4).toInt());
    if (!match.hasMatch() || box.isEmpty() || !image.rect().contains(box))
        return {};
    const auto before = QByteArray::fromHex(match.captured(5).toLatin1());
    const auto now = signature(image, box);
    for (int i = 0; i < now.size(); ++i)
        if (qAbs(uchar(before[i]) - uchar(now[i])) > signatureTolerance)
            return {};
    return box;
}

bool ScreenReader::owns(const QString &id) {
    return id.startsWith(prefix);
}

namespace {
QJsonObject picture(const View &view) {
    auto image = WindowCapture::forProvider(view.image).convertToFormat(QImage::Format_RGB32);
    const double scale = double(image.width()) / view.image.width();
    const auto stamp = WindowGesture::stamp(image);
    QJsonArray controls;
    const auto add = [&](const ScreenReader::Line &line, const QString &role) {
        const auto box = QRectF(line.box.x() * scale, line.box.y() * scale, line.box.width() * scale, line.box.height() * scale).toRect();
        controls.append(QJsonObject{{"id", ScreenReader::controlId(view.image, line.box)}, {"name", line.text.left(200)}, {"role", role},
            {"bounds", QJsonObject{{"x", box.x()}, {"y", box.y()}, {"w", box.width()}, {"h", box.height()}}}});
        return box;
    };
    for (const auto &icon : view.symbols)
        number(image, int(controls.size()) + 1, add(icon, "icon").topLeft() - QPoint(5, 11));
    for (const auto &line : view.lines)
        if (controls.size() < 200)
            add(line, "screen text");
    auto result = WindowCapture::encoded(image);
    result.insert("stamp", stamp);
    result.insert("source", "screen");
    result.insert("controls", controls);
    return result;
}

// A spinner or a blinking caret never settles, so this only waits a moment.
void settle(const QJsonObject &window) {
    View now;
    QImage before;
    QString error;
    for (int attempt = 0, still = 0; attempt < 12 && still < 2; ++attempt) {
        QThread::msleep(70);
        if (!WindowCapture::image(renamed(window), now.window, now.image, &error))
            return;
        still = !before.isNull() && !changed(before, now.image) ? still + 1 : 0;
        before = now.image;
    }
}
}

QJsonObject ScreenReader::picture(const QJsonObject &window) {
    View view;
    QString error;
    return look(window, view, error) ? ::picture(view) : fail(error);
}

QJsonObject ScreenReader::content(const QJsonObject &window) {
    View view;
    QString error;
    if (!look(window, view, error))
        return fail(error);
    QJsonArray rows;
    for (const auto &line : view.lines)
        rows.append(QJsonObject{{"depth", 0}, {"role", "screen text"}, {"text", line.text}});
    return {{"rows", rows}, {"complete", true}, {"loading", rows.isEmpty()}, {"from_picture", true}};
}

int ScreenReader::find(const QList<Line> &lines, const QString &wanted, QString *error) {
    const auto plain = [](const QString &text) {
        static const QRegularExpression other("[^\\p{L}\\p{N}]+");
        return text.toCaseFolded().replace(other, " ").trimmed();
    };
    const auto query = plain(wanted);
    QList<int> whole, starts, inside;
    for (int i = 0; i < lines.size(); ++i) {
        const auto text = plain(lines[i].text);
        if (text == query)
            whole.append(i);
        else if (text.startsWith(query + ' '))
            starts.append(i);
        else if ((' ' + text + ' ').contains(' ' + query + ' '))
            inside.append(i);
    }
    for (const auto &matches : {whole, starts, inside}) {
        if (matches.size() == 1)
            return matches.first();
        if (matches.size() > 1) {
            *error = QString("“%1” is there %2 times. Pass the number of the right one.").arg(wanted).arg(matches.size());
            return -1;
        }
    }
    *error = QString("“%1” didn't appear.").arg(wanted);
    return -1;
}

bool ScreenReader::visible(const QList<Line> &lines, const QString &text) {
    QString problem;
    return find(lines, text, &problem) >= 0 || shows(lines, text);
}

bool ScreenReader::labelled(const QList<Line> &lines, const QRect &box) {
    return std::any_of(lines.begin(), lines.end(), [&](const Line &line) { return line.box.intersects(box); });
}

bool ScreenReader::asksForPassword(const QImage &image, const QPoint &around) {
    const QRect area(around - QPoint(280, 140), QSize(560, 280));
    return asksForPassword(recognize(image.copy(area.intersected(image.rect()))));
}

QJsonObject ScreenReader::perform(const QJsonObject &window, const QString &tool, const QJsonObject &args) {
    View view;
    QString error;
    const auto id = args["id"].toString();
    if (!id.isEmpty() ? !WindowCapture::image(window, view.window, view.image, &error) : !look(window, view, error))
        return fail(error);
    if (tool == "computer_read") {
        auto result = read(view, args);
        if (args["text_only"].toBool())
            return result;
        const auto shown = ::picture(view);
        for (auto it = shown.begin(); it != shown.end(); ++it)
            result.insert(it.key(), it.value());
        return result;
    }
    if (tool == "computer_key")
        return {{"ok", true}};
    if (tool == "computer_highlight") {
        const auto box = view.inWindow(locate(view.image, id)).translated(view.window.winX, view.window.winY);
        return box.isEmpty() ? fail("That part of the window changed. Read the window again.")
            : QJsonObject{{"ok", true}, {"screen_bounds", QJsonObject{{"x", box.x()}, {"y", box.y()}, {"w", box.width()}, {"h", box.height()}}}};
    }
    if (tool != "computer_click" && tool != "computer_type" && tool != "computer_scroll")
        return fail("This app hides its controls. Use computer_screenshot with computer_click_point instead.");
    const auto box = id.isEmpty() ? view.image.rect() : locate(view.image, id);
    if (box.isEmpty())
        return fail("That part of the window changed. Read the window again.");
    if (id.isEmpty() && tool == "computer_click")
        return fail("Choose something to click from computer_read.");
    if (id.isEmpty() && tool == "computer_type")
        return type(window, view, args);
    if (asksForPassword(view.image, box.center()))
        return fail("This window asks for a password. The user has to do this part.");
    const auto at = view.onScreen(box.center());
    if (Desktop::covered(window, at, view.around(box.center())))
        return fail("Something is covering that spot. Choose another one.");

    VirtualPointer pointer;
    if (tool == "computer_scroll") {
        const auto direction = args["direction"].toString();
        const int amount = std::clamp(args["amount"].toInt(3), 1, 20);
        const QPoint notches = direction == "up" ? QPoint(0, -amount) : direction == "down" ? QPoint(0, amount)
            : direction == "left" ? QPoint(-amount, 0) : direction == "right" ? QPoint(amount, 0) : QPoint();
        if (notches.isNull())
            return fail("Choose up, down, left or right.");
        if (!pointer.scroll(at, notches))
            return fail(pointer.error(), pointer.uncertain());
    } else if (!pointer.click(at)) {
        return fail(pointer.error(), pointer.uncertain());
    }
    QThread::msleep(250);
    if (tool == "computer_type")
        return type(window, view, args);
    View after;
    if (!WindowCapture::image(renamed(window), after.window, after.image, &error))
        return {{"ok", true}, {"window_changed", true}};
    return {{"ok", true}, {"window_changed", changed(view.image, after.image)}};
}

QJsonObject ScreenReader::steps(const QJsonObject &window, const QJsonArray &steps) {
    int completed = 0;
    QJsonArray sent;
    QString typed;
    // What was on screen before clicking an icon, kept until a new text shows that the click did what the assistant expected.
    std::optional<QList<Line>> beforeGuess;
    const auto report = [&](const QString &problem, bool uncertain = false) {
        QJsonObject result{{"ok", true}, {"completed", completed}, {"steps", steps.size()}};
        if (!sent.isEmpty())
            result.insert("already_sent", sent);
        if (!problem.isEmpty())
            result.insert("stopped", problem);
        if (uncertain)
            result.insert("uncertain", true);
        return result;
    };
    for (const QJsonValue value : steps) {
        const auto step = value.toObject();
        const auto action = step["action"].toString();
        const auto wanted = action == "verify" ? step["text"].toString() : step["query"].toString();
        QString error;
        if (completed)
            settle(window);
        auto args = step;
        if (!wanted.isEmpty()) {
            QDeadlineTimer limit(3500);
            View view;
            int found = -1;
            do {
                // The window can be renamed at any moment, which a look reports as a change, so only the last one counts.
                const bool looked = look(renamed(window), view, error);
                if (!looked && (limit.hasExpired() || asksForPassword(view.lines)))
                    return report(error);
                if (!looked)
                    continue;
                error.clear();
                found = action == "verify" ? (shows(view.lines, wanted) ? 0 : -1) : find(view.lines, wanted, &error);
            } while (found < 0 && !limit.hasExpired());
            if (found < 0)
                return report(error.isEmpty() ? QString("“%1” didn't appear.").arg(wanted) : error);
            if (action != "verify")
                args.insert("id", controlId(view.image, view.lines[found].box));
            if (beforeGuess && !visible(*beforeGuess, wanted))
                beforeGuess.reset();
        }
        const bool sends = step["submit"].toBool()
            || (action == "key" && QStringList{"enter", "return"}.contains(step["key"].toString().toLower()));
        if (sends && beforeGuess)
            return report("Nothing was sent. An icon was clicked, but everything named since was already on screen before that, so the "
                          "click may have done something else. Check the picture, then continue from there.");
        if (action == "click" && wanted.isEmpty()) {
            View view;
            if (!look(renamed(window), view, error))
                return report(error);
            if (!labelled(view.lines, locate(view.image, args["id"].toString())))
                beforeGuess = view.lines;
        }
        if (action == "wait")
            QThread::msleep(step["ms"].toInt());
        else if (action != "verify") {
            auto result = perform(renamed(window), "computer_" + action, args);
            if (action == "key" && result["ok"].toBool())
                result = WindowDriver::perform(renamed(window), "computer_key", args, true);
            if (result["ok"].toBool() && step["submit"].toBool())
                result = WindowDriver::perform(renamed(window), "computer_key", {{"key", "return"}}, true);
            if (!result["ok"].toBool())
                return report(result["error"].toString(), result["uncertain"].toBool());
            if (action == "type")
                typed = step["text"].toString();
            if (sends && !typed.isEmpty())
                sent.append(std::exchange(typed, {}).left(200));
        }
        ++completed;
    }
    settle(window);
    return report({});
}
