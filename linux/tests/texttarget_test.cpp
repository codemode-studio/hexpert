#include <atspi/atspi.h>
#include "inputmethod.h"
#include "texttarget.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSemaphore>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <cstring>
#include <functional>
#include <mutex>
#include <vector>

namespace {

struct FakeNodeData {
    AtspiRole role = ATSPI_ROLE_FRAME;
    guint pid = 0;
    QByteArray busName;
    QByteArray path;
    QSet<AtspiStateType> states;
    bool hasText = false;
    bool hasEditable = false;
    std::vector<char32_t> codePoints;
    int caret = 0;
    int selections = 0;
    bool gtkCaretBeforeInsert = false;
    bool replaceSpaceWithNbsp = false;
    bool failDelete = false;
    bool partialCorruptOnFailDelete = false;
    bool failInsert = false;
    bool silentNoOpInsert = false;
    bool failSetCaret = false;
    int deleteCalls = 0;
    int insertCalls = 0;
    int getTextCalls = 0;
    std::vector<AtspiAccessible *> children;
};

struct FakeAtspiAccessible {
    AtspiAccessible base;
    FakeNodeData *data;
};

struct FakeAtspiStateSet {
    AtspiStateSet base;
    QSet<AtspiStateType> *states;
};

struct FakeAtspiApp {
    AtspiApplication base;
};

GType fakeAtspiObjectType() {
    static GType type = 0;
    if (!type) {
        static const GTypeInfo info = {
            sizeof(AtspiObjectClass),
            nullptr, nullptr, nullptr, nullptr, nullptr,
            sizeof(FakeAtspiAccessible),
            0,
            nullptr,
            nullptr
        };
        type = g_type_register_static(G_TYPE_OBJECT, "HexpertFakeAtspiObject", &info, GTypeFlags(0));
    }
    return type;
}

GType fakeAtspiStateSetType() {
    static GType type = 0;
    if (!type) {
        static const GTypeInfo info = {
            sizeof(AtspiStateSetClass),
            nullptr, nullptr, nullptr, nullptr, nullptr,
            sizeof(FakeAtspiStateSet),
            0,
            nullptr,
            nullptr
        };
        type = g_type_register_static(G_TYPE_OBJECT, "HexpertFakeAtspiStateSet", &info, GTypeFlags(0));
    }
    return type;
}

GType fakeAtspiAppType() {
    static GType type = 0;
    if (!type) {
        static const GTypeInfo info = {
            sizeof(AtspiApplicationClass),
            nullptr, nullptr, nullptr, nullptr, nullptr,
            sizeof(FakeAtspiApp),
            0,
            nullptr,
            nullptr
        };
        type = g_type_register_static(G_TYPE_OBJECT, "HexpertFakeAtspiApp", &info, GTypeFlags(0));
    }
    return type;
}

void fakeStateSetFinalize(gpointer data, GObject *) {
    delete static_cast<QSet<AtspiStateType> *>(data);
}

std::vector<char32_t> toCodePoints(const QString &text) {
    const auto ucs4 = text.toUcs4();
    return {ucs4.begin(), ucs4.end()};
}

QString fromCodePoints(const std::vector<char32_t> &cps, int start, int end) {
    if (start < 0 || end < start || end > static_cast<int>(cps.size()))
        return {};
    return QString::fromUcs4(cps.data() + start, end - start);
}

struct FakeEnv {
    std::mutex mutex;
    bool initialized = false;
    AtspiAccessible *desktop = nullptr;
    std::vector<std::unique_ptr<FakeNodeData>> nodes;
    std::vector<AtspiAccessible *> liveObjects;
    std::vector<AtspiApplication *> liveApps;
    std::function<void()> onBeforeDelete;
    std::function<void()> onBeforeInsert;
    std::function<void()> onFindDesktop;
    QString windowFile;
    QString rcFile;

    void reset() {
        std::lock_guard<std::mutex> lock(mutex);
        onBeforeDelete = {};
        onBeforeInsert = {};
        onFindDesktop = {};
        desktop = nullptr;
        for (auto *obj : liveObjects) {
            auto *fake = reinterpret_cast<FakeAtspiAccessible *>(obj);
            fake->data = nullptr;
            fake->base.parent.path = nullptr;
            fake->base.parent.app = nullptr;
            g_object_unref(obj);
        }
        liveObjects.clear();
        for (auto *app : liveApps) {
            app->bus_name = nullptr;
            g_object_unref(app);
        }
        liveApps.clear();
        nodes.clear();
    }

