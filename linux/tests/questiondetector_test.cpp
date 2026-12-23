#include "questiondetector.h"

#include <QCoreApplication>
#include <QTest>

class QuestionDetectorTest : public QObject {
    Q_OBJECT

private slots:
    void detectsRealWorldQuestions_data() {
        QTest::addColumn<QString>("text");
        QTest::newRow("salary-range")
            << QStringLiteral("Okay, that makes a lot of sense. And in terms of salary expectations, do you have like a specific number or range in mind that would be ideal for you?");
        QTest::newRow("pt-experience")
            << QStringLiteral("Você já trabalhou com contas a receber antes? Como foi essa experiência?");
        QTest::newRow("offline-approach")
            << QStringLiteral("and the app has to work offline for field teams. So given all of that, how would you approach building a feature?");
        QTest::newRow("background")
            << QStringLiteral("Hi, thanks for joining today. Can you tell me a bit about your background?");
        QTest::newRow("pt-start-date")
            << QStringLiteral("Beleza. E quando você poderia começar?");
        QTest::newRow("linux-launch")
            << QStringLiteral("When can we launch?");
        QTest::newRow("linux-review")
            << QStringLiteral("How was the review?");
        QTest::newRow("curly-apostrophe")
            << QStringLiteral("What\u2019s your take on the rollout plan?");
        QTest::newRow("group-addressed")
            << QStringLiteral("Any thoughts from the team on this approach.");
    }

    void detectsRealWorldQuestions() {
        QFETCH(QString, text);
        QuestionDetector detector;
        QVERIFY(detector.accept(text, 10, {}));
    }

    void ignoresStatementsBackchannelsTagsAndAudioChecks_data() {
        QTest::addColumn<QString>("text");
        QTest::newRow("mm-hmm") << QStringLiteral("Mm-hmm.");
        QTest::newRow("absolutely") << QStringLiteral("Absolutely. Absolutely.");
        QTest::newRow("statement") << QStringLiteral("Let me explain how our process works.");
        QTest::newRow("pt-tag") << QStringLiteral("e o nosso foco, lógico, é em pagamentos, né?");
        QTest::newRow("audio-check-group") << QStringLiteral("Can everyone hear me?");
        QTest::newRow("pt-statement") << QStringLiteral("Ele trabalhou com empresas de investimento nos Estados Unidos");
        QTest::newRow("audio-check-you") << QStringLiteral("Can you hear me?");
        QTest::newRow("audio-check-muted") << QStringLiteral("Am I muted?");
        QTest::newRow("audio-check-mic") << QStringLiteral("Is my mic working?");
        QTest::newRow("pt-audio-check-esta") << QStringLiteral("Você está me ouvindo?");
        QTest::newRow("pt-audio-check-estao") << QStringLiteral("Estão me ouvindo?");
        QTest::newRow("en-tag") << QStringLiteral("The release goes out on Friday, right?");
        QTest::newRow("short-unnamed") << QStringLiteral("Hello?");
        QTest::newRow("blank") << QStringLiteral("   \n\t  ");
    }

    void ignoresStatementsBackchannelsTagsAndAudioChecks() {
        QFETCH(QString, text);
        QuestionDetector detector;
        QVERIFY(!detector.accept(text, 10, {}));
    }

    void nameTargetingTurnsRequestsAndTagsIntoQuestions() {
        QuestionDetector detector;
        QVERIFY(!detector.accept(QStringLiteral("Donald, walk us through the payments flow."), 10, {}));

        detector.clear();
        QVERIFY(detector.accept(QStringLiteral("Donald, walk us through the payments flow."), 10, QStringLiteral("Donald")));

        detector.clear();
        QVERIFY(detector.accept(QStringLiteral("Donald, walk us through the payments flow."), 10, QStringLiteral("Donald Smith")));

        detector.clear();
        QVERIFY(detector.accept(QStringLiteral("Joao, pode explicar o plano de entrega."), 10, QStringLiteral("João Silva")));

        detector.clear();
        QVERIFY(detector.accept(QStringLiteral("Donald?"), 10, QStringLiteral("Donald")));

        detector.clear();
        QVERIFY(detector.accept(QStringLiteral("Donald, the release goes out on Friday, right?"), 10, QStringLiteral("Donald")));
    }

    void deduplicatesSimilarQuestionsAndSuppressesEchoes() {
        QuestionDetector detector;
        const auto first = QStringLiteral("And in terms of salary expectations, do you have a specific range in mind?");
        const auto paraphrase = QStringLiteral("So in terms of salary expectations, do you have a specific range in mind?");

        QVERIFY(detector.accept(first, 0, {}));
        QVERIFY(!detector.accept(first, 0, {}));
        QVERIFY(!detector.accept(first, 15, {}));
        QVERIFY(!detector.accept(paraphrase, 30, {}));
        QVERIFY(!detector.accept(paraphrase, 600, {}));
        QVERIFY(detector.accept(paraphrase, 601, {}));

        // A plain statement after the dedupe window expires must not re-fire the old question.
        QVERIFY(!detector.accept(QStringLiteral("Let me explain how our process works."), 1205, {}));

        // Curly vs straight apostrophe echo and trailing backchannel do not re-trigger.
        detector.clear();
        QVERIFY(detector.accept(QStringLiteral("What\u2019s your take on the rollout plan?"), 10, {}));
        QVERIFY(!detector.accept(QStringLiteral("What's your take on the rollout plan?"), 10, {}));
        QVERIFY(!detector.accept(QStringLiteral("Mm-hmm."), 20, {}));

        // An earlier audio check or tag question must not mask a following named request.
        detector.clear();
        QVERIFY(!detector.accept(QStringLiteral("Can everyone hear me?"), 10, QStringLiteral("Donald")));
        QVERIFY(detector.accept(QStringLiteral("Donald, walk us through the payments flow."), 15, QStringLiteral("Donald")));
    }

