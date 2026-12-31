#include <atspi/atspi.h>
#include "helperprocess.h"
#include "webfield.h"
#include "windowdriver.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <functional>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

struct ScopedEnv {
    struct Saved {
        QByteArray key;
        bool hadValue = false;
        QByteArray value;
    };
    QList<Saved> saved;

    void set(const char *key, const QByteArray &value) {
        remember(key);
        qputenv(key, value);
    }

    void unset(const char *key) {
        remember(key);
        qunsetenv(key);
    }

    void remember(const char *key) {
        const QByteArray k(key);
        for (const auto &s : saved) {
            if (s.key == k)
                return;
        }
        const bool exists = qEnvironmentVariableIsSet(key);
        saved.append({k, exists, exists ? qgetenv(key) : QByteArray{}});
    }

    ~ScopedEnv() {
        for (int i = saved.size() - 1; i >= 0; --i) {
            if (saved[i].hadValue)
                qputenv(saved[i].key.constData(), saved[i].value);
            else
                qunsetenv(saved[i].key.constData());
        }
    }
};

struct FakeNode {
    AtspiRole role = ATSPI_ROLE_FRAME;
    QString roleName;
    QString name;
    QString description;
    QString accessibleId;
    QString toolkit;
    guint pid = 0;
    QByteArray busName = ":1.99";
    QByteArray path;
    QSet<AtspiStateType> states;
    QHash<QString, QString> attributes;
    std::vector<AtspiAccessible *> labelledBy;
    bool hasText = false;
    bool hasEditable = false;
    bool hasComponent = false;
    bool clearPlaceholderOnInsert = false;
    bool keepTrailingNewlineOnInsert = false;
    bool failGrabFocus = false;
    bool refusesInsert = false;
    int framesUntilInsert = 0;
    QString text;
    QString pending;
    int caret = 0;
    int selections = 0;
    std::vector<AtspiAccessible *> children;
    std::function<void()> onGrabFocus;
    std::function<void()> onSecondInspect;
    int inspectCount = 0;
};

struct FakeAtspiAccessible {
    AtspiAccessible base;
    FakeNode *data;
};

struct FakeAtspiStateSet {
    AtspiStateSet base;
    QSet<AtspiStateType> *states;
};

struct FakeAtspiApp {
    AtspiApplication base;
};

struct FakeAtspiRelation {
    AtspiRelation base;
    AtspiRelationType type;
    std::vector<AtspiAccessible *> *targets;
};

GType fakeObjType() {
    static GType t = 0;
    if (!t) {
        static const GTypeInfo info = {
            sizeof(AtspiObjectClass), nullptr, nullptr, nullptr, nullptr, nullptr,
            sizeof(FakeAtspiAccessible), 0, nullptr, nullptr
        };
        t = g_type_register_static(G_TYPE_OBJECT, "DriverTestFakeAtspiObj", &info, GTypeFlags(0));
    }
    return t;
}

GType fakeStateSetType() {
    static GType t = 0;
    if (!t) {
        static const GTypeInfo info = {
            sizeof(AtspiStateSetClass), nullptr, nullptr, nullptr, nullptr, nullptr,
            sizeof(FakeAtspiStateSet), 0, nullptr, nullptr
        };
        t = g_type_register_static(G_TYPE_OBJECT, "DriverTestFakeStateSet", &info, GTypeFlags(0));
    }
    return t;
}

GType fakeAppType() {
    static GType t = 0;
    if (!t) {
        static const GTypeInfo info = {
            sizeof(AtspiApplicationClass), nullptr, nullptr, nullptr, nullptr, nullptr,
            sizeof(FakeAtspiApp), 0, nullptr, nullptr
        };
        t = g_type_register_static(G_TYPE_OBJECT, "DriverTestFakeApp", &info, GTypeFlags(0));
    }
    return t;
}

GType fakeRelationType() {
    static GType t = 0;
    if (!t) {
        static const GTypeInfo info = {
            sizeof(AtspiRelationClass), nullptr, nullptr, nullptr, nullptr, nullptr,
            sizeof(FakeAtspiRelation), 0, nullptr, nullptr
        };
        t = g_type_register_static(G_TYPE_OBJECT, "DriverTestFakeRelation", &info, GTypeFlags(0));
    }
    return t;
}

void finalizeStateSet(gpointer data, GObject *) {
    delete static_cast<QSet<AtspiStateType> *>(data);
}

void finalizeRelationTargets(gpointer data, GObject *) {
    delete static_cast<std::vector<AtspiAccessible *> *>(data);
}

struct Harness {
    bool initialized = true;
    AtspiAccessible *desktop = nullptr;
    int scrolled = 0;
    int scrollable = 0;
    std::vector<std::unique_ptr<FakeNode>> nodes;
    std::vector<AtspiAccessible *> objs;
    std::vector<AtspiApplication *> apps;

    void clear() {
        for (auto *o : objs)
            g_object_unref(o);
        objs.clear();
        for (auto *a : apps) {
            g_free(a->bus_name);
            a->bus_name = nullptr;
            g_object_unref(a);
        }
        apps.clear();
        nodes.clear();
        desktop = nullptr;
        scrolled = scrollable = 0;
    }

    AtspiAccessible *make(FakeNode spec) {
        auto data = std::make_unique<FakeNode>(std::move(spec));
        auto *obj = reinterpret_cast<FakeAtspiAccessible *>(g_object_new(fakeObjType(), nullptr));
        obj->data = data.get();
        auto *aobj = ATSPI_OBJECT(obj);
        aobj->path = g_strdup(data->path.constData());
        auto *app = reinterpret_cast<FakeAtspiApp *>(g_object_new(fakeAppType(), nullptr));
        app->base.bus_name = g_strdup(data->busName.constData());
        aobj->app = reinterpret_cast<AtspiApplication *>(app);
        apps.push_back(aobj->app);
        objs.push_back(reinterpret_cast<AtspiAccessible *>(obj));
        nodes.push_back(std::move(data));
        return reinterpret_cast<AtspiAccessible *>(obj);
    }
};

Harness &harness() {
    static Harness h;
    return h;
}

FakeNode *nodeOf(void *ptr) {
    return ptr ? reinterpret_cast<FakeAtspiAccessible *>(ptr)->data : nullptr;
}

gchar *dupStr(const QString &s) {
    const auto b = s.toUtf8();
    return g_strndup(b.constData(), static_cast<gsize>(b.size()));
}

} // namespace