    AtspiAccessible *makeNode(FakeNodeData init) {
        auto data = std::make_unique<FakeNodeData>(std::move(init));
        auto *obj = reinterpret_cast<FakeAtspiAccessible *>(g_object_new(fakeAtspiObjectType(), nullptr));
        obj->data = data.get();
        if (!data->busName.isEmpty()) {
            auto *app = reinterpret_cast<AtspiApplication *>(g_object_new(fakeAtspiAppType(), nullptr));
            app->bus_name = data->busName.data();
            liveApps.push_back(app);
            obj->base.parent.app = app;
        }
        if (!data->path.isEmpty())
            obj->base.parent.path = data->path.data();
        auto *acc = reinterpret_cast<AtspiAccessible *>(obj);
        liveObjects.push_back(acc);
        nodes.push_back(std::move(data));
        return acc;
    }

    void setActiveWindow(const QJsonObject &obj, int exitCode = 0) const {
        QFile f(windowFile);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        f.close();
        QFile rc(rcFile);
        QVERIFY(rc.open(QIODevice::WriteOnly | QIODevice::Truncate));
        rc.write(QByteArray::number(exitCode));
        rc.close();
    }

    void setActiveWindowRaw(const QByteArray &raw, int exitCode = 0) const {
        QFile f(windowFile);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(raw);
        f.close();
        QFile rc(rcFile);
        QVERIFY(rc.open(QIODevice::WriteOnly | QIODevice::Truncate));
        rc.write(QByteArray::number(exitCode));
        rc.close();
    }
};

FakeEnv &env() {
    static FakeEnv instance;
    return instance;
}

FakeNodeData *nodeOf(void *obj) {
    if (!obj)
        return nullptr;
    return reinterpret_cast<FakeAtspiAccessible *>(obj)->data;
}

QSet<AtspiStateType> editableMultiLineStates() {
    return {
        ATSPI_STATE_FOCUSED,
        ATSPI_STATE_MULTI_LINE,
        ATSPI_STATE_EDITABLE,
        ATSPI_STATE_VISIBLE,
        ATSPI_STATE_SENSITIVE,
    };
}

} // namespace