    void enforcesMinimumGapAndFiresSequentialDistinctQuestions() {
        QuestionDetector detector;
        QVERIFY(detector.accept(
            QStringLiteral("Next one. If a screen in a mobile app feels slow, where would you start to make it faster?"),
            53, QStringLiteral("Donald")));
        QVERIFY(!detector.accept(
            QStringLiteral("How do you decide when a feature is ready to ship?"),
            56, QStringLiteral("Donald")));
        QVERIFY(detector.accept(
            QStringLiteral("How do you decide when a feature is ready to ship?"),
            87, QStringLiteral("Donald")));
    }

    void joinsMultiChunkAndMultilineContextWithinMacLimits() {
        // Multi-chunk fragment where context and name precede the request.
        QuestionDetector detector;
        QVERIFY(!detector.accept(QStringLiteral("Donald, about the offline payments release."), 10, QStringLiteral("Donald")));
        QVERIFY(detector.accept(QStringLiteral("Walk us through how the retry flow works."), 12, QStringLiteral("Donald")));

        // Split question where the first fragment already triggers must not double-fire on completion.
        detector.clear();
        QVERIFY(detector.accept(
            QStringLiteral("and the app has to work offline for field teams. So given all of that, how would you"),
            59, {}));
        QVERIFY(!detector.accept(QStringLiteral("approach building a feature?"), 64, {}));

        // Multiline single chunk with repeated recognizer noise collapsed.
        detector.clear();
        QVERIFY(detector.accept(
            QStringLiteral("I'm so pretty soft.\nI'm so pretty soft.\nand the app has to work offline for field teams.\nHow does the cache stay fresh?"),
            20, {}));

        // Context beyond Mac's 6-line cap drops out of the window.
        detector.clear();
        QVERIFY(!detector.accept(QStringLiteral("Donald, remember the payments flow."), 1, QStringLiteral("Donald")));
        for (int i = 0; i < 6; ++i) {
            QVERIFY(!detector.accept(
                QStringLiteral("Background note number %1 about the general roadmap.").arg(i + 1),
                10 + i * 5, QStringLiteral("Donald")));
        }
        QVERIFY(!detector.accept(QStringLiteral("Walk us through the retry logic."), 50, QStringLiteral("Donald")));
    }

    void preservesLinuxLocaleSupport() {
        QuestionDetector detector;

        // Portuguese without question mark (from existing Linux heuristic).
        QVERIFY(detector.accept(QStringLiteral("A gente precisa saber se você poderia ajudar hoje."), 10, {}));

        // Arabic with Arabic question mark, voice check, backchannel, tag, and name.
        detector.clear();
        QVERIFY(detector.accept(QStringLiteral("هل يمكنك توضيح خطة الإطلاق؟"), 10, {}));
        QVERIFY(!detector.accept(QStringLiteral("حسناً."), 20, {}));
        QVERIFY(!detector.accept(QStringLiteral("هل الجميع يسمعني الآن؟"), 30, {}));
        QVERIFY(!detector.accept(QStringLiteral("التركيز على المدفوعات، صح؟"), 40, {}));
        QVERIFY(detector.accept(QStringLiteral("أحمد، ما رأيك؟"), 50, QStringLiteral("أحمد")));

        // Danish question, named request, audio check, tag, and backchannel.
        detector.clear();
        QVERIFY(detector.accept(QStringLiteral("Hvornår kan vi lancere?"), 10, {}));
        QVERIFY(detector.accept(QStringLiteral("Donald, kan du gennemgå betalingsflowet."), 20, QStringLiteral("Donald")));
        QVERIFY(!detector.accept(QStringLiteral("Kan alle høre mig?"), 30, {}));
        QVERIFY(!detector.accept(QStringLiteral("Vores fokus er på betalinger, ikke?"), 40, {}));
        QVERIFY(!detector.accept(QStringLiteral("Ja, tak."), 50, {}));

        // Fullwidth question mark (from existing Linux heuristic).
        detector.clear();
        QVERIFY(detector.accept(QStringLiteral("我们下周发布。什么时候可以发布？"), 10, {}));
        QVERIFY(!detector.accept(QStringLiteral("真的？"), 20, {}));
    }

    void clearResetsStateAcrossMeetingsAndConsent() {
        QuestionDetector detector;
        const auto question = QStringLiteral("Can you tell me a bit about your background?");
        QVERIFY(detector.accept(question, 10, {}));
        QVERIFY(!detector.accept(question, 11, {}));

        detector.clear();
        QVERIFY(detector.accept(question, 0, {}));

        // Context from before clear() must not carry over.
        detector.clear();
        QVERIFY(!detector.accept(QStringLiteral("Donald, about the payments release."), 10, QStringLiteral("Donald")));
        detector.clear();
        QVERIFY(!detector.accept(QStringLiteral("Walk us through the retry logic."), 12, QStringLiteral("Donald")));
    }
};

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QuestionDetectorTest tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "questiondetector_test.moc"
