#include "annotation.h"

#include <QtTest>

using namespace Annotation;

class AnnotationTests : public QObject {
    Q_OBJECT

    static constexpr QRect store{1000, 0, 1600, 1000};

    static Look::Element button(const QString &label, int x) { return {"button", label, {1000 + x, 400, 100, 40}}; }
    static Look look(qint64 ms, int window = 1) {
        return {ms, window, "Store", "Checkout", store, {}, {button("Save", 100), button("Total", 400), button("Pay", 700), {"form", "Page", store}}};
    }
    static Point over(qint64 ms, int x, int window = 1) { return {ms, {1050 + x, 420}, window}; }
    static QStringList labels(const QList<Note> &notes) {
        QStringList result;
        for (const auto &note : notes)
            result.append(note.target ? note.target->label : "nothing");
        return result;
    }

private slots:
    void eachSentenceGoesToWhatThePointerRestedOnWhileItWasSaid() {
        Recording recording;
        recording.durationMs = 8000;
        recording.looks = {look(0)};
        recording.pointer = {over(0, 100), over(2600, 250), over(2800, 400), over(6000, 700)};
        recording.clicks = {over(7000, 700), {7200, {1300, 900}, 1}};
        recording.lines = sentences({1000, 5000, "Move this left. This price is wrong."});
        const auto result = notes(recording);

        QCOMPARE(labels(result), QStringList({"Save", "Total", "Pay"}));
        QCOMPARE(result[0].said, "Move this left.");
        QCOMPARE(result[1].said, "This price is wrong.");
        QVERIFY(result[2].clicked && result[2].said.isEmpty());
    }

    void aSentenceAboutTwoThingsNamesBothButNotWhatThePointerPassedOver() {
        Recording recording;
        recording.durationMs = 6000;
        recording.looks = {look(0)};
        recording.pointer = {over(0, 100), over(2500, 400), over(2700, 700)};
        recording.lines = {{500, 4500, "These two look the same."}};
        const auto result = notes(recording);

        QCOMPARE(labels(result), QStringList{"Save"});
        QCOMPARE(result[0].names(), "“Save” button, “Pay” button");
    }

    void scrollingUnderAStillPointerNamesWhatIsThereNow() {
        Recording recording;
        recording.durationMs = 8000;
        auto scrolled = look(4000);
        scrolled.elements = {button("Refund", 100)};
        recording.looks = {look(0), scrolled};
        recording.pointer = {over(0, 100)};
        recording.lines = {{5000, 6500, "Rename this."}};

        QCOMPARE(labels(notes(recording)), QStringList{"Refund"});
    }

    void aLookAtOneWindowNeverNamesAnother() {
        Recording recording;
        recording.durationMs = 6000;
        recording.looks = {look(0, 1)};
        recording.pointer = {over(0, 100, 1), over(3000, 100, 2)};
        recording.clicks = {over(3500, 100, 2)};
        recording.lines = {{3500, 4500, "This one."}};

        QCOMPARE(labels(notes(recording)), QStringList{"nothing"});
    }

    void aDrawingBelongsToTheWordsAroundItAndNamesWhatItSurrounds() {
        Recording recording;
        recording.durationMs = 20000;
        recording.looks = {look(0)};
        recording.pointer = {over(0, 100), {5000, {1390, 390}, 1}, {6000, {1510, 450}, 1}};
        recording.strokes = {{{5000, {1390, 390}, 1}, {6000, {1510, 450}, 1}}, {{15000, {1100, 800}, 1}, {15500, {1160, 860}, 1}}};
        recording.lines = {{1000, 2000, "Rename this."}, {6800, 8000, "This gap is too big."}, {8400, 9000, "Make it half."}};
        const auto result = notes(recording);

        QCOMPARE(labels(result), QStringList({"Save", "Total", ""}));
        QCOMPARE(result[1].said, "This gap is too big. Make it half.");
        QCOMPARE(result[1].frameMs, 6000);
        QCOMPARE(result[2].target->name(), "Checkout");
    }

    void aPictureLeavesOutTheRestOfTheWindow() {
        Note note;
        note.target = Target{"Store", "Checkout", "button", "Pay", {1700, 500, 100, 40}};
        QCOMPARE(view(note, store).size(), QSize(480, 300));
        QVERIFY(view(note, store).contains(note.target->frame));
        note.target->frame = {1010, 10, 100, 40};
        QCOMPARE(view(note, store), QRect(1000, 0, 480, 300));

        QTemporaryDir folder;
        QImage window(store.size() * 2, QImage::Format_RGB32);
        window.fill(Qt::white);
        auto shown = look(0);
        shown.picture = folder.filePath("window.png");
        QVERIFY(window.save(shown.picture));
        QCOMPARE(picture(note, shown, {}).size(), QSize(960, 600));
    }
};

QTEST_GUILESS_MAIN(AnnotationTests)
#include "annotation_test.moc"