extern "C" {

GType atspi_object_get_type(void) {
    return fakeAtspiObjectType();
}

gboolean atspi_is_initialized(void) {
    std::lock_guard<std::mutex> lock(env().mutex);
    return env().initialized ? TRUE : FALSE;
}

int atspi_init(void) {
    std::lock_guard<std::mutex> lock(env().mutex);
    env().initialized = true;
    return 0;
}

void atspi_set_timeout(gint, gint) {}

void atspi_set_main_context(GMainContext *) {}

AtspiAccessible *atspi_get_desktop(gint index) {
    std::function<void()> hook;
    AtspiAccessible *result = nullptr;
    {
        std::lock_guard<std::mutex> lock(env().mutex);
        hook = env().onFindDesktop;
        if (index == 0 && env().desktop) {
            g_object_ref(env().desktop);
            result = env().desktop;
        }
    }
    if (hook)
        hook();
    return result;
}

void atspi_accessible_clear_cache_single(AtspiAccessible *) {}

gint atspi_accessible_get_child_count(AtspiAccessible *obj, GError **) {
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    return node ? static_cast<gint>(node->children.size()) : 0;
}

AtspiAccessible *atspi_accessible_get_child_at_index(AtspiAccessible *obj, gint child_index, GError **) {
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    if (!node || child_index < 0 || static_cast<size_t>(child_index) >= node->children.size())
        return nullptr;
    auto *child = node->children[static_cast<size_t>(child_index)];
    if (child)
        g_object_ref(child);
    return child;
}

guint atspi_accessible_get_process_id(AtspiAccessible *obj, GError **) {
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    return node ? node->pid : 0;
}

AtspiRole atspi_accessible_get_role(AtspiAccessible *obj, GError **) {
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    return node ? node->role : ATSPI_ROLE_INVALID;
}

AtspiStateSet *atspi_accessible_get_state_set(AtspiAccessible *obj) {
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    if (!node)
        return nullptr;
    auto *set = reinterpret_cast<FakeAtspiStateSet *>(g_object_new(fakeAtspiStateSetType(), nullptr));
    set->states = new QSet<AtspiStateType>(node->states);
    g_object_weak_ref(G_OBJECT(set), fakeStateSetFinalize, set->states);
    return reinterpret_cast<AtspiStateSet *>(set);
}

gboolean atspi_state_set_contains(AtspiStateSet *set, AtspiStateType state) {
    if (!set)
        return FALSE;
    auto *fake = reinterpret_cast<FakeAtspiStateSet *>(set);
    return (fake->states && fake->states->contains(state)) ? TRUE : FALSE;
}

AtspiText *atspi_accessible_get_text_iface(AtspiAccessible *obj) {
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    if (!node || !node->hasText)
        return nullptr;
    g_object_ref(obj);
    return reinterpret_cast<AtspiText *>(obj);
}

AtspiEditableText *atspi_accessible_get_editable_text_iface(AtspiAccessible *obj) {
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    if (!node || !node->hasEditable)
        return nullptr;
    g_object_ref(obj);
    return reinterpret_cast<AtspiEditableText *>(obj);
}

gint atspi_text_get_n_selections(AtspiText *obj, GError **) {
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    return node ? node->selections : -1;
}

gint atspi_text_get_caret_offset(AtspiText *obj, GError **) {
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    return node ? node->caret : -1;
}

gint atspi_text_get_character_count(AtspiText *obj, GError **) {
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    return node ? static_cast<gint>(node->codePoints.size()) : -1;
}

gchar *atspi_text_get_text(AtspiText *obj, gint start_offset, gint end_offset, GError **) {
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    if (!node || start_offset < 0 || end_offset < start_offset
        || end_offset > static_cast<gint>(node->codePoints.size()))
        return nullptr;
    ++node->getTextCalls;
    const auto utf8 = fromCodePoints(node->codePoints, start_offset, end_offset).toUtf8();
    return g_strndup(utf8.constData(), static_cast<gsize>(utf8.size()));
}

gboolean atspi_text_set_caret_offset(AtspiText *obj, gint new_offset, GError **) {
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    if (!node || node->failSetCaret || new_offset < 0
        || new_offset > static_cast<gint>(node->codePoints.size()))
        return FALSE;
    node->caret = new_offset;
    return TRUE;
}

gboolean atspi_editable_text_delete_text(AtspiEditableText *obj, gint start_pos, gint end_pos, GError **) {
    std::function<void()> hook;
    {
        std::lock_guard<std::mutex> lock(env().mutex);
        hook = env().onBeforeDelete;
    }
    if (hook)
        hook();
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    if (!node)
        return FALSE;
    ++node->deleteCalls;
    if (node->failDelete) {
        if (node->partialCorruptOnFailDelete && !node->codePoints.empty()) {
            node->codePoints.pop_back();
            node->caret = static_cast<int>(node->codePoints.size());
        }
        return FALSE;
    }
    if (start_pos < 0 || end_pos < start_pos || end_pos > static_cast<gint>(node->codePoints.size()))
        return FALSE;
    node->codePoints.erase(node->codePoints.begin() + start_pos, node->codePoints.begin() + end_pos);
    node->caret = start_pos;
    return TRUE;
}

gboolean atspi_editable_text_insert_text(AtspiEditableText *obj, gint position, const gchar *text, gint length, GError **) {
    std::function<void()> hook;
    {
        std::lock_guard<std::mutex> lock(env().mutex);
        hook = env().onBeforeInsert;
    }
    if (hook)
        hook();
    std::lock_guard<std::mutex> lock(env().mutex);
    auto *node = nodeOf(obj);
    if (!node || !text || length < 0)
        return FALSE;
    ++node->insertCalls;
    if (node->failInsert)
        return FALSE;
    if (node->silentNoOpInsert)
        return TRUE;
    if (position < 0 || position > static_cast<gint>(node->codePoints.size()))
        return FALSE;
    QString str = QString::fromUtf8(text, length);
    if (node->replaceSpaceWithNbsp)
        str.replace(QLatin1Char(' '), QChar(0x00A0));
    const auto inserted = toCodePoints(str);
    node->codePoints.insert(node->codePoints.begin() + position, inserted.begin(), inserted.end());
    if (!node->gtkCaretBeforeInsert)
        node->caret = position + static_cast<int>(inserted.size());
    return TRUE;
}

} // extern "C"