extern "C" {

GType atspi_object_get_type(void) { return fakeObjType(); }
gboolean atspi_is_initialized(void) { return harness().initialized ? TRUE : FALSE; }
int atspi_init(void) { harness().initialized = true; return 0; }
void atspi_set_timeout(gint, gint) {}
void atspi_accessible_clear_cache_single(AtspiAccessible *) {}

AtspiAccessible *atspi_get_desktop(gint idx) {
    if (idx != 0 || !harness().desktop)
        return nullptr;
    g_object_ref(harness().desktop);
    return harness().desktop;
}

gint atspi_accessible_get_child_count(AtspiAccessible *obj, GError **) {
    auto *n = nodeOf(obj);
    return n ? static_cast<gint>(n->children.size()) : 0;
}

AtspiAccessible *atspi_accessible_get_child_at_index(AtspiAccessible *obj, gint idx, GError **) {
    auto *n = nodeOf(obj);
    if (!n || idx < 0 || static_cast<size_t>(idx) >= n->children.size())
        return nullptr;
    auto *c = n->children[static_cast<size_t>(idx)];
    if (c)
        g_object_ref(c);
    return c;
}

AtspiAccessible *atspi_accessible_get_parent(AtspiAccessible *, GError **) { return nullptr; }
gint atspi_accessible_get_index_in_parent(AtspiAccessible *, GError **) { return -1; }

guint atspi_accessible_get_process_id(AtspiAccessible *obj, GError **) {
    auto *n = nodeOf(obj);
    return n ? n->pid : 0;
}

gchar *atspi_accessible_get_toolkit_name(AtspiAccessible *obj, GError **) {
    auto *n = nodeOf(obj);
    return dupStr(n ? n->toolkit : QString{});
}

AtspiRole atspi_accessible_get_role(AtspiAccessible *obj, GError **) {
    auto *n = nodeOf(obj);
    if (!n)
        return ATSPI_ROLE_INVALID;
    ++n->inspectCount;
    if (n->inspectCount == 2 && n->onSecondInspect)
        n->onSecondInspect();
    return n->role;
}

gchar *atspi_accessible_get_role_name(AtspiAccessible *obj, GError **) {
    auto *n = nodeOf(obj);
    return dupStr(n ? n->roleName : QString{});
}

gchar *atspi_accessible_get_name(AtspiAccessible *obj, GError **) {
    auto *n = nodeOf(obj);
    return dupStr(n ? n->name : QString{});
}

gchar *atspi_accessible_get_description(AtspiAccessible *obj, GError **) {
    auto *n = nodeOf(obj);
    return dupStr(n ? n->description : QString{});
}

gchar *atspi_accessible_get_accessible_id(AtspiAccessible *obj, GError **) {
    auto *n = nodeOf(obj);
    return dupStr(n ? n->accessibleId : QString{});
}

AtspiStateSet *atspi_accessible_get_state_set(AtspiAccessible *obj) {
    auto *n = nodeOf(obj);
    if (!n)
        return nullptr;
    auto *s = reinterpret_cast<FakeAtspiStateSet *>(g_object_new(fakeStateSetType(), nullptr));
    s->states = new QSet<AtspiStateType>(n->states);
    g_object_weak_ref(G_OBJECT(s), finalizeStateSet, s->states);
    return reinterpret_cast<AtspiStateSet *>(s);
}

gboolean atspi_state_set_contains(AtspiStateSet *set, AtspiStateType st) {
    if (!set)
        return FALSE;
    auto *s = reinterpret_cast<FakeAtspiStateSet *>(set);
    return (s->states && s->states->contains(st)) ? TRUE : FALSE;
}

gboolean atspi_accessible_is_editable_text(AtspiAccessible *obj) {
    auto *n = nodeOf(obj);
    return (n && n->hasEditable) ? TRUE : FALSE;
}

gboolean atspi_accessible_is_text(AtspiAccessible *obj) {
    auto *n = nodeOf(obj);
    return (n && n->hasText) ? TRUE : FALSE;
}

gboolean atspi_accessible_is_action(AtspiAccessible *) { return FALSE; }
gboolean atspi_accessible_is_value(AtspiAccessible *) { return FALSE; }

gboolean atspi_accessible_is_component(AtspiAccessible *obj) {
    auto *n = nodeOf(obj);
    return (n && n->hasComponent) ? TRUE : FALSE;
}

GHashTable *atspi_accessible_get_attributes(AtspiAccessible *obj, GError **) {
    auto *n = nodeOf(obj);
    if (!n || n->attributes.isEmpty())
        return nullptr;
    GHashTable *tbl = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    for (auto it = n->attributes.cbegin(); it != n->attributes.cend(); ++it)
        g_hash_table_insert(tbl, dupStr(it.key()), dupStr(it.value()));
    return tbl;
}

GArray *atspi_accessible_get_relation_set(AtspiAccessible *obj, GError **) {
    auto *n = nodeOf(obj);
    if (!n || n->labelledBy.empty())
        return nullptr;
    GArray *arr = g_array_new(FALSE, FALSE, sizeof(AtspiRelation *));
    auto *rel = reinterpret_cast<FakeAtspiRelation *>(g_object_new(fakeRelationType(), nullptr));
    rel->type = ATSPI_RELATION_LABELLED_BY;
    rel->targets = new std::vector<AtspiAccessible *>(n->labelledBy);
    g_object_weak_ref(G_OBJECT(rel), finalizeRelationTargets, rel->targets);
    auto *baseRel = reinterpret_cast<AtspiRelation *>(rel);
    g_array_append_val(arr, baseRel);
    return arr;
}

AtspiRelationType atspi_relation_get_relation_type(AtspiRelation *obj) {
    return obj ? reinterpret_cast<FakeAtspiRelation *>(obj)->type : ATSPI_RELATION_NULL;
}

gint atspi_relation_get_n_targets(AtspiRelation *obj) {
    auto *r = reinterpret_cast<FakeAtspiRelation *>(obj);
    return (r && r->targets) ? static_cast<gint>(r->targets->size()) : 0;
}

AtspiAccessible *atspi_relation_get_target(AtspiRelation *obj, gint i) {
    auto *r = reinterpret_cast<FakeAtspiRelation *>(obj);
    if (!r || !r->targets || i < 0 || static_cast<size_t>(i) >= r->targets->size())
        return nullptr;
    auto *t = (*r->targets)[static_cast<size_t>(i)];
    if (t)
        g_object_ref(t);
    return t;
}

AtspiText *atspi_accessible_get_text_iface(AtspiAccessible *obj) {
    auto *n = nodeOf(obj);
    if (!n || !n->hasText)
        return nullptr;
    g_object_ref(obj);
    return reinterpret_cast<AtspiText *>(obj);
}

AtspiEditableText *atspi_accessible_get_editable_text_iface(AtspiAccessible *obj) {
    auto *n = nodeOf(obj);
    if (!n || !n->hasEditable)
        return nullptr;
    g_object_ref(obj);
    return reinterpret_cast<AtspiEditableText *>(obj);
}

AtspiComponent *atspi_accessible_get_component_iface(AtspiAccessible *obj) {
    auto *n = nodeOf(obj);
    if (!n || !n->hasComponent)
        return nullptr;
    g_object_ref(obj);
    return reinterpret_cast<AtspiComponent *>(obj);
}

AtspiAction *atspi_accessible_get_action_iface(AtspiAccessible *) { return nullptr; }
AtspiValue *atspi_accessible_get_value_iface(AtspiAccessible *) { return nullptr; }
AtspiSelection *atspi_accessible_get_selection_iface(AtspiAccessible *) { return nullptr; }
gint atspi_action_get_n_actions(AtspiAction *, GError **) { return 0; }
gchar *atspi_action_get_action_name(AtspiAction *, gint, GError **) { return nullptr; }
gboolean atspi_action_do_action(AtspiAction *, gint, GError **) { return FALSE; }
gdouble atspi_value_get_minimum_value(AtspiValue *, GError **) { return 0.0; }
gdouble atspi_value_get_maximum_value(AtspiValue *, GError **) { return 0.0; }
gdouble atspi_value_get_current_value(AtspiValue *, GError **) { return 0.0; }
gdouble atspi_value_get_minimum_increment(AtspiValue *, GError **) { return 0.0; }
gboolean atspi_value_set_current_value(AtspiValue *, gdouble, GError **) { return FALSE; }
gboolean atspi_selection_select_child(AtspiSelection *, gint, GError **) { return FALSE; }
gboolean atspi_component_scroll_to(AtspiComponent *, AtspiScrollType, GError **) { return FALSE; }

gboolean atspi_component_scroll_to_point(AtspiComponent *, AtspiCoordType, gint, gint y, GError **) {
    harness().scrolled = std::clamp(10 - y, 0, harness().scrollable);
    return TRUE;
}

AtspiHypertext *atspi_accessible_get_hypertext_iface(AtspiAccessible *obj) {
    g_object_ref(obj);
    return reinterpret_cast<AtspiHypertext *>(obj);
}

AtspiHyperlink *atspi_hypertext_get_link(AtspiHypertext *obj, gint index, GError **) {
    return reinterpret_cast<AtspiHyperlink *>(atspi_accessible_get_child_at_index(reinterpret_cast<AtspiAccessible *>(obj), index, nullptr));
}

AtspiAccessible *atspi_hyperlink_get_object(AtspiHyperlink *obj, gint, GError **) {
    g_object_ref(obj);
    return reinterpret_cast<AtspiAccessible *>(obj);
}

gboolean atspi_component_grab_focus(AtspiComponent *obj, GError **) {
    auto *n = nodeOf(obj);
    if (!n || n->failGrabFocus)
        return FALSE;
    n->states.insert(ATSPI_STATE_FOCUSED);
    if (n->onGrabFocus)
        n->onGrabFocus();
    return TRUE;
}

AtspiRect *atspi_component_get_extents(AtspiComponent *, AtspiCoordType, GError **) {
    auto *r = g_new0(AtspiRect, 1);
    r->x = 10;
    r->y = 10 - harness().scrolled;
    r->width = 200;
    r->height = 40;
    return r;
}

gint atspi_text_get_character_count(AtspiText *obj, GError **) {
    auto *n = nodeOf(obj);
    if (n && !n->pending.isEmpty() && --n->framesUntilInsert < 0) {
        n->text.insert(n->caret, n->pending);
        n->caret += n->pending.size();
        n->pending.clear();
    }
    return n ? n->text.size() : -1;
}

gint atspi_text_get_caret_offset(AtspiText *obj, GError **) {
    auto *n = nodeOf(obj);
    return n ? n->caret : -1;
}

gint atspi_text_get_n_selections(AtspiText *obj, GError **) {
    auto *n = nodeOf(obj);
    return n ? n->selections : -1;
}

gchar *atspi_text_get_text(AtspiText *obj, gint start, gint end, GError **) {
    auto *n = nodeOf(obj);
    if (!n || start < 0 || end < start || end > n->text.size())
        return nullptr;
    return dupStr(n->text.mid(start, end - start));
}

gboolean atspi_text_set_caret_offset(AtspiText *obj, gint off, GError **) {
    auto *n = nodeOf(obj);
    if (!n || off < 0 || off > n->text.size())
        return FALSE;
    n->caret = off;
    return TRUE;
}

gboolean atspi_editable_text_set_text_contents(AtspiEditableText *obj, const gchar *str, GError **) {
    auto *n = nodeOf(obj);
    if (!n || !str)
        return FALSE;
    n->text = QString::fromUtf8(str);
    n->caret = n->text.size();
    return TRUE;
}

gboolean atspi_editable_text_insert_text(AtspiEditableText *obj, gint pos, const gchar *str, gint len, GError **) {
    auto *n = nodeOf(obj);
    if (!n || !str)
        return FALSE;
    const auto added = QString::fromUtf8(str, len);
    if (n->refusesInsert)
        return FALSE;
    if (n->framesUntilInsert > 0) {
        n->pending = added;
        return TRUE;
    }
    if (n->clearPlaceholderOnInsert) {
        n->text = added;
        n->caret = n->text.size();
    } else if (n->keepTrailingNewlineOnInsert) {
        n->text = added + QLatin1Char('\n');
        n->caret = added.size();
    } else {
        if (pos < 0 || pos > n->text.size())
            return FALSE;
        n->text.insert(pos, added);
        n->caret = pos + added.size();
    }
    return TRUE;
}

} // extern "C"

