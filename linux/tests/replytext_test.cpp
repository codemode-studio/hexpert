#include "replytext.h"

#include <QTest>

class ReplyTextTests : public QObject {
    Q_OBJECT
    ReplyText replies;
private slots:
    void separatesAdviceFromSpokenWordsAndKeepsCodeIntact() {
        const auto reply = replies.format(
            "## Plan\n\nStart with **one** `file_name`.\n\n- *List* it\n\n"
            "```txt\nNote: code sample\n```\nNote: Ask for a date.");
        const auto html = reply["html"].toString();
        QVERIFY2(html.contains("<b>Plan</b>"), qPrintable(html));
        QVERIFY2(html.contains("<b>one</b>"), qPrintable(html));
        QVERIFY2(html.contains("<code>file_name</code>"), qPrintable(html));
        QVERIFY(html.contains("<i>List</i>"));
        QVERIFY(html.contains("sample"));
        QVERIFY(!html.contains("Ask for a date"));
        QCOMPARE(reply["note"].toString(), "Ask for a date.");
        QCOMPARE(reply["preview"], reply["html"]);
    }

    void neverEmitsProviderLinksOrActiveMarkup() {
        const auto html = replies.format("<img src='file:///secret'> <script>x</script> \u202e"
            "[**Open** docs](https://external.invalid) ![thumbnail](file:///tracking.png)")["html"].toString();
        QVERIFY2(html.contains("&lt;img"), qPrintable(html));
        QVERIFY(html.contains("&lt;script&gt;"));
        QVERIFY(html.contains("<b>Open</b> docs"));
        for (const auto &unsafe : {"<img", "<script", "<a ", "external.invalid", "tracking.png", "\u202e"})
            QVERIFY2(!html.contains(unsafe), qPrintable(html));
    }

    void previewsAnOutcomeOrTheFirstListItems() {
        const auto answer = replies.format("Done. Saved your copy.\n\n" + QString("Details ").repeated(90));
        QVERIFY(answer["folded"].toBool());
        QVERIFY(!answer["preview"].toString().contains("Details"));
        QVERIFY(answer["html"].toString().contains("Details"));
        const auto list = replies.format("Options:\n" + QString("- One\n").repeated(16) + "- Last");
        QVERIFY(list["preview"].toString().contains("One"));
        QVERIFY(!list["preview"].toString().contains("Last"));
        QCOMPARE(replies.autoDismissDelayMs("Done."), 8000);
        QCOMPARE(replies.autoDismissDelayMs("Unavailable", true), 12000);
        QCOMPARE(replies.autoDismissDelayMs(QString("word ").repeated(60)), 16000);
    }
};

QTEST_MAIN(ReplyTextTests)
#include "replytext_test.moc"