class TextTargetTest : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_tempDir;
    QByteArray m_origPath;
    QByteArray m_origSig;

    FakeNodeData *setupSingleEditor(const QString &initialText = {}, int caret = -1,
        const QString &winClass = "org.gnome.TextEditor", const QString &title = "Notes",
        qint64 pid = 4242, const QString &address = "0x1234",
        AtspiRole role = ATSPI_ROLE_TEXT, QSet<AtspiStateType> states = editableMultiLineStates()) {
        env().reset();
        env().setActiveWindow({
            {"address", address},
            {"pid", pid},
            {"class", winClass},
            {"initialClass", winClass},
            {"title", title},
        });
        std::lock_guard<std::mutex> lock(env().mutex);
        auto *desktop = env().makeNode({ATSPI_ROLE_DESKTOP_FRAME, 0, {}, {}, {}, false, false, {}, 0, 0,
            false, false, false, false, false, false, false, 0, 0, 0, {}});
        auto *app = env().makeNode({ATSPI_ROLE_APPLICATION, static_cast<guint>(pid), ":1.42",
            "/org/a11y/atspi/accessible/root", {}, false, false, {}, 0, 0,
            false, false, false, false, false, false, false, 0, 0, 0, {}});
        const auto cps = toCodePoints(initialText);
        const int pos = caret < 0 ? static_cast<int>(cps.size()) : caret;
        auto *field = env().makeNode({role, static_cast<guint>(pid), ":1.42",
            "/org/a11y/atspi/accessible/field1", std::move(states), true, true, cps, pos, 0,
            false, false, false, false, false, false, false, 0, 0, 0, {}});
        nodeOf(app)->children.push_back(field);
        nodeOf(desktop)->children.push_back(app);
        env().desktop = desktop;
        return nodeOf(field);
    }

    QString fieldText(const FakeNodeData *field) {
        std::lock_guard<std::mutex> lock(env().mutex);
        return fromCodePoints(field->codePoints, 0, static_cast<int>(field->codePoints.size()));
    }

    bool waitEdit(TextTarget &target, const QString &remove, const QString &append) {
        QSignalSpy spy(&target, &TextTarget::edited);
        target.edit(remove, append);
        if (!spy.wait(2000)) {
            QTest::qFail("Timed out waiting for edited()", __FILE__, __LINE__);
            return false;
        }
        QCoreApplication::processEvents();
        if (spy.count() != 1) {
            QTest::qFail("Expected edited() exactly once", __FILE__, __LINE__);
            return false;
        }
        return spy.takeFirst().at(0).toBool();
    }

    bool waitInsert(TextTarget &target, const QString &text) {
        QSignalSpy spy(&target, &TextTarget::finished);
        target.insert(text);
        if (!spy.wait(2000)) {
            QTest::qFail("Timed out waiting for finished()", __FILE__, __LINE__);
            return false;
        }
        QCoreApplication::processEvents();
        if (spy.count() != 1) {
            QTest::qFail("Expected finished() exactly once", __FILE__, __LINE__);
            return false;
        }
        return spy.takeFirst().at(0).toBool();
    }