class AtspiDriverTest : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    QProcess m_sleeper;
    qint64 m_pid = 0;
    ScopedEnv m_env;

    QJsonObject windowObj(const QString &title = QStringLiteral("Web Chat"),
                          const QString &address = QStringLiteral("0x55a605f68c30"),
                          const QString &stableId = QStringLiteral("18000042")) const {
        return {
            {"address", address},
            {"pid", m_pid},
            {"class", QStringLiteral("example.web")},
            {"initialClass", QStringLiteral("example.web")},
            {"title", title},
            {"mapped", true},
            {"hidden", false},
            {"xwayland", false},
            {"acceptsInput", true},
            {"stableId", stableId},
            {"at", QJsonArray{0, 0}},
            {"size", QJsonArray{800, 600}},
        };
    }

    void writeHyprState(const QJsonObject &active, const QJsonArray &clients) {
        {
            QFile f(m_dir.filePath(QStringLiteral("active.json")));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(QJsonDocument(active).toJson(QJsonDocument::Compact));
        }
        {
            QFile f(m_dir.filePath(QStringLiteral("clients.json")));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(QJsonDocument(clients).toJson(QJsonDocument::Compact));
        }
    }

    FakeNode baseEditor(const QByteArray &path, const QString &placeholder, const QString &text, bool focused) const {
        FakeNode n;
        n.role = ATSPI_ROLE_ENTRY;
        n.roleName = QStringLiteral("entry");
        n.pid = static_cast<guint>(m_pid);
        n.path = path;
        n.hasText = true;
        n.hasEditable = true;
        n.hasComponent = true;
        n.states = {
            ATSPI_STATE_EDITABLE,
            ATSPI_STATE_MULTI_LINE,
            ATSPI_STATE_ENABLED,
            ATSPI_STATE_SENSITIVE,
            ATSPI_STATE_VISIBLE,
            ATSPI_STATE_SHOWING,
            ATSPI_STATE_FOCUSABLE,
        };
        if (focused)
            n.states.insert(ATSPI_STATE_FOCUSED);
        if (!placeholder.isEmpty())
            n.attributes.insert(QStringLiteral("placeholder-text"), placeholder);
        n.text = text;
        return n;
    }

    void setupTree(std::vector<AtspiAccessible *> children,
                   const QString &frameName = QStringLiteral("Web Chat"),
                   bool frameActive = true,
                   const QString &toolkit = QStringLiteral("Chromium")) {
        FakeNode frame;
        frame.role = ATSPI_ROLE_FRAME;
        frame.roleName = QStringLiteral("frame");
        frame.name = frameName;
        frame.pid = static_cast<guint>(m_pid);
        frame.path = "/win/1";
        frame.states = {ATSPI_STATE_VISIBLE, ATSPI_STATE_SHOWING, ATSPI_STATE_SENSITIVE};
        if (frameActive)
            frame.states.insert(ATSPI_STATE_ACTIVE);
        frame.children = std::move(children);
        auto *win = harness().make(std::move(frame));

        FakeNode app;
        app.role = ATSPI_ROLE_APPLICATION;
        app.roleName = QStringLiteral("application");
        app.toolkit = toolkit;
        app.pid = static_cast<guint>(m_pid);
        app.path = "/app/1";
        app.children = {win};
        auto *appNode = harness().make(std::move(app));

        FakeNode desk;
        desk.role = ATSPI_ROLE_DESKTOP_FRAME;
        desk.path = "/desktop";
        desk.children = {appNode};
        harness().desktop = harness().make(std::move(desk));
    }

    void setupTwoWindowTree(std::vector<AtspiAccessible *> win1Children, const QString &win1Name, bool win1Active,
                            const QString &win2Name, bool win2Active) {
        FakeNode f1;
        f1.role = ATSPI_ROLE_FRAME;
        f1.roleName = QStringLiteral("frame");
        f1.name = win1Name;
        f1.pid = static_cast<guint>(m_pid);
        f1.path = "/win/1";
        f1.states = {ATSPI_STATE_VISIBLE, ATSPI_STATE_SHOWING, ATSPI_STATE_SENSITIVE};
        if (win1Active)
            f1.states.insert(ATSPI_STATE_ACTIVE);
        f1.children = std::move(win1Children);
        auto *w1 = harness().make(std::move(f1));

        FakeNode f2;
        f2.role = ATSPI_ROLE_FRAME;
        f2.roleName = QStringLiteral("frame");
        f2.name = win2Name;
        f2.pid = static_cast<guint>(m_pid);
        f2.path = "/win/2";
        f2.states = {ATSPI_STATE_VISIBLE, ATSPI_STATE_SHOWING, ATSPI_STATE_SENSITIVE};
        if (win2Active)
            f2.states.insert(ATSPI_STATE_ACTIVE);
        auto *w2 = harness().make(std::move(f2));

        FakeNode app;
        app.role = ATSPI_ROLE_APPLICATION;
        app.roleName = QStringLiteral("application");
        app.toolkit = QStringLiteral("Chromium");
        app.pid = static_cast<guint>(m_pid);
        app.path = "/app/1";
        app.children = {w1, w2};
        auto *appNode = harness().make(std::move(app));

        FakeNode desk;
        desk.role = ATSPI_ROLE_DESKTOP_FRAME;
        desk.path = "/desktop";
        desk.children = {appNode};
        harness().desktop = harness().make(std::move(desk));
    }

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        m_sleeper.start(QStringLiteral("/usr/bin/cat"));
        QVERIFY(running(m_sleeper));
        m_pid = m_sleeper.processId();

        const auto binDir = m_dir.filePath(QStringLiteral("bin"));
        QVERIFY(QDir().mkpath(binDir));
        const auto activeFile = m_dir.filePath(QStringLiteral("active.json"));
        const auto clientsFile = m_dir.filePath(QStringLiteral("clients.json"));
        {
            QFile f(activeFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QJsonDocument(windowObj()).toJson(QJsonDocument::Compact));
        }
        {
            QFile f(clientsFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QJsonDocument(QJsonArray{windowObj()}).toJson(QJsonDocument::Compact));
        }
        const auto evalFile = m_dir.filePath(QStringLiteral("eval.lua"));
        const auto scriptPath = binDir + QStringLiteral("/hyprctl");
        QFile s(scriptPath);
        QVERIFY(s.open(QIODevice::WriteOnly));
        s.write("#!/bin/sh\n"
                "if [ \"$2\" = \"activewindow\" ]; then /usr/bin/cat \"" + activeFile.toUtf8() + "\"; exit 0; fi\n"
                "if [ \"$2\" = \"clients\" ]; then /usr/bin/cat \"" + clientsFile.toUtf8() + "\"; exit 0; fi\n"
                "if [ \"$1\" = \"eval\" ]; then printf '%s' \"$2\" > \"" + evalFile.toUtf8() + "\"; printf 'ok'; exit 0; fi\n"
                "exit 1\n");
        s.close();
        QCOMPARE(::chmod(QFile::encodeName(scriptPath).constData(), 0755), 0);

        // PATH points strictly to binDir so real hyprctl is unreachable.
        m_env.set("PATH", binDir.toUtf8());
        m_env.set("HYPRLAND_INSTANCE_SIGNATURE", "isolated-fake-hyprland");
        m_env.unset("WAYLAND_DISPLAY");
        // Pasting must never reach the clipboard of the desktop that runs the tests.
        m_env.set("XDG_RUNTIME_DIR", m_dir.path().toUtf8());
    }

    void cleanupTestCase() {
        harness().clear();
        m_sleeper.kill();
        m_sleeper.waitForFinished(2000);
    }

    void placeholderWebEditorAllowsReplaceAndGhostClearInsert() {
        harness().clear();
        auto spec = baseEditor("/edit/compose", QStringLiteral("Write a message"), QStringLiteral("Write a message"), true);
        spec.clearPlaceholderOnInsert = true;
        auto *ed = harness().make(std::move(spec));
        setupTree({ed});

        const auto readRes = WindowDriver::perform(windowObj(), QStringLiteral("computer_read"), {});
        QVERIFY2(readRes[QStringLiteral("ok")].toBool(), qPrintable(readRes[QStringLiteral("error")].toString()));
        const auto controls = readRes[QStringLiteral("controls")].toArray();
        QCOMPARE(controls.size(), 1);
        QCOMPARE(controls[0].toObject()[QStringLiteral("placeholder")].toString(), QStringLiteral("Write a message"));
        QCOMPARE(controls[0].toObject()[QStringLiteral("empty")].toBool(), true);

        const auto replaceRes = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("text"), QStringLiteral("Hello team")}, {QStringLiteral("replace"), true}});
        QVERIFY2(replaceRes[QStringLiteral("ok")].toBool(), qPrintable(replaceRes[QStringLiteral("error")].toString()));
        QCOMPARE(nodeOf(ed)->text, QStringLiteral("Hello team"));

        const auto draftBlocked = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("text"), QStringLiteral("Overwrite")}, {QStringLiteral("replace"), true}});
        QVERIFY(!draftBlocked[QStringLiteral("ok")].toBool());
        QVERIFY(draftBlocked[QStringLiteral("error")].toString().contains(QStringLiteral("expected_text")));

        nodeOf(ed)->text = QStringLiteral("Write a message");
        nodeOf(ed)->caret = 0;
        const auto insertRes = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("text"), QStringLiteral("Hi there")}});
        QVERIFY2(insertRes[QStringLiteral("ok")].toBool(), qPrintable(insertRes[QStringLiteral("error")].toString()));
        QCOMPARE(nodeOf(ed)->text, QStringLiteral("Hi there"));
    }

    void typesWhereEditsAreRefusedOrLandLate() {
        const auto type = [this](const FakeNode &spec, const QString &text) {
            harness().clear();
            auto *field = harness().make(spec);
            setupTree({field}, QStringLiteral("Web Chat"), true, QStringLiteral("Rune"));
            return std::pair{WindowDriver::perform(windowObj(), "computer_type", {{"text", text}}), nodeOf(field)};
        };
        auto late = baseEditor("/edit/late", "Ask anything", "Kept. ", true);
        late.caret = late.text.size();
        late.framesUntilInsert = 2;
        const auto text = QString("A longer line.\n").repeated(200);
        const auto [typed, field] = type(late, text);
        QVERIFY2(typed["ok"].toBool(), qPrintable(typed["error"].toString()));
        QCOMPARE(field->text, "Kept. " + text);

        const auto all = WindowDriver::perform(windowObj(), "computer_read", {{"query", typed["id"]}});
        QCOMPARE(all["controls"][0]["value"].toString(), field->text);

        // There is no desktop here to paste on, so what matters is that pasting is tried and the field stays as it was.
        auto refusing = baseEditor("/edit/refuses", "Ask anything", {}, true);
        refusing.refusesInsert = true;
        const auto [refused, untouched] = type(refusing, "Hello");
        QCOMPARE(refused["error"].toString(), "Could not use the clipboard to insert text.");
        QVERIFY(untouched->text.isEmpty());
    }

    void rejectsAmbiguousFocusFocusShiftAndMidWriteMutation() {
        harness().clear();
        auto *ed1 = harness().make(baseEditor("/edit/1", QStringLiteral("Search"), QString{}, true));
        auto *ed2 = harness().make(baseEditor("/edit/2", QStringLiteral("Write a message"), QString{}, true));
        setupTree({ed1, ed2});

        const auto ambigRes = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("text"), QStringLiteral("hello")}});
        QVERIFY(!ambigRes[QStringLiteral("ok")].toBool());
        QVERIFY(nodeOf(ed1)->text.isEmpty());
        QVERIFY(nodeOf(ed2)->text.isEmpty());

        harness().clear();
        auto *a = harness().make(baseEditor("/edit/1", QStringLiteral("Search"), QString{}, true));
        auto *b = harness().make(baseEditor("/edit/2", QStringLiteral("Write a message"), QString{}, false));
        nodeOf(a)->onSecondInspect = [a, b] {
            nodeOf(a)->states.remove(ATSPI_STATE_FOCUSED);
            nodeOf(b)->states.insert(ATSPI_STATE_FOCUSED);
        };
        setupTree({a, b});
        const auto shiftRes = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("text"), QStringLiteral("note")}});
        QVERIFY(!shiftRes[QStringLiteral("ok")].toBool());
        QVERIFY(nodeOf(a)->text.isEmpty());
        QVERIFY(nodeOf(b)->text.isEmpty());

        harness().clear();
        auto specA = baseEditor("/edit/a", QStringLiteral("Search"), QString{}, true);
        auto specB = baseEditor("/edit/b", QStringLiteral("Message"), QStringLiteral("Message"), false);
        specB.failGrabFocus = true;
        auto *nodeA = harness().make(std::move(specA));
        auto *nodeB = harness().make(std::move(specB));
        setupTree({nodeA, nodeB});
        const auto readTwo = WindowDriver::perform(windowObj(), QStringLiteral("computer_read"), {});
        QVERIFY(readTwo[QStringLiteral("ok")].toBool());
        const auto ctrls = readTwo[QStringLiteral("controls")].toArray();
        QCOMPARE(ctrls.size(), 2);
        const auto idB = ctrls[1].toObject()[QStringLiteral("id")].toString();

        const auto failFocusRes = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("id"), idB}, {QStringLiteral("text"), QStringLiteral("hello")}});
        QVERIFY(!failFocusRes[QStringLiteral("ok")].toBool());
        QCOMPARE(nodeOf(nodeB)->text, QStringLiteral("Message"));

        nodeOf(nodeB)->failGrabFocus = false;
        nodeOf(nodeB)->onGrabFocus = [nodeB] {
            nodeOf(nodeB)->text.clear();
            nodeOf(nodeB)->caret = 0;
        };
        const auto focusClearRes = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("id"), idB}, {QStringLiteral("text"), QStringLiteral("hello")}});
        QVERIFY2(focusClearRes[QStringLiteral("ok")].toBool(),
                 qPrintable(focusClearRes[QStringLiteral("error")].toString()));
        QCOMPARE(nodeOf(nodeB)->text, QStringLiteral("hello"));

        harness().clear();
        auto *mutNode = harness().make(baseEditor("/edit/mut", QStringLiteral("Message"), QString{}, true));
        nodeOf(mutNode)->onSecondInspect = [mutNode] {
            nodeOf(mutNode)->attributes.insert(QStringLiteral("placeholder-text"), QStringLiteral("Search"));
        };
        setupTree({mutNode});
        const auto mutRes = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("text"), QStringLiteral("hello")}});
        QVERIFY(!mutRes[QStringLiteral("ok")].toBool());
        QVERIFY(nodeOf(mutNode)->text.isEmpty());
    }

    void blocksHiddenCredentialsAndGatesCaptureAccessibility() {
        // GTK hides masking, so its focused single-line entry stays blocked. Chromium gives masked fields their own role.
        harness().clear();
        auto single = baseEditor("/edit/single", QStringLiteral("Code"), QString{}, true);
        single.states.remove(ATSPI_STATE_MULTI_LINE);
        single.states.insert(ATSPI_STATE_SINGLE_LINE);
        auto *singleNode = harness().make(std::move(single));
        nodeOf(singleNode)->name = QStringLiteral("Search products");
        for (const auto &toolkit : {QStringLiteral("gtk"), QStringLiteral("Chromium")}) {
            setupTree({singleNode}, QStringLiteral("Web Chat"), true, toolkit);
            const auto typed = WindowDriver::perform(
                windowObj(), QStringLiteral("computer_type"), {{QStringLiteral("text"), QStringLiteral("1234")}});
            QCOMPARE(typed[QStringLiteral("ok")].toBool(), toolkit == QStringLiteral("Chromium"));
        }

        // Generic-named field labelled via LABELLED_BY "Password" must stay blocked even with a benign name.
        harness().clear();
        FakeNode lbl;
        lbl.role = ATSPI_ROLE_LABEL;
        lbl.roleName = QStringLiteral("label");
        lbl.name = QStringLiteral("Password");
        lbl.pid = static_cast<guint>(m_pid);
        lbl.path = "/lbl/pwd";
        lbl.states = {ATSPI_STATE_VISIBLE, ATSPI_STATE_SHOWING, ATSPI_STATE_SENSITIVE};
        auto *lblNode = harness().make(std::move(lbl));

        auto namedSecret = baseEditor("/edit/named-secret", QString{}, QString{}, true);
        namedSecret.name = QStringLiteral("Input");
        namedSecret.labelledBy = {lblNode};
        auto *namedSecretNode = harness().make(std::move(namedSecret));
        setupTree({lblNode, namedSecretNode});
        QVERIFY(!WindowDriver::perform(
                     windowObj(), QStringLiteral("computer_type"),
                     {{QStringLiteral("text"), QStringLiteral("hunter2")}})
                     [QStringLiteral("ok")]
                     .toBool());
        QVERIFY(nodeOf(namedSecretNode)->text.isEmpty());

        // Pin once and verify capture accessibility gate behavior.
        WindowDriver::PinnedTarget pinned;
        QString err;
        QVERIFY2(WindowDriver::pinTarget(windowObj(), pinned, &err), qPrintable(err));

        // Unfocused visible password field must block capture accessibility gate.
        harness().clear();
        auto *safeEd = harness().make(baseEditor("/edit/safe", QStringLiteral("Notes"), QString{}, true));
        auto visPwd = baseEditor("/edit/pwd", QString{}, QString{}, false);
        visPwd.role = ATSPI_ROLE_PASSWORD_TEXT;
        visPwd.roleName = QStringLiteral("password text");
        auto *visPwdNode = harness().make(std::move(visPwd));
        setupTree({safeEd, visPwdNode});
        QVERIFY(!WindowDriver::verifyCaptureAccessibility(pinned, &err));
        QVERIFY2(err.contains(QStringLiteral("password")), qPrintable(err));

        // Unfocused visible embedded terminal must block capture accessibility gate.
        harness().clear();
        auto *safeEd2 = harness().make(baseEditor("/edit/safe2", QStringLiteral("Notes"), QString{}, true));
        FakeNode term;
        term.role = ATSPI_ROLE_TERMINAL;
        term.roleName = QStringLiteral("terminal");
        term.pid = static_cast<guint>(m_pid);
        term.path = "/term/1";
        term.states = {ATSPI_STATE_VISIBLE, ATSPI_STATE_SHOWING, ATSPI_STATE_SENSITIVE};
        auto *termNode = harness().make(std::move(term));
        setupTree({safeEd2, termNode});
        QVERIFY(!WindowDriver::verifyCaptureAccessibility(pinned, &err));
        QVERIFY2(err.contains(QStringLiteral("terminal")), qPrintable(err));

        // Benign unfocused single-line search bar + non-visible hidden password field allow capture.
        harness().clear();
        auto *safeEd3 = harness().make(baseEditor("/edit/safe3", QStringLiteral("Notes"), QString{}, true));
        auto searchBox = baseEditor("/edit/search", QStringLiteral("Search"), QString{}, false);
        searchBox.states.remove(ATSPI_STATE_MULTI_LINE);
        searchBox.states.insert(ATSPI_STATE_SINGLE_LINE);
        auto *searchNode = harness().make(std::move(searchBox));
        auto hiddenPwd = baseEditor("/edit/hidden-pwd", QString{}, QString{}, false);
        hiddenPwd.role = ATSPI_ROLE_PASSWORD_TEXT;
        hiddenPwd.states.remove(ATSPI_STATE_VISIBLE);
        hiddenPwd.states.remove(ATSPI_STATE_SHOWING);
        auto *hiddenPwdNode = harness().make(std::move(hiddenPwd));
        setupTree({safeEd3, searchNode, hiddenPwdNode});
        QVERIFY2(WindowDriver::verifyCaptureAccessibility(pinned, &err), qPrintable(err));
    }

    void recognizesPastedTextInRewrittenWebEditors() {
        QVERIFY(WebField::changed("Hi Ana,", "Hi Ana,\nSee you\n\nFriday.", "See you\nFriday.", false));
        QVERIFY(WebField::changed("ok", "ok ok", " ok", false));
        QVERIFY(!WebField::changed("ok", "ok", "ok", false));
        QVERIFY(WebField::changed("old", "new\n", "new", true));
        QVERIFY(!WebField::changed("old", "old new", "new", true));
    }

    AtspiAccessible *webNode(AtspiRole role, const QString &text, std::vector<AtspiAccessible *> children, bool showing = true) {
        FakeNode node;
        node.role = role;
        node.roleName = QStringLiteral("node");
        node.pid = static_cast<guint>(m_pid);
        node.path = "/web/" + QByteArray::number(harness().nodes.size());
        node.hasText = node.hasComponent = true;
        node.states = {ATSPI_STATE_VISIBLE, ATSPI_STATE_SENSITIVE};
        if (showing)
            node.states.insert(ATSPI_STATE_SHOWING);
        node.text = text;
        node.children = std::move(children);
        return harness().make(std::move(node));
    }

    void readsAWholePageInOrderWithoutItsPasswords() {
        harness().clear();
        const QString object(QChar::ObjectReplacementCharacter);
        auto *link = webNode(ATSPI_ROLE_LINK, "the guide", {});
        auto *first = webNode(ATSPI_ROLE_PARAGRAPH, "Read " + object + " first.", {link});
        auto *secret = webNode(ATSPI_ROLE_PASSWORD_TEXT, "hunter2", {}, false);
        auto *last = webNode(ATSPI_ROLE_PARAGRAPH, "Far below the fold", {}, false);
        setupTree({webNode(ATSPI_ROLE_DOCUMENT_WEB, object.repeated(3), {first, secret, last})});
        const auto page = WindowDriver::perform(windowObj(), QStringLiteral("computer_read"), {{"whole_page", true}});
        QCOMPARE(page[QStringLiteral("text")].toString(), QStringLiteral("Read the guide first.\nFar below the fold"));
        const auto visible = WindowDriver::perform(windowObj(), QStringLiteral("computer_read"), {});
        QVERIFY(!visible[QStringLiteral("text")].toString().contains(QStringLiteral("Far below")));
    }

    void scrollingAPageOnlySucceedsWhenItMoves() {
        harness().clear();
        setupTree({webNode(ATSPI_ROLE_DOCUMENT_WEB, {}, {webNode(ATSPI_ROLE_PARAGRAPH, "Story", {})})});
        harness().scrollable = 500;
        const auto scroll = [this](const char *direction) {
            return WindowDriver::perform(windowObj(), QStringLiteral("computer_scroll"), {{"direction", direction}, {"amount", 5}})[QStringLiteral("ok")].toBool();
        };
        QVERIFY(scroll("down"));
        QCOMPARE(harness().scrolled, 500);
        QVERIFY(!scroll("down"));
        QVERIFY(scroll("up"));
        QCOMPARE(harness().scrolled, 0);
    }

    void longPagesCannotHideAPasswordField() {
        WindowDriver::PinnedTarget pinned;
        QString error;
        QVERIFY2(WindowDriver::pinTarget(windowObj(), pinned, &error), qPrintable(error));
        const auto evalFile = m_dir.filePath(QStringLiteral("eval.lua"));
        for (const auto &toolkit : {QStringLiteral("gtk"), QStringLiteral("Chromium")})
        for (const auto &last : {QStringLiteral("password"), QStringLiteral("editor"), QStringLiteral("nothing")}) {
            // Chromium reports what is on screen, so its scan sees that no field has focus.
            const bool allowed = last == QStringLiteral("editor")
                || (last == QStringLiteral("nothing") && toolkit == QStringLiteral("Chromium"));
            harness().clear();
            QFile::remove(evalFile);
            std::vector<AtspiAccessible *> rows;
            for (int i = 0; i < 260; ++i) {
                FakeNode row;
                row.role = ATSPI_ROLE_LABEL;
                row.name = QStringLiteral("Row %1").arg(i);
                row.pid = static_cast<guint>(m_pid);
                row.path = "/row/" + QByteArray::number(i);
                row.states = {ATSPI_STATE_VISIBLE, ATSPI_STATE_SENSITIVE};
                rows.push_back(harness().make(std::move(row)));
            }
            if (last != QStringLiteral("nothing")) {
                auto field = baseEditor("/edit/last", QString{}, QString{}, true);
                if (last == QStringLiteral("password"))
                    field.role = ATSPI_ROLE_PASSWORD_TEXT;
                rows.push_back(harness().make(std::move(field)));
            }
            setupTree(rows, QStringLiteral("Web Chat"), true, toolkit);
            const auto pressed = WindowDriver::perform(
                windowObj(), QStringLiteral("computer_key"), {{QStringLiteral("key"), QStringLiteral("x")}});
            QCOMPARE(pressed[QStringLiteral("ok")].toBool(), allowed);
            QCOMPARE(QFile::exists(evalFile), allowed);
            QCOMPARE(WindowDriver::verifyCaptureAccessibility(pinned, &error), last != QStringLiteral("password"));
        }
    }

    void ordinaryTitlesDoNotLookLikeTerminals() {
        const auto resetHypr = qScopeGuard([&] { writeHyprState(windowObj(), QJsonArray{windowObj()}); });
        const auto title = QStringLiteral("Fine wine on the big screen");
        auto window = windowObj(title);
        writeHyprState(window, QJsonArray{window});
        harness().clear();
        setupTree({harness().make(baseEditor("/edit/note", QStringLiteral("Note"), QString{}, true))}, title);
        const auto read = WindowDriver::perform(window, QStringLiteral("computer_read"), {});
        QVERIFY2(read[QStringLiteral("ok")].toBool(), qPrintable(read[QStringLiteral("error")].toString()));
        for (const auto &blocked : {QStringLiteral("foot"), QStringLiteral("wine")}) {
            window.insert(QStringLiteral("class"), blocked);
            QVERIFY(!WindowDriver::isSafeWindowMetadata(window));
        }
        QVERIFY(!WindowDriver::isSafeWindowMetadata(windowObj(QStringLiteral("Vault - 1Password"))));
    }

    void matchesEllipsisAndPlaceholderLabelsWithoutReplacingExistingTextOrAcceptingPasswords() {
        const auto resetHypr = qScopeGuard([&] { writeHyprState(windowObj(), QJsonArray{windowObj()}); });
        writeHyprState(windowObj(), QJsonArray{windowObj()});

        // Ellipsis matching in both directions across name, placeholder, and placeholder-as-value (<= 80 chars).
        harness().clear();
        auto unicodeSpec = baseEditor("/edit/unicode", QStringLiteral("Write a message…"), QString{}, true);
        unicodeSpec.name = QStringLiteral("Compose");
        auto *unicodeEd = harness().make(std::move(unicodeSpec));

        auto asciiSpec = baseEditor("/edit/ascii", QStringLiteral("Reply to thread..."), QString{}, false);
        auto *asciiEd = harness().make(std::move(asciiSpec));

        auto valueOnlySpec = baseEditor("/edit/valonly", QString{}, QStringLiteral("Message Ana…"), false);
        auto *valueOnlyEd = harness().make(std::move(valueOnlySpec));

        auto longDraftSpec = baseEditor("/edit/long", QString{},
                                        QStringLiteral("Message Ana... ") + QString(90, QLatin1Char('x')), false);
        auto *longDraftEd = harness().make(std::move(longDraftSpec));

        setupTree({unicodeEd, asciiEd, valueOnlyEd, longDraftEd});

        const auto readAsciiForUnicode = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_read"), {{QStringLiteral("query"), QStringLiteral("Write a message...")}});
        QVERIFY2(readAsciiForUnicode[QStringLiteral("ok")].toBool(), qPrintable(readAsciiForUnicode[QStringLiteral("error")].toString()));
        QCOMPARE(readAsciiForUnicode[QStringLiteral("controls")].toArray().size(), 1);
        QCOMPARE(readAsciiForUnicode[QStringLiteral("controls")].toArray()[0].toObject()[QStringLiteral("placeholder")].toString(),
                 QStringLiteral("Write a message…"));

        const auto readUnicodeForAscii = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_read"), {{QStringLiteral("query"), QStringLiteral("Reply to thread…")}});
        QVERIFY(readUnicodeForAscii[QStringLiteral("ok")].toBool());
        QCOMPARE(readUnicodeForAscii[QStringLiteral("controls")].toArray().size(), 1);
        QCOMPARE(readUnicodeForAscii[QStringLiteral("controls")].toArray()[0].toObject()[QStringLiteral("placeholder")].toString(),
                 QStringLiteral("Reply to thread..."));

        const auto readValuePlaceholder = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_read"), {{QStringLiteral("query"), QStringLiteral("Message Ana...")}});
        QVERIFY(readValuePlaceholder[QStringLiteral("ok")].toBool());
        // Matches valueOnlyEd (<= 80 chars) and must not match longDraftEd (> 80 chars).
        QCOMPARE(readValuePlaceholder[QStringLiteral("controls")].toArray().size(), 1);
        QCOMPARE(readValuePlaceholder[QStringLiteral("controls")].toArray()[0].toObject()[QStringLiteral("value")].toString(),
                 QStringLiteral("Message Ana…"));

        // Blank sentinels (\uFEFF\n, \u200B, \n) count as empty for read, replace, and ghost-cleared insert.
        harness().clear();
        auto sentinelSpec = baseEditor("/edit/sentinel", QString{}, QStringLiteral("\uFEFF\n"), true);
        sentinelSpec.keepTrailingNewlineOnInsert = true;
        auto *sentinelEd = harness().make(std::move(sentinelSpec));
        setupTree({sentinelEd});

        const auto sentinelRead = WindowDriver::perform(windowObj(), QStringLiteral("computer_read"), {});
        QVERIFY(sentinelRead[QStringLiteral("ok")].toBool());
        QCOMPARE(sentinelRead[QStringLiteral("controls")].toArray()[0].toObject()[QStringLiteral("empty")].toBool(), true);

        const auto sentinelInsert = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"), {{QStringLiteral("text"), QStringLiteral("Hello")}});
        QVERIFY2(sentinelInsert[QStringLiteral("ok")].toBool(), qPrintable(sentinelInsert[QStringLiteral("error")].toString()));
        QCOMPARE(nodeOf(sentinelEd)->text, QStringLiteral("Hello\n"));

        nodeOf(sentinelEd)->text = QStringLiteral("\u200B\n");
        nodeOf(sentinelEd)->caret = 0;
        const auto sentinelReplace = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("text"), QStringLiteral("Clean")}, {QStringLiteral("replace"), true}});
        QVERIFY2(sentinelReplace[QStringLiteral("ok")].toBool(), qPrintable(sentinelReplace[QStringLiteral("error")].toString()));
        QCOMPARE(nodeOf(sentinelEd)->text, QStringLiteral("Clean"));

        // Accessible label (name / description / LABELLED_BY) matching value with case & ellipsis normalization counts as empty.
        harness().clear();
        FakeNode relLbl;
        relLbl.role = ATSPI_ROLE_LABEL;
        relLbl.roleName = QStringLiteral("label");
        relLbl.name = QStringLiteral("Message Ana…");
        relLbl.pid = static_cast<guint>(m_pid);
        relLbl.path = "/lbl/compose";
        relLbl.states = {ATSPI_STATE_VISIBLE, ATSPI_STATE_SHOWING, ATSPI_STATE_SENSITIVE};
        auto *relLblNode = harness().make(std::move(relLbl));

        auto labeledSpec = baseEditor("/edit/labeled", QString{}, QStringLiteral("\uFEFFmessage ana...\n"), true);
        labeledSpec.labelledBy = {relLblNode};
        auto *labeledEd = harness().make(std::move(labeledSpec));
        setupTree({relLblNode, labeledEd});

        const auto labeledRead = WindowDriver::perform(windowObj(), QStringLiteral("computer_read"), {});
        QVERIFY(labeledRead[QStringLiteral("ok")].toBool());
        QCOMPARE(labeledRead[QStringLiteral("controls")].toArray()[0].toObject()[QStringLiteral("empty")].toBool(), true);

        const auto labeledReplace = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("text"), QStringLiteral("On my way")}, {QStringLiteral("replace"), true}});
        QVERIFY2(labeledReplace[QStringLiteral("ok")].toBool(), qPrintable(labeledReplace[QStringLiteral("error")].toString()));
        QCOMPARE(nodeOf(labeledEd)->text, QStringLiteral("On my way"));

        // Existing text must never be treated as empty or replaced without expected_text.
        const auto existingRead = WindowDriver::perform(windowObj(), QStringLiteral("computer_read"), {});
        QVERIFY(existingRead[QStringLiteral("ok")].toBool());
        QCOMPARE(existingRead[QStringLiteral("controls")].toArray()[0].toObject()[QStringLiteral("empty")].toBool(), false);

        const auto refuseOverwrite = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("text"), QStringLiteral("Clobber")}, {QStringLiteral("replace"), true}});
        QVERIFY(!refuseOverwrite[QStringLiteral("ok")].toBool());
        QVERIFY(refuseOverwrite[QStringLiteral("error")].toString().contains(QStringLiteral("expected_text")));
        QCOMPARE(nodeOf(labeledEd)->text, QStringLiteral("On my way"));

        // Unlabelled editor holding text must stay non-empty, and a 1200-char doc starting with spaces stays non-empty.
        harness().clear();
        auto *unlabelledEd = harness().make(baseEditor("/edit/unlabelled", QString{}, QStringLiteral("Message Ana"), true));
        auto *longSpacedEd = harness().make(
            baseEditor("/edit/longspaced", QString{}, QString(1100, QLatin1Char(' ')) + QStringLiteral("tail"), false));
        setupTree({unlabelledEd, longSpacedEd});
        const auto nonEmptyRead = WindowDriver::perform(windowObj(), QStringLiteral("computer_read"), {});
        QVERIFY(nonEmptyRead[QStringLiteral("ok")].toBool());
        QCOMPARE(nonEmptyRead[QStringLiteral("controls")].toArray()[0].toObject()[QStringLiteral("empty")].toBool(), false);
        QCOMPARE(nonEmptyRead[QStringLiteral("controls")].toArray()[1].toObject()[QStringLiteral("empty")].toBool(), false);
        const auto refuseUnlabelled = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("text"), QStringLiteral("Clobber")}, {QStringLiteral("replace"), true}});
        QVERIFY(!refuseUnlabelled[QStringLiteral("ok")].toBool());
        QCOMPARE(nodeOf(unlabelledEd)->text, QStringLiteral("Message Ana"));

        // Password fields stay blocked even with blank sentinels or ellipsis-matching placeholder text.
        harness().clear();
        auto pwdSpec = baseEditor("/edit/pwd-ellipsis", QStringLiteral("Password…"), QStringLiteral("Password..."), true);
        auto *pwdNode = harness().make(std::move(pwdSpec));
        setupTree({pwdNode});
        const auto pwdType = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("text"), QStringLiteral("hunter2")}, {QStringLiteral("replace"), true}});
        QVERIFY(!pwdType[QStringLiteral("ok")].toBool());
        QCOMPARE(nodeOf(pwdNode)->text, QStringLiteral("Password..."));

        harness().clear();
        auto pinSpec = baseEditor("/edit/pin-sentinel", QStringLiteral("PIN…"), QStringLiteral("\uFEFF\n"), true);
        auto *pinNode = harness().make(std::move(pinSpec));
        setupTree({pinNode});
        const auto pinType = WindowDriver::perform(
            windowObj(), QStringLiteral("computer_type"),
            {{QStringLiteral("text"), QStringLiteral("1234")}, {QStringLiteral("replace"), true}});
        QVERIFY(!pinType[QStringLiteral("ok")].toBool());
        QCOMPARE(nodeOf(pinNode)->text, QStringLiteral("\uFEFF\n"));
    }

    void acceptsOrnamentalWindowTitleDriftInAtspiAndPreservesAmbiguityRefusals() {
        const auto resetHypr = qScopeGuard([&] { writeHyprState(windowObj(), QJsonArray{windowObj()}); });

        const auto threadsWin = windowObj(QStringLiteral("Threads - Purpose - Slack"),
                                          QStringLiteral("0x55a605f68c30"), QStringLiteral("18000042"));
        const auto threadsUnreadWin = windowObj(QStringLiteral("* Threads - Purpose - 1 new item - Slack"),
                                                QStringLiteral("0x55a605f68c30"), QStringLiteral("18000042"));
        const auto docsWin = windowObj(QStringLiteral("Docs - Browser"),
                                       QStringLiteral("0x55a605f68c31"), QStringLiteral("18000043"));

        // Two windows on the same PID: ornamental drift between Hyprland and AT-SPI succeeds and keeps snapshot valid.
        writeHyprState(threadsWin, QJsonArray{threadsWin, docsWin});
        harness().clear();
        auto *ed = harness().make(baseEditor("/edit/threads", QStringLiteral("Reply…"), QString{}, true));
        setupTwoWindowTree({ed}, QStringLiteral("Threads - Purpose - Slack"), true,
                           QStringLiteral("Docs - Browser"), false);

        const auto readBefore = WindowDriver::perform(threadsWin, QStringLiteral("computer_read"), {});
        QVERIFY2(readBefore[QStringLiteral("ok")].toBool(), qPrintable(readBefore[QStringLiteral("error")].toString()));
        const auto snapshot = readBefore[QStringLiteral("snapshot")].toString();
        const auto controlId = readBefore[QStringLiteral("controls")].toArray()[0].toObject()[QStringLiteral("id")].toString();
        QVERIFY(!snapshot.isEmpty());

        writeHyprState(threadsUnreadWin, QJsonArray{threadsUnreadWin, docsWin});
        const auto typeAfterOrnament = WindowDriver::perform(
            threadsWin, QStringLiteral("computer_type"),
            {{QStringLiteral("id"), controlId}, {QStringLiteral("snapshot"), snapshot}, {QStringLiteral("text"), QStringLiteral("Hi")}});
        QVERIFY2(typeAfterOrnament[QStringLiteral("ok")].toBool(),
                 qPrintable(typeAfterOrnament[QStringLiteral("error")].toString()));
        QCOMPARE(nodeOf(ed)->text, QStringLiteral("Hi"));

        const auto evalFile = m_dir.filePath(QStringLiteral("eval.lua"));
        QFile::remove(evalFile);
        const auto keyAfterOrnament = WindowDriver::perform(
            threadsWin, QStringLiteral("computer_key"),
            {{QStringLiteral("key"), QStringLiteral("return")}, {QStringLiteral("snapshot"), snapshot}});
        QVERIFY2(keyAfterOrnament[QStringLiteral("ok")].toBool(),
                 qPrintable(keyAfterOrnament[QStringLiteral("error")].toString()));
        QFile evalIn(evalFile);
        QVERIFY(evalIn.open(QIODevice::ReadOnly));
        const auto luaCode = QString::fromUtf8(evalIn.readAll());
        QVERIFY(luaCode.contains(QStringLiteral("Threads - Purpose - 1 new item - Slack")));

        // Different page or document number invalidates snapshot and fails closed.
        const auto otherPageWin = windowObj(QStringLiteral("Threads - Levers - Slack"),
                                            QStringLiteral("0x55a605f68c30"), QStringLiteral("18000042"));
        writeHyprState(otherPageWin, QJsonArray{otherPageWin, docsWin});
        QFile::remove(evalFile);
        const auto typeOtherPage = WindowDriver::perform(
            threadsWin, QStringLiteral("computer_type"),
            {{QStringLiteral("id"), controlId}, {QStringLiteral("snapshot"), snapshot}, {QStringLiteral("text"), QStringLiteral("Nope")}});
        QVERIFY(!typeOtherPage[QStringLiteral("ok")].toBool());
        QCOMPARE(nodeOf(ed)->text, QStringLiteral("Hi"));
        const auto keyOtherPage = WindowDriver::perform(
            threadsWin, QStringLiteral("computer_key"),
            {{QStringLiteral("key"), QStringLiteral("return")}, {QStringLiteral("snapshot"), snapshot}});
        QVERIFY(!keyOtherPage[QStringLiteral("ok")].toBool());
        QVERIFY(!QFile::exists(evalFile));

        // Ambiguous refusal preserved when two windows share the same lasting title.
        const auto secondThreadsWin = windowObj(QStringLiteral("* Threads - Purpose - 1 new item - Slack"),
                                                QStringLiteral("0x55a605f68c39"), QStringLiteral("18000049"));
        writeHyprState(threadsWin, QJsonArray{threadsWin, secondThreadsWin});
        harness().clear();
        auto *ambigEd = harness().make(baseEditor("/edit/ambig", QStringLiteral("Reply"), QString{}, true));
        setupTwoWindowTree({ambigEd}, QStringLiteral("(2) Threads - Purpose - Slack"), false,
                           QStringLiteral("* Threads - Purpose - 1 new item - Slack"), false);
        const auto ambigRead = WindowDriver::perform(threadsWin, QStringLiteral("computer_read"), {});
        QVERIFY(!ambigRead[QStringLiteral("ok")].toBool());
        QVERIFY2(ambigRead[QStringLiteral("error")].toString().contains(QStringLiteral("ambiguous")),
                 qPrintable(ambigRead[QStringLiteral("error")].toString()));

        // Document number mismatch between Hyprland ("Report 1") and AT-SPI ("Report 2") is refused.
        const auto report1Win = windowObj(QStringLiteral("Report 1"),
                                          QStringLiteral("0x55a605f68c30"), QStringLiteral("18000042"));
        writeHyprState(report1Win, QJsonArray{report1Win, docsWin});
        harness().clear();
        auto *repEd = harness().make(baseEditor("/edit/rep", QStringLiteral("Notes"), QString{}, true));
        setupTwoWindowTree({repEd}, QStringLiteral("Report 2"), true, QStringLiteral("Docs - Browser"), false);
        const auto repRead = WindowDriver::perform(report1Win, QStringLiteral("computer_read"), {});
        QVERIFY(!repRead[QStringLiteral("ok")].toBool());
    }
};

QTEST_GUILESS_MAIN(AtspiDriverTest)
#include "atspidriver_test.moc"
