#include "screenreader.h"
#include "windowgesture.h"

#include <QBuffer>
#include <QPainter>
#include <QStandardPaths>
#include <QTest>

class ScreenReaderTests : public QObject {
    Q_OBJECT

    static QImage page(const QColor &background, const QColor &text, bool dotted = false) {
        QImage image(900, 760, QImage::Format_RGB32);
        image.fill(background);
        QPainter painter(&image);
        for (int y = 0; dotted && y < image.height(); y += 4)
            for (int x = 0; x < image.width(); x += 4) {
                painter.fillRect(x, y, 2, 2, "#2c3946");
                painter.fillRect(x + 2, y + 2, 2, 2, "#2c3946");
            }
        painter.setRenderHint(QPainter::Antialiasing);
        QFont font("sans-serif");
        font.setPixelSize(16);
        painter.setFont(font);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#22bb66"));
        painter.drawRoundedRect(20, 20, 130, 34, 8, 8);
        painter.setPen(Qt::white);
        painter.drawText(QRect(20, 20, 130, 34), Qt::AlignCenter, "New thread");
        painter.setPen(text);
        painter.drawText(24, 100, "Weather site");
        painter.drawText(400, 100, "Settings");
        painter.drawText(24, 400, "How many notes are there");
        return image;
    }

    static QStringList names(const QList<ScreenReader::Line> &lines) {
        QStringList result;
        for (const auto &line : lines)
            result.append(line.text);
        return result;
    }

    static QString stamp(const QImage &image) {
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        return WindowGesture::stamp({{"image", QString::fromLatin1(png.toBase64())}});
    }

private slots:
    void readsTheWordNextToTheTextCursor() {
        if (QStandardPaths::findExecutable("tesseract").isEmpty())
            QSKIP("Needs tesseract");
        QImage field(600, 120, QImage::Format_RGB32);
        field.fill(QColor("#262b36"));
        QPainter painter(&field);
        painter.setRenderHint(QPainter::Antialiasing);
        QFont font("sans-serif");
        font.setPixelSize(15);
        painter.setFont(font);
        painter.setPen(Qt::white);
        painter.drawText(30, 50, "Say hello.");
        const int end = 30 + QFontMetrics(font).horizontalAdvance("Say hello.");
        painter.fillRect(end - 1, 36, 1, 18, Qt::white);
        painter.end();
        QVERIFY2(names(ScreenReader::recognize(field)).join(' ').contains("Say hello"), qPrintable(names(ScreenReader::recognize(field)).join(" | ")));
    }

    void readsPlainTextAndColouredButtonsInLightAndDarkThemes_data() {
        QTest::addColumn<QColor>("background");
        QTest::addColumn<QColor>("text");
        QTest::addColumn<bool>("dotted");
        QTest::newRow("dark") << QColor("#101820") << QColor("#dddddd") << false;
        QTest::newRow("light") << QColor("#ffffff") << QColor("#222222") << false;
        QTest::newRow("dotted wallpaper") << QColor("#101820") << QColor("#dddddd") << true;
    }

    void readsPlainTextAndColouredButtonsInLightAndDarkThemes() {
        if (QStandardPaths::findExecutable("tesseract").isEmpty())
            QSKIP("Needs tesseract");
        QFETCH(QColor, background);
        QFETCH(QColor, text);
        QFETCH(bool, dotted);
        QString error;
        const auto lines = ScreenReader::recognize(page(background, text, dotted), &error);
        QCOMPARE(error, QString());
        const auto found = names(lines);
        int read = 0;
        for (const auto *wanted : {"New thread", "Weather site", "Settings", "How many notes are there"})
            read += found.contains(wanted);
        QVERIFY2(read >= (dotted ? 3 : 4), qPrintable(found.join(" | ")));
        const auto button = std::find_if(lines.begin(), lines.end(), [](const auto &line) { return line.text == "New thread"; });
        QVERIFY(QRect(20, 20, 130, 34).contains(button->box.center()));
    }

    void anIdOnlyMatchesWhileThatSpotLooksTheSame() {
        auto image = page("#101820", "#dddddd");
        const QRect button(30, 26, 110, 22);
        const auto id = ScreenReader::controlId(image, button);
        QVERIFY(ScreenReader::owns(id));
        QCOMPARE(ScreenReader::locate(image, id), button);
        QPainter(&image).fillRect(400, 300, 200, 200, Qt::white);
        QCOMPARE(ScreenReader::locate(image, id), button);
        QPainter(&image).fillRect(button, Qt::white);
        QVERIFY(ScreenReader::locate(image, id).isEmpty());
        QVERIFY(ScreenReader::locate(image, "screen:5000,0,10,10:" + id.section(':', 2)).isEmpty());
        QVERIFY(!ScreenReader::owns("4f2a"));
    }

    void aPointCanBeClickedOnlyWhileItsSurroundingsLookTheSame() {
        auto image = page("#101820", "#dddddd");
        const auto before = stamp(image);
        QPainter(&image).fillRect(600, 600, 100, 100, Qt::white);
        const auto after = stamp(image);
        QVERIFY(WindowGesture::sameAround(before, after, {{80, 36}}));
        QVERIFY(!WindowGesture::sameAround(before, after, {{80, 36}, {640, 640}}));
        QVERIFY(!WindowGesture::sameAround(before, {}, {{80, 36}}));
    }

    void stopsAtAPasswordPromptButNotAtTalkAboutPasswords() {
        const auto asks = [](const QString &text) { return ScreenReader::asksForPassword({{text, {0, 0, 10, 10}}}); };
        QVERIFY(asks("Password"));
        QVERIFY(asks("Enter your password"));
        QVERIFY(asks("Digite sua senha"));
        QVERIFY(!asks("Passwords"));
        QVERIFY(!asks("I changed how the password reset email is sent to people"));
    }

    void confirmsTypedTextDespiteSmallReadingMistakes() {
        const QList<ScreenReader::Line> lines{{"Please add a functlon that counts", {0, 0, 10, 10}}, {"the notes", {0, 20, 10, 10}}};
        QVERIFY(ScreenReader::shows(lines, "Please add a function that counts the notes"));
        QVERIFY(!ScreenReader::shows(lines, "Delete every weather page tomorrow morning"));
    }

    void findsTheLineAStepNames() {
        const auto lines = [](const QStringList &texts) {
            QList<ScreenReader::Line> result;
            for (const auto &text : texts)
                result.append({text, QRect(0, int(result.size()) * 20, 100, 16)});
            return result;
        };
        const auto shown = lines({"New thread Ctrl+N", "Projects", "No project", "hexpert", "Ask anything, or type a command", "Open", "Open"});
        QString problem;
        QCOMPARE(ScreenReader::find(shown, "no project", &problem), 2);
        QCOMPARE(ScreenReader::find(shown, "Ask anything", &problem), 4);
        QCOMPARE(ScreenReader::find(shown, "New thread", &problem), 0);
        QCOMPARE(ScreenReader::find(shown, "type a command", &problem), 4);
        QCOMPARE(ScreenReader::find(shown, "Project", &problem), 2);
        QCOMPARE(ScreenReader::find(shown, "Open", &problem), -1);
        QVERIFY(problem.contains("2 times"));
        QCOMPARE(ScreenReader::find(shown, "Settings", &problem), -1);
        // What was there before an icon was clicked proves nothing about the click.
        QVERIFY(ScreenReader::visible(shown, "Ask anything"));
        QVERIFY(!ScreenReader::visible(shown, "Settings"));
        QVERIFY(problem.contains("didn't appear"));
    }
};

QTEST_MAIN(ScreenReaderTests)
#include "screenreader_test.moc"
