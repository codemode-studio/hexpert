#include "knowledge.h"

#include <QFile>
#include <QJsonObject>
#include <QPainter>
#include <QPdfWriter>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {
QJsonObject source(const QString &path, bool enabled = true) {
    return {{"path", path}, {"enabled", enabled}};
}

bool writeText(const QString &path, const QByteArray &text) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(text) == text.size();
}
}

class KnowledgeTests : public QObject {
    Q_OBJECT
private slots:
    void folderSkipsHiddenBinaryAndLinkedFiles() {
        QTemporaryDir dir;
        const auto docs = dir.filePath("docs");
        QVERIFY(QDir().mkpath(docs + "/nested"));
        QVERIFY(writeText(docs + "/nested/first.md", "Public"));
        QVERIFY(writeText(docs + "/.hidden.md", "Secret"));
        QVERIFY(writeText(docs + "/sample.txt", QByteArray("x\0y", 3)));
        QVERIFY(writeText(dir.filePath("private.md"), "Unshared"));
        QVERIFY(QFile::link(dir.filePath("private.md"), docs + "/link.md"));

        Knowledge kb;
        QSignalSpy loaded(&kb, &Knowledge::loaded);
        kb.refresh({source(docs), source(dir.filePath("private.md"), false)});
        QVERIFY(loaded.wait());
        QCOMPARE(kb.documents(), QStringList("Document nested/first.md:\nPublic"));
        QCOMPARE(kb.sources().first().toMap()["files"].toInt(), 1);
        QCOMPARE(kb.sources().last().toMap()["files"].toInt(), 0);
    }

    void rescanDropsOldTextAndPreservesUtf8AtLimit() {
        QTemporaryDir dir;
        const auto first = dir.filePath("one.md");
        const auto second = dir.filePath("two.md");
        QVERIFY(writeText(first, "Removed"));
        QVERIFY(writeText(second, QByteArray(Knowledge::budget() - 1, 'x') + "😄"));
        Knowledge kb;
        QSignalSpy loaded(&kb, &Knowledge::loaded);
        kb.refresh({source(first)});
        kb.refresh({source(second)});
        QVERIFY(loaded.wait());
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(kb.bytes(), Knowledge::budget() - 1);
        QVERIFY(kb.truncated());
        QCOMPARE(kb.documents().size(), 1);
        QVERIFY(kb.documents().first().endsWith('x'));
        QVERIFY(writeText(second, "Revised"));
        kb.reload();
        QVERIFY(kb.documents().isEmpty());
        QVERIFY(loaded.wait());
        QCOMPARE(kb.documents(), QStringList("Document two.md:\nRevised"));
        kb.refresh({});
        QVERIFY(!kb.loading());
        QVERIFY(kb.documents().isEmpty());
    }

    void extractsPdfTextWhenAvailable() {
        QTemporaryDir dir;
        const auto path = dir.filePath("report.pdf");
        {
            QPdfWriter pdf(path);
            QPainter painter(&pdf);
            QVERIFY(painter.isActive());
            painter.drawText(600, 600, "Quarterly report");
        }
        Knowledge kb;
        QSignalSpy loaded(&kb, &Knowledge::loaded);
        kb.refresh({source(path)});
        QVERIFY(loaded.wait());
        if (QFileInfo("/usr/bin/pdftotext").isExecutable()) {
            QCOMPARE(kb.documents().size(), 1);
            QVERIFY(kb.documents().first().contains("Quarterly report"));
        } else {
            QVERIFY(kb.documents().isEmpty());
            QVERIFY(kb.sources().first().toMap()["missingPdfTool"].toBool());
        }
    }
};

QTEST_MAIN(KnowledgeTests)
#include "knowledge_test.moc"
