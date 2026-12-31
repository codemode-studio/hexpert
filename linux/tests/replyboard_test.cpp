#include "replyboard.h"

#include <QJsonArray>
#include <QTest>

class ReplyBoardTest : public QObject {
    Q_OBJECT

private slots:
    void aReplyStaysUntilTheNextRequestUnlessItIsKept() {
        ReplyBoard board;
        board.show("flights", true);
        QVERIFY(board.apply({{"keep", "previous"}}).isEmpty());
        board.show("stock", true);
        QCOMPARE(board.ids(), QStringList({"flights", "stock"}));
        board.show("hotel", true);
        QCOMPARE(board.ids(), QStringList({"flights", "hotel"}));
        board.moveOn();
        QCOMPARE(board.ids(), QStringList({"flights"}));
        board.clear();
        QVERIFY2(board.ids().isEmpty(), "Stopping Hexpert clears kept replies too");
    }

    void keepingAllLastsUntilTheyAreCleared() {
        ReplyBoard board;
        board.show("flights", true);
        QVERIFY(board.apply({{"keep", "all"}}).isEmpty());
        board.show("stock", true);
        board.show("hotel", true);
        QVERIFY(board.apply({{"erase", QJsonArray{2}}}).isEmpty());
        QCOMPARE(board.ids(), QStringList({"flights", "hotel"}));
        QVERIFY(board.apply({{"keep", "none"}}).isEmpty());
        QVERIFY(board.ids().isEmpty());
        board.show("flights", true);
        board.show("stock", true);
        QCOMPARE(board.ids(), QStringList({"stock"}));
    }

    void newsLeavesAnUnreadReplyAndWrongCallsChangeNothing() {
        ReplyBoard board;
        board.show("flights", true);
        board.show("news", false);
        QCOMPARE(board.ids(), QStringList({"flights", "news"}));
        for (const QJsonObject &call : {QJsonObject{}, QJsonObject{{"keep", "some"}}, QJsonObject{{"erase", QJsonArray{1, 3}}}})
            QVERIFY(!board.apply(call).isEmpty());
        QCOMPARE(board.ids(), QStringList({"flights", "news"}));
        QVERIFY(board.kept().isEmpty());
    }
};

QTEST_GUILESS_MAIN(ReplyBoardTest)
#include "replyboard_test.moc"