private slots:
    void initTestCase() {
        QVERIFY(m_tempDir.isValid());
        m_origPath = qgetenv("PATH");
        m_origSig = qgetenv("HYPRLAND_INSTANCE_SIGNATURE");
        env().windowFile = m_tempDir.filePath("activewindow.json");
        env().rcFile = m_tempDir.filePath("hyprctl.rc");

        const QString scriptPath = m_tempDir.filePath("hyprctl");
        QFile script(scriptPath);
        QVERIFY(script.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const QByteArray body = QByteArrayLiteral("#!/bin/sh\n")
            + "cat \"" + env().windowFile.toUtf8() + "\"\n"
            + "rc=$(cat \"" + env().rcFile.toUtf8() + "\" 2>/dev/null || echo 1)\n"
            + "exit \"$rc\"\n";
        script.write(body);
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        script.close();

        qputenv("PATH", m_tempDir.path().toUtf8() + ':' + m_origPath);
        qputenv("HYPRLAND_INSTANCE_SIGNATURE", "fake-test-instance");
        // Pasting must never reach the clipboard of the desktop that runs the tests.
        qunsetenv("WAYLAND_DISPLAY");
        qputenv("XDG_RUNTIME_DIR", m_tempDir.path().toUtf8());
    }

    void cleanup() {
        env().reset();
        qputenv("HYPRLAND_INSTANCE_SIGNATURE", "fake-test-instance");
    }

    void cleanupTestCase() {
        env().reset();
        qputenv("PATH", m_origPath);
        if (m_origSig.isEmpty())
            qunsetenv("HYPRLAND_INSTANCE_SIGNATURE");
        else
            qputenv("HYPRLAND_INSTANCE_SIGNATURE", m_origSig);
    }

    void dedicatedInsertStillWorksAndRespectsGtkCaret() {
        auto *field = setupSingleEditor("Hello ", 6);
        field->gtkCaretBeforeInsert = true;

        TextTarget target;
        QVERIFY(waitInsert(target, "world!"));
        QCOMPARE(fieldText(field), QString("Hello world!"));
        QCOMPARE(field->caret, 12);

        // The text goes where the caret is when dictation ends, not where it was when it began.
        target.capture();
        QVERIFY(waitEdit(target, {}, {}));
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->caret = 5;
        }
        QVERIFY(waitInsert(target, ","));
        QCOMPARE(fieldText(field), QString("Hello, world!"));
    }

    void insertsWhenATitleMentionsATerminal() {
        auto *field = setupSingleEditor("", 0, "org.gnome.TextEditor", "Fix the footer in the terminal");
        TextTarget target;
        target.capture();
        QVERIFY(waitInsert(target, "Done."));
        QCOMPARE(fieldText(field), QString("Done."));
    }

    void inputMethodFindsOnlyOrdinaryFocusedFields() {
        const auto contexts = [](const QByteArray &kind, int focus) {
            return QString("Group [x11::0] has 0 InputContext(s)\nGroup [wayland:] has 2 InputContext(s)\n"
                "  IC [035bc0c0] program:com.t3tools.T3Code frontend:wayland_v2 cap:%1 focus:%2\n"
                "  IC [464730be] program:helium frontend:wayland_v2 cap:1072 focus:0\nInput Context without group\n")
                .arg(kind).arg(focus);
        };
        const QString app = "com.t3tools.T3Code";
        QVERIFY(InputMethod::hasFocusedField(app, contexts("80072", 1)));
        QVERIFY(!InputMethod::hasFocusedField(app, contexts("80072", 0)));
        QVERIFY(!InputMethod::hasFocusedField("helium", contexts("80072", 1)));
        QVERIFY(!InputMethod::hasFocusedField({}, contexts("80072", 1)));
        QVERIFY(!InputMethod::hasFocusedField(app, contexts("100000007a", 1)));
        QVERIFY(!InputMethod::hasFocusedField(app, contexts("100000072", 1)));
    }

    void continuousAppendUndoReplaceAndFifoOrdering() {
        auto *field = setupSingleEditor("Prefix: ", 8);

        TextTarget target;
        QSignalSpy spy(&target, &TextTarget::edited);
        target.capture();
        target.edit({}, "First.");
        target.edit({}, " Second.");
        target.edit(" Second.", " Third.");
        target.edit({}, " Fourth.");

        while (spy.count() < 4)
            QVERIFY(spy.wait());
        QCOMPARE(spy.count(), 4);
        for (int i = 0; i < 4; ++i)
            QVERIFY(spy.at(i).at(0).toBool());
        QCOMPARE(fieldText(field), QString("Prefix: First. Third. Fourth."));
        QCOMPARE(field->caret, 29);

        // Scratch last phrase.
        QVERIFY(waitEdit(target, " Fourth.", {}));
        QCOMPARE(fieldText(field), QString("Prefix: First. Third."));

        // Scratch everything dictated since start.
        QVERIFY(waitEdit(target, "First. Third.", {}));
        QCOMPARE(fieldText(field), QString("Prefix: "));
        QCOMPARE(field->caret, 8);

        // Cannot erase text that existed before capture().
        QVERIFY(!waitEdit(target, "Prefix: ", {}));
        QCOMPARE(fieldText(field), QString("Prefix: "));
        QCOMPARE(field->deleteCalls, 3); // no extra delete call for refused removal
    }

    void unicodeCodePointsAndNbspReadBack() {
        // Mix ASCII, BMP accents, supplementary emoji (surrogate pairs in UTF-16), and ZWJ family emoji.
        auto *field = setupSingleEditor("Nota: 🌎 ", -1);
        field->replaceSpaceWithNbsp = true;
        field->gtkCaretBeforeInsert = true;
        QCOMPARE(field->caret, 8); // N o t a : ' ' U+1F30E ' ' => 8 code points (UTF-16 size is 9)

        TextTarget target;
        target.capture();
        const QString phrase1 = QStringLiteral("Olá 👍");
        const QString phrase2 = QStringLiteral(" ação 👨‍👩‍👧‍👦!");
        QVERIFY(waitEdit(target, {}, phrase1));
        // "Olá 👍" = 5 code points => caret = 8 + 5 = 13
        QCOMPARE(field->caret, 13);

        QVERIFY(waitEdit(target, {}, phrase2));
        // " ação 👨‍👩‍👧‍👦!" = 1 + 4 + 1 + 7 + 1 = 14 code points => caret = 27
        QCOMPARE(field->caret, 27);

        // Read-back matches even though field turned ' ' into U+00A0.
        QVERIFY(waitEdit(target, phrase2, {}));
        QCOMPARE(field->caret, 13);
        QCOMPARE(fieldText(field), QStringLiteral("Nota: 🌎 Olá\u00A0👍"));

        QVERIFY(waitEdit(target, phrase1, QStringLiteral("pronto 🎉")));
        QCOMPARE(field->caret, 16);
        QCOMPARE(fieldText(field), QStringLiteral("Nota: 🌎 pronto\u00A0🎉"));

        // Embedded NUL is rejected safely without mutating.
        const QString withNul = QString::fromLatin1("bad\0text", 8);
        QVERIFY(!waitEdit(target, {}, withNul));
        QCOMPARE(fieldText(field), QStringLiteral("Nota: 🌎 pronto\u00A0🎉"));
    }

    void refusesRemovalWhenTextCaretOrSelectionChanged() {
        auto *field = setupSingleEditor("Start. ", -1);

        TextTarget target;
        target.capture();
        QVERIFY(waitEdit(target, {}, "One."));
        QVERIFY(waitEdit(target, {}, " Two."));
        QCOMPARE(fieldText(field), QString("Start. One. Two."));

        // 1. User selects text: both remove and append are refused.
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->selections = 1;
        }
        QVERIFY(!waitEdit(target, " Two.", {}));
        QVERIFY(!waitEdit(target, {}, " Three."));
        QCOMPARE(field->deleteCalls, 0);
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->selections = 0;
        }

        // 2. User edits in-place with same length and same caret: read-back catches it and refuses.
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->codePoints = toCodePoints("Start. One. Six.");
            field->caret = 16;
        }
        QVERIFY(!waitEdit(target, " Two.", {}));
        QCOMPARE(field->deleteCalls, 0);
        QCOMPARE(fieldText(field), QString("Start. One. Six."));

        // Restore text, then move caret back by 1 char: caret check refuses.
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->codePoints = toCodePoints("Start. One. Two.");
            field->caret = 15;
        }
        QVERIFY(!waitEdit(target, " Two.", {}));
        QCOMPARE(field->deleteCalls, 0);

        // 3. User manually types extra text; removal of old phrase fails, but new append works
        // and only newly appended text is owned and erasable.
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->codePoints = toCodePoints("Start. One. Two.\n");
            field->caret = 17;
        }
        QVERIFY(!waitEdit(target, " Two.", {}));
        QVERIFY(waitEdit(target, {}, "Fresh."));
        QCOMPARE(fieldText(field), QString("Start. One. Two.\nFresh."));
        // Cannot erase spanning before the manual edit.
        QVERIFY(!waitEdit(target, "One. Two.Fresh.", {}));
        QVERIFY(!waitEdit(target, " Two.\nFresh.", {}));
        // Can erase only the newly owned phrase.
        QVERIFY(waitEdit(target, "Fresh.", {}));
        QCOMPARE(fieldText(field), QString("Start. One. Two.\n"));
    }

    void refusesProtectedTerminalsMaskedAndNonEditableTargets() {
        TextTarget target;

        // Protected app (1Password).
        auto *f = setupSingleEditor("", 0, "1password", "Vault");
        target.capture();
        QVERIFY(!waitEdit(target, {}, "secret"));
        QCOMPARE(f->insertCalls, 0);

        // Password title.
        f = setupSingleEditor("", 0, "org.gnome.TextEditor", "Enter Password");
        target.capture();
        QVERIFY(!waitEdit(target, {}, "secret"));
        QCOMPARE(f->insertCalls, 0);

        // Terminal window.
        f = setupSingleEditor("", 0, "com.mitchellh.ghostty", "bash");
        target.capture();
        QVERIFY(!waitEdit(target, {}, "rm -rf"));
        QCOMPARE(f->insertCalls, 0);

        // Own PID.
        f = setupSingleEditor("", 0, "org.gnome.TextEditor", "Self", QCoreApplication::applicationPid());
        target.capture();
        QVERIFY(!waitEdit(target, {}, "self"));
        QCOMPARE(f->insertCalls, 0);

        // AT-SPI password role.
        f = setupSingleEditor("", 0, "org.gnome.TextEditor", "Notes", 4242, "0x1234", ATSPI_ROLE_PASSWORD_TEXT);
        target.capture();
        QVERIFY(!waitEdit(target, {}, "pw"));
        QCOMPARE(f->insertCalls, 0);

        // AT-SPI terminal role.
        f = setupSingleEditor("", 0, "org.gnome.TextEditor", "Notes", 4242, "0x1234", ATSPI_ROLE_TERMINAL);
        target.capture();
        QVERIFY(!waitEdit(target, {}, "cmd"));
        QCOMPARE(f->insertCalls, 0);

        // Single-line entry (masked-field protection).
        auto singleLine = editableMultiLineStates();
        singleLine.remove(ATSPI_STATE_MULTI_LINE);
        singleLine.insert(ATSPI_STATE_SINGLE_LINE);
        f = setupSingleEditor("", 0, "org.gnome.TextEditor", "Notes", 4242, "0x1234", ATSPI_ROLE_ENTRY, singleLine);
        target.capture();
        QVERIFY(!waitEdit(target, {}, "pin"));
        QCOMPARE(f->insertCalls, 0);

        // Read-only view.
        auto readOnly = editableMultiLineStates();
        readOnly.insert(ATSPI_STATE_READ_ONLY);
        f = setupSingleEditor("", 0, "org.gnome.TextEditor", "Notes", 4242, "0x1234", ATSPI_ROLE_TEXT, readOnly);
        target.capture();
        QVERIFY(!waitEdit(target, {}, "ro"));
        QCOMPARE(f->insertCalls, 0);

        // Non-editable view.
        auto nonEditable = editableMultiLineStates();
        nonEditable.remove(ATSPI_STATE_EDITABLE);
        f = setupSingleEditor("", 0, "org.gnome.TextEditor", "Notes", 4242, "0x1234", ATSPI_ROLE_TEXT, nonEditable);
        target.capture();
        QVERIFY(!waitEdit(target, {}, "ne"));
        QCOMPARE(f->insertCalls, 0);

        // Missing HYPRLAND_INSTANCE_SIGNATURE (unknown focus).
        f = setupSingleEditor("", 0);
        qunsetenv("HYPRLAND_INSTANCE_SIGNATURE");
        target.capture();
        QVERIFY(!waitEdit(target, {}, "unknown"));
        QCOMPARE(f->insertCalls, 0);
    }

    void refusesSwitchingWindowOrFieldWithinSameApp() {
        env().reset();
        env().setActiveWindow({
            {"address", "0x1111"},
            {"pid", 4242},
            {"class", "org.gnome.TextEditor"},
            {"initialClass", "org.gnome.TextEditor"},
            {"title", "Doc"},
        });
        FakeNodeData *field1 = nullptr;
        FakeNodeData *field2 = nullptr;
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            auto *desktop = env().makeNode({ATSPI_ROLE_DESKTOP_FRAME, 0, {}, {}, {}, false, false, {}, 0, 0,
                false, false, false, false, false, false, false, 0, 0, 0, {}});
            auto *app = env().makeNode({ATSPI_ROLE_APPLICATION, 4242, ":1.42",
                "/org/a11y/atspi/accessible/root", {}, false, false, {}, 0, 0,
                false, false, false, false, false, false, false, 0, 0, 0, {}});
            auto *f1 = env().makeNode({ATSPI_ROLE_TEXT, 4242, ":1.42",
                "/org/a11y/atspi/accessible/field1", editableMultiLineStates(), true, true, {}, 0, 0,
                false, false, false, false, false, false, false, 0, 0, 0, {}});
            auto unfocused = editableMultiLineStates();
            unfocused.remove(ATSPI_STATE_FOCUSED);
            auto *f2 = env().makeNode({ATSPI_ROLE_TEXT, 4242, ":1.42",
                "/org/a11y/atspi/accessible/field2", unfocused, true, true, {}, 0, 0,
                false, false, false, false, false, false, false, 0, 0, 0, {}});
            nodeOf(app)->children.push_back(f1);
            nodeOf(app)->children.push_back(f2);
            nodeOf(desktop)->children.push_back(app);
            env().desktop = desktop;
            field1 = nodeOf(f1);
            field2 = nodeOf(f2);
        }

        TextTarget target;
        target.capture();
        QVERIFY(waitEdit(target, {}, "In field 1."));
        QCOMPARE(fieldText(field1), QString("In field 1."));

        // Switch focus to field2 in the same app: must NOT write to field2.
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field1->states.remove(ATSPI_STATE_FOCUSED);
            field2->states.insert(ATSPI_STATE_FOCUSED);
        }
        QVERIFY(!waitEdit(target, {}, " Wrong field."));
        QCOMPARE(fieldText(field2), QString(""));
        QCOMPARE(field2->insertCalls, 0);

        // Switch focus back to field1, then change active window address: must NOT write.
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field2->states.remove(ATSPI_STATE_FOCUSED);
            field1->states.insert(ATSPI_STATE_FOCUSED);
        }
        env().setActiveWindow({
            {"address", "0x2222"},
            {"pid", 4242},
            {"class", "org.gnome.TextEditor"},
            {"initialClass", "org.gnome.TextEditor"},
            {"title", "Other Window"},
        });
        QVERIFY(!waitEdit(target, {}, " Wrong window."));
        QCOMPARE(fieldText(field1), QString("In field 1."));
    }

    void partialFailureOnReplaceUpdatesOwnedStateSafely() {
        auto *field = setupSingleEditor("", 0);

        TextTarget target;
        target.capture();
        QVERIFY(waitEdit(target, {}, "First."));
        QVERIFY(waitEdit(target, {}, " Second."));

        // Delete succeeds, then insert fails: edited(false), " Second." is gone from both field and ownership,
        // while "First." remains owned and erasable.
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->failInsert = true;
        }
        QVERIFY(!waitEdit(target, " Second.", " Replacement."));
        QCOMPARE(fieldText(field), QString("First."));
        QCOMPARE(field->caret, 6);

        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->failInsert = false;
        }
        // Re-removing " Second." must fail cleanly (no longer owned/present).
        QVERIFY(!waitEdit(target, " Second.", {}));
        // Removing "First." still works cleanly.
        QVERIFY(waitEdit(target, "First.", {}));
        QCOMPARE(fieldText(field), QString(""));
        QCOMPARE(field->caret, 0);

        // Silent no-op insert is detected and reported as false.
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->silentNoOpInsert = true;
        }
        QVERIFY(!waitEdit(target, {}, "Ignored"));
        QCOMPARE(fieldText(field), QString(""));
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->silentNoOpInsert = false;
        }

        // Focus lost between delete and insert during replace: insert is skipped, removal is tracked.
        QVERIFY(waitEdit(target, {}, "Alpha."));
        QVERIFY(waitEdit(target, {}, " Beta."));
        const int insertsBefore = field->insertCalls;
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            env().onBeforeDelete = [&] {
                env().setActiveWindow({
                    {"address", "0x9999"},
                    {"pid", 9999},
                    {"class", "org.gnome.TextEditor"},
                    {"initialClass", "org.gnome.TextEditor"},
                    {"title", "Other"},
                });
            };
        }
        QVERIFY(!waitEdit(target, " Beta.", " Gamma."));
        QCOMPARE(field->insertCalls, insertsBefore);
        QCOMPARE(fieldText(field), QString("Alpha."));
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            env().onBeforeDelete = {};
        }
        env().setActiveWindow({
            {"address", "0x1234"},
            {"pid", 4242},
            {"class", "org.gnome.TextEditor"},
            {"initialClass", "org.gnome.TextEditor"},
            {"title", "Notes"},
        });
        QVERIFY(!waitEdit(target, " Beta.", {}));
        QVERIFY(waitEdit(target, "Alpha.", {}));
        QCOMPARE(fieldText(field), QString(""));

        // Failed delete that partially corrupted text resets tracking and never inserts.
        QVERIFY(waitEdit(target, {}, "Hello"));
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->failDelete = true;
            field->partialCorruptOnFailDelete = true;
        }
        const int insertsBeforeCorrupt = field->insertCalls;
        QVERIFY(!waitEdit(target, "Hello", "World"));
        QCOMPARE(field->insertCalls, insertsBeforeCorrupt);
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->failDelete = false;
            field->partialCorruptOnFailDelete = false;
        }
        QVERIFY(!waitEdit(target, "Hell", {}));

        // GTK caret quirk when set_caret_offset fails reports false and resets tracking.
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->gtkCaretBeforeInsert = true;
            field->failSetCaret = true;
        }
        QVERIFY(!waitEdit(target, {}, "Stuck"));
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            field->gtkCaretBeforeInsert = false;
            field->failSetCaret = false;
        }
        QVERIFY(!waitEdit(target, "Stuck", {}));
    }

    void cancelSuppressesSignalAndStopsQueuedWork() {
        auto *field = setupSingleEditor("", 0);

        TextTarget target;
        target.capture();
        QVERIFY(waitEdit(target, {}, "Keep."));

        QSemaphore entered(0);
        QSemaphore release(0);
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            env().onFindDesktop = [&] {
                entered.release();
                release.acquire();
            };
        }

        QSignalSpy spy(&target, &TextTarget::edited);
        target.edit({}, " Dropped1.");
        target.edit({}, " Dropped2.");
        QVERIFY(entered.tryAcquire(1, 2000));
        target.cancel();
        release.release(2);

        // Queue a post-cancel edit on the same 1-thread pool: by the time it finishes,
        // both canceled tasks have drained and must have emitted zero signals.
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            env().onFindDesktop = {};
        }
        target.edit({}, "No session");
        QVERIFY(spy.wait(2000));
        QCoreApplication::processEvents();
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toBool(), false);
        QCOMPARE(fieldText(field), QString("Keep."));
        QCOMPARE(field->insertCalls, 1);

        // Re-entrant cancel inside edited() suppresses a second queued edit.
        target.capture();
        QVERIFY(waitEdit(target, {}, {}));
        QSemaphore gate(0);
        int desktopCalls = 0;
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            env().onFindDesktop = [&] {
                if (++desktopCalls == 2)
                    gate.acquire();
            };
        }
        int delivered = 0;
        QMetaObject::Connection conn;
        conn = connect(&target, &TextTarget::edited, this, [&](bool ok) {
            ++delivered;
            if (ok && delivered == 1) {
                target.cancel();
                gate.release();
            }
        });
        QSignalSpy reentrantSpy(&target, &TextTarget::edited);
        target.edit({}, " One.");
        target.edit({}, " Two.");
        QVERIFY(reentrantSpy.wait(2000));
        QObject::disconnect(conn);
        {
            std::lock_guard<std::mutex> lock(env().mutex);
            env().onFindDesktop = {};
        }
        // Drain pool with a post-cancel edit so any stray signal from " Two." would surface.
        QVERIFY(!waitEdit(target, {}, "After cancel"));
        QCOMPARE(delivered, 1);
        QCOMPARE(reentrantSpy.count(), 2);
        QCOMPARE(reentrantSpy.at(0).at(0).toBool(), true);
        QCOMPARE(reentrantSpy.at(1).at(0).toBool(), false);
        QCOMPARE(fieldText(field), QString("Keep. One."));
    }
};

QTEST_GUILESS_MAIN(TextTargetTest)
#include "texttarget_test.moc"
