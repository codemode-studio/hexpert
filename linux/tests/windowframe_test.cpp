#include <atspi/atspi.h>
#include "helperprocess.h"
#include "windowdriver.h"
#include "windowframe.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

#include <memory>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

bool writeFile(const QString &path, const QByteArray &data, mode_t mode = 0644) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    if (f.write(data) != data.size())
        return false;
    f.close();
    return ::chmod(QFile::encodeName(path).constData(), mode) == 0;
}

QByteArray readFile(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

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
    QByteArray busName = ":1.77";
    QByteArray path;
    QSet<AtspiStateType> states;
    QHash<QString, QString> attributes;
    bool hasText = false;
    bool hasEditable = false;
    std::vector<AtspiAccessible *> children;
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

GType fakeObjType() {
    static GType t = 0;
    if (!t) {
        static const GTypeInfo info = {
            sizeof(AtspiObjectClass), nullptr, nullptr, nullptr, nullptr, nullptr,
            sizeof(FakeAtspiAccessible), 0, nullptr, nullptr
        };
        t = g_type_register_static(G_TYPE_OBJECT, "FrameTestFakeAtspiObj", &info, GTypeFlags(0));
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
        t = g_type_register_static(G_TYPE_OBJECT, "FrameTestFakeStateSet", &info, GTypeFlags(0));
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
        t = g_type_register_static(G_TYPE_OBJECT, "FrameTestFakeApp", &info, GTypeFlags(0));
    }
    return t;
}

void finalizeStateSet(gpointer data, GObject *) {
    delete static_cast<QSet<AtspiStateType> *>(data);
}

struct AtspiHarness {
    bool initialized = true;
    AtspiAccessible *desktop = nullptr;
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

AtspiHarness &atspiHarness() {
    static AtspiHarness h;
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
gboolean atspi_is_initialized(void) { return atspiHarness().initialized ? TRUE : FALSE; }
int atspi_init(void) { atspiHarness().initialized = true; return 0; }
void atspi_set_timeout(gint, gint) {}
void atspi_accessible_clear_cache_single(AtspiAccessible *) {}

AtspiAccessible *atspi_get_desktop(gint idx) {
    if (idx != 0 || !atspiHarness().desktop)
        return nullptr;
    g_object_ref(atspiHarness().desktop);
    return atspiHarness().desktop;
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
    return n ? n->role : ATSPI_ROLE_INVALID;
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
    auto *set = reinterpret_cast<FakeAtspiStateSet *>(g_object_new(fakeStateSetType(), nullptr));
    set->states = new QSet<AtspiStateType>(n ? n->states : QSet<AtspiStateType>{});
    g_object_weak_ref(G_OBJECT(set), finalizeStateSet, set->states);
    return reinterpret_cast<AtspiStateSet *>(set);
}

gboolean atspi_state_set_contains(AtspiStateSet *set, AtspiStateType state) {
    if (!set)
        return FALSE;
    auto *fs = reinterpret_cast<FakeAtspiStateSet *>(set);
    return (fs->states && fs->states->contains(state)) ? TRUE : FALSE;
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
gboolean atspi_accessible_is_component(AtspiAccessible *) { return FALSE; }

GHashTable *atspi_accessible_get_attributes(AtspiAccessible *obj, GError **) {
    auto *table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    if (auto *n = nodeOf(obj)) {
        for (auto it = n->attributes.cbegin(); it != n->attributes.cend(); ++it)
            g_hash_table_insert(table, dupStr(it.key()), dupStr(it.value()));
    }
    return table;
}

GArray *atspi_accessible_get_relation_set(AtspiAccessible *, GError **) {
    return g_array_new(FALSE, TRUE, sizeof(AtspiRelation *));
}

AtspiRelationType atspi_relation_get_relation_type(AtspiRelation *) { return ATSPI_RELATION_NULL; }
gint atspi_relation_get_n_targets(AtspiRelation *) { return 0; }
AtspiAccessible *atspi_relation_get_target(AtspiRelation *, gint) { return nullptr; }
AtspiAction *atspi_accessible_get_action_iface(AtspiAccessible *) { return nullptr; }
gint atspi_action_get_n_actions(AtspiAction *, GError **) { return 0; }
gchar *atspi_action_get_action_name(AtspiAction *, gint, GError **) { return nullptr; }
gboolean atspi_action_do_action(AtspiAction *, gint, GError **) { return FALSE; }
AtspiComponent *atspi_accessible_get_component_iface(AtspiAccessible *) { return nullptr; }
AtspiRect *atspi_component_get_extents(AtspiComponent *, AtspiCoordType, GError **) { return nullptr; }
gboolean atspi_component_grab_focus(AtspiComponent *, GError **) { return FALSE; }
gboolean atspi_component_scroll_to(AtspiComponent *, AtspiScrollType, GError **) { return FALSE; }
AtspiValue *atspi_accessible_get_value_iface(AtspiAccessible *) { return nullptr; }
gdouble atspi_value_get_minimum_value(AtspiValue *, GError **) { return 0.0; }
gdouble atspi_value_get_maximum_value(AtspiValue *, GError **) { return 0.0; }
gdouble atspi_value_get_current_value(AtspiValue *, GError **) { return 0.0; }
gdouble atspi_value_get_minimum_increment(AtspiValue *, GError **) { return 0.0; }
gboolean atspi_value_set_current_value(AtspiValue *, gdouble, GError **) { return FALSE; }
AtspiText *atspi_accessible_get_text_iface(AtspiAccessible *) { return nullptr; }
gint atspi_text_get_character_count(AtspiText *, GError **) { return 0; }
gchar *atspi_text_get_text(AtspiText *, gint, gint, GError **) { return dupStr({}); }
gint atspi_text_get_caret_offset(AtspiText *, GError **) { return 0; }
gboolean atspi_text_set_caret_offset(AtspiText *, gint, GError **) { return FALSE; }
gint atspi_text_get_n_selections(AtspiText *, GError **) { return 0; }
AtspiEditableText *atspi_accessible_get_editable_text_iface(AtspiAccessible *) { return nullptr; }
gboolean atspi_editable_text_set_text_contents(AtspiEditableText *, const gchar *, GError **) { return FALSE; }
gboolean atspi_editable_text_insert_text(AtspiEditableText *, gint, const gchar *, gint, GError **) { return FALSE; }
AtspiSelection *atspi_accessible_get_selection_iface(AtspiAccessible *) { return nullptr; }
gboolean atspi_selection_select_child(AtspiSelection *, gint, GError **) { return FALSE; }

} // extern "C"

class WindowFrameTest : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    QProcess m_sleeper;
    qint64 m_pid = 0;
    QString m_exe;
    qint64 m_startTime = 0;
    ScopedEnv m_env;

    QString m_binDir;
    QString m_stateFile;
    QString m_evalLogFile;

    QJsonObject baseWindow(const QString &cls = QStringLiteral("org.example.Notes"),
                           const QString &title = QStringLiteral("Draft Notes"),
                           const QString &address = QStringLiteral("0x55a605f68c30"),
                           const QString &stableId = QStringLiteral("18000001")) const {
        QJsonObject w{
            {"address", address},
            {"pid", m_pid},
            {"class", cls},
            {"initialClass", cls},
            {"title", title},
            {"initialTitle", title},
            {"mapped", true},
            {"hidden", false},
            {"visible", true},
            {"acceptsInput", true},
            {"xwayland", false},
            {"floating", true},
            {"pinned", false},
            {"pinFullscreened", false},
            {"fullscreen", 0},
            {"fullscreenClient", 0},
            {"grouped", QJsonArray{}},
            {"tags", QJsonArray{}},
            {"swallowing", QStringLiteral("0x0")},
            {"at", QJsonArray{120, 140}},
            {"size", QJsonArray{640, 480}},
            {"monitor", 0},
            {"workspace", QJsonObject{{"id", 1}, {"name", QStringLiteral("1")},
                                      {"address", QStringLiteral("1")}, {"type", QStringLiteral("regular")}}},
            {"stableId", stableId},
            {"executable", m_exe},
            {"start_time", m_startTime},
        };
        w.insert(QStringLiteral("window_id"), WindowDriver::windowId(w, m_startTime));
        return w;
    }

    static QJsonObject makeMonitor(int id, const QString &name, int x, int y, int width, int height,
                                   double scale = 1.0, int transform = 0,
                                   const QJsonArray &reserved = QJsonArray{0, 0, 0, 0},
                                   bool disabled = false, bool dpmsStatus = true,
                                   const QString &mirrorOf = QStringLiteral("none"),
                                   const QJsonObject &specialWorkspace = QJsonObject{{"id", 0}, {"name", QString{}}}) {
        return {
            {"id", id},
            {"name", name},
            {"x", x},
            {"y", y},
            {"width", width},
            {"height", height},
            {"scale", scale},
            {"transform", transform},
            {"reserved", reserved},
            {"disabled", disabled},
            {"dpmsStatus", dpmsStatus},
            {"mirrorOf", mirrorOf},
            {"activeWorkspace", QJsonObject{{"id", id + 1}, {"name", QString::number(id + 1)},
                                            {"address", QString::number(id + 1)}, {"type", QStringLiteral("regular")}}},
            {"specialWorkspace", specialWorkspace},
        };
    }

    void setupAtspiTree(const QString &title, const std::vector<AtspiAccessible *> &children = {},
                        const QString &toolkit = QStringLiteral("qt")) {
        atspiHarness().clear();

        FakeNode win;
        win.role = ATSPI_ROLE_FRAME;
        win.roleName = QStringLiteral("frame");
        win.name = title;
        win.pid = static_cast<guint>(m_pid);
        win.path = "/win/1";
        win.states = {ATSPI_STATE_ACTIVE, ATSPI_STATE_VISIBLE, ATSPI_STATE_SHOWING, ATSPI_STATE_ENABLED,
                      ATSPI_STATE_SENSITIVE};
        win.children = children;
        auto *winNode = atspiHarness().make(std::move(win));

        FakeNode app;
        app.role = ATSPI_ROLE_APPLICATION;
        app.roleName = QStringLiteral("application");
        app.toolkit = toolkit;
        app.pid = static_cast<guint>(m_pid);
        app.path = "/app/1";
        app.children = {winNode};
        auto *appNode = atspiHarness().make(std::move(app));

        FakeNode desk;
        desk.role = ATSPI_ROLE_DESKTOP_FRAME;
        desk.roleName = QStringLiteral("desktop frame");
        desk.path = "/desktop";
        desk.children = {appNode};
        atspiHarness().desktop = atspiHarness().make(std::move(desk));
    }

    void writeFakeState(const QJsonObject &active, const QJsonArray &clients, const QJsonArray &monitors,
                        const QJsonObject &evalBehavior = {}) {
        QJsonObject state{
            {"active", active},
            {"clients", clients},
            {"monitors", monitors},
            {"evalBehavior", evalBehavior},
        };
        QVERIFY(writeFile(m_stateFile, QJsonDocument(state).toJson(QJsonDocument::Compact)));
        QVERIFY(writeFile(m_evalLogFile, {}));
    }

    QJsonObject readFakeState() const {
        return QJsonDocument::fromJson(readFile(m_stateFile)).object();
    }

    QStringList readEvalLog() const {
        const auto raw = QString::fromUtf8(readFile(m_evalLogFile));
        if (raw.isEmpty())
            return {};
        QStringList out;
        for (const auto &line : raw.split(QStringLiteral("\n---EVAL---\n"), Qt::SkipEmptyParts))
            out.append(line.trimmed());
        return out;
    }

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        m_sleeper.start(QStringLiteral("/usr/bin/cat"));
        QVERIFY(running(m_sleeper));
        m_pid = m_sleeper.processId();
        QVERIFY(m_pid > 1);
        const auto proc = WindowDriver::verifyProcess(m_pid);
        QVERIFY(proc.valid);
        m_exe = proc.executable;
        m_startTime = proc.startTime;

        m_binDir = m_dir.filePath(QStringLiteral("bin"));
        m_stateFile = m_dir.filePath(QStringLiteral("state.json"));
        m_evalLogFile = m_dir.filePath(QStringLiteral("eval.log"));
        QVERIFY(QDir().mkpath(m_binDir));

        const QByteArray fakeHyprctlScript = R"PY(#!/usr/bin/python3
import json, os, re, subprocess, sys

state_path = os.environ["HEXPERT_FAKE_HYPR_STATE"]
eval_log = os.environ["HEXPERT_FAKE_HYPR_LOG"]

def load_state():
    with open(state_path, "r", encoding="utf-8") as f:
        return json.load(f)

def save_state(state):
    with open(state_path, "w", encoding="utf-8") as f:
        json.dump(state, f)

args = sys.argv[1:]
if len(args) >= 2 and args[0] == "-j":
    st = load_state()
    if args[1] == "activewindow":
        print(json.dumps(st["active"]))
        sys.exit(0)
    if args[1] == "clients":
        print(json.dumps(st["clients"]))
        sys.exit(0)
    if args[1] == "monitors":
        print(json.dumps(st["monitors"]))
        sys.exit(0)
    sys.exit(1)

if len(args) >= 2 and args[0] == "eval":
    code = args[1]
    with open(eval_log, "a", encoding="utf-8") as f:
        f.write(code + "\n---EVAL---\n")
    # Syntax-check every generated Lua snippet with luac when available.
    if os.path.exists("/usr/bin/luac"):
        chk = subprocess.run(["/usr/bin/luac", "-p", "-"], input=code.encode("utf-8"),
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if chk.returncode != 0:
            sys.stderr.write("Lua syntax error: " + chk.stderr.decode("utf-8", "replace"))
            sys.exit(1)
    st = load_state()
    beh = st.get("evalBehavior", {})
    if beh.get("failEval"):
        sys.stderr.write(beh.get("failMessage", "lua assertion failed"))
        sys.exit(1)
    if beh.get("nonOkOutput"):
        print(beh["nonOkOutput"])
        sys.exit(0)

    active = st["active"]
    clients = st["clients"]

    # Simulate exact Hyprland 0.57 Lua state transitions for our fixed templates.
    def update_client(win):
        for i, c in enumerate(clients):
            if c.get("address") == win.get("address"):
                clients[i] = dict(win)

    if "hl.dsp.window.float" in code and "action = 'disable'" in code and "rollback" not in code:
        active["floating"] = False
    elif "hl.dsp.window.float" in code and "action = 'enable'" in code:
        active["floating"] = True

    if "hl.dsp.window.move" in code and "workspace =" in code and "rollback" not in code:
        ws_m = re.search(r'workspace\s*=\s*"([^"]+)"', code)
        if ws_m:
            ws_name = ws_m.group(1)
            active["workspace"] = {"id": int(ws_name) if ws_name.isdigit() else 1, "name": ws_name, "address": ws_name, "type": "regular"}
            for m in st["monitors"]:
                if m.get("activeWorkspace", {}).get("address") == ws_name or m.get("activeWorkspace", {}).get("name") == ws_name:
                    active["monitor"] = m["id"]
                    break
    elif "hl.dsp.window.move" in code and "monitor =" in code:
        mon_m = re.search(r'monitor\s*=\s*"([^"]+)"', code)
        if mon_m:
            mon_name = mon_m.group(1)
            for m in st["monitors"]:
                if m.get("name") == mon_name:
                    active["monitor"] = m["id"]
                    active["workspace"] = m.get("activeWorkspace", active.get("workspace", {}))
                    break

    resize_matches = list(re.finditer(r'hl\.dsp\.window\.resize\(\{\s*x\s*=\s*(-?\d+)\s*,\s*y\s*=\s*(-?\d+)\s*,\s*relative\s*=\s*false', code))
    move_matches = list(re.finditer(r'hl\.dsp\.window\.move\(\{\s*x\s*=\s*(-?\d+)\s*,\s*y\s*=\s*(-?\d+)\s*,\s*relative\s*=\s*false', code))

    if resize_matches:
        rm = resize_matches[-1]
        active["size"] = [int(rm.group(1)), int(rm.group(2))]
    if move_matches:
        mm = move_matches[-1]
        active["at"] = [int(mm.group(1)), int(mm.group(2))]

    if beh.get("clampSizeOnce"):
        active["size"] = beh["clampSizeOnce"]
        beh["clampSizeOnce"] = None
    if beh.get("clampPosOnce"):
        active["at"] = beh["clampPosOnce"]
        beh["clampPosOnce"] = None
    if beh.get("switchFocusAfterEval"):
        st["active"] = beh["switchFocusAfterEval"]
        beh["switchFocusAfterEval"] = None
    else:
        st["active"] = active
        update_client(active)

    st["evalBehavior"] = beh
    save_state(st)
    print("ok")
    sys.exit(0)

sys.exit(1)
)PY";
        QVERIFY(writeFile(m_binDir + QStringLiteral("/hyprctl"), fakeHyprctlScript, 0755));

        m_env.set("PATH", m_binDir.toUtf8());
        m_env.set("HYPRLAND_INSTANCE_SIGNATURE", "isolated-windowframe-test");
        m_env.set("HEXPERT_FAKE_HYPR_STATE", m_stateFile.toUtf8());
        m_env.set("HEXPERT_FAKE_HYPR_LOG", m_evalLogFile.toUtf8());
        m_env.unset("WAYLAND_DISPLAY");
    }

    void cleanupTestCase() {
        atspiHarness().clear();
        m_sleeper.kill();
        m_sleeper.waitForFinished(2000);
    }

    void rejectsInvalidFrameArguments() {
        const auto win = baseWindow();
        const auto mon = makeMonitor(0, QStringLiteral("DP-1"), 0, 0, 1920, 1080);
        writeFakeState(win, QJsonArray{win}, QJsonArray{mon});
        setupAtspiTree(win[QStringLiteral("title")].toString());

        const QList<QJsonObject> badArgs = {
            {},
            {{"x", 100}, {"y", 100}, {"width", 500}},
            {{"x", 100}, {"y", 100}, {"height", 500}},
            {{"x", QStringLiteral("100")}, {"y", 100}, {"width", 500}, {"height", 400}},
            {{"x", true}, {"y", 100}, {"width", 500}, {"height", 400}},
            {{"x", QJsonValue::Null}, {"y", 100}, {"width", 500}, {"height", 400}},
            {{"x", 100}, {"y", 100}, {"width", 99}, {"height", 400}},
            {{"x", 100}, {"y", 100}, {"width", 99.9}, {"height", 400}},
            {{"x", 100}, {"y", 100}, {"width", 500}, {"height", 99}},
            {{"x", 100}, {"y", 100}, {"width", 0}, {"height", 400}},
            {{"x", 100}, {"y", 100}, {"width", -200}, {"height", 400}},
            {{"x", 40000}, {"y", 100}, {"width", 500}, {"height", 400}},
            {{"x", -40000}, {"y", 100}, {"width", 500}, {"height", 400}},
            {{"x", 100}, {"y", 40000}, {"width", 500}, {"height", 400}},
            {{"x", 100}, {"y", 100}, {"width", 40000}, {"height", 400}},
            {{"x", 100}, {"y", 100}, {"width", 500}, {"height", 1e30}},
            {{"x", 100}, {"y", 100}, {"width", 500}, {"height", 400}, {"window_id", 42}},
            {{"x", 100}, {"y", 100}, {"width", 500}, {"height", 400}, {"window_id", QStringLiteral("spoofed-id")}},
        };
        for (const auto &args : badArgs) {
            const auto res = WindowFrame::perform(win, args);
            QVERIFY2(res.contains(QStringLiteral("error")), qPrintable(QJsonDocument(args).toJson(QJsonDocument::Compact)));
            QVERIFY(!res[QStringLiteral("ok")].toBool());
        }
        QVERIFY(readEvalLog().isEmpty());
    }

    void rejectsProtectedTerminalXWaylandUnpinnedAndSpoofedWindows() {
        const auto mon = makeMonitor(0, QStringLiteral("DP-1"), 0, 0, 1920, 1080);
        const QJsonObject validArgs{{"x", 100}, {"y", 100}, {"width", 500}, {"height", 400}};

        for (const auto &cls : {QStringLiteral("Bitwarden"), QStringLiteral("org.keepassxc.KeePassXC"),
                                QStringLiteral("1Password"), QStringLiteral("polkit-gnome-authentication-agent-1"),
                                QStringLiteral("hexpert"), QStringLiteral("hyprlock")}) {
            auto w = baseWindow(cls, QStringLiteral("Vault"));
            writeFakeState(w, QJsonArray{w}, QJsonArray{mon});
            const auto res = WindowFrame::perform(w, validArgs);
            QVERIFY2(res[QStringLiteral("error")].toString().contains(QStringLiteral("Protected")), qPrintable(cls));
        }

        for (const auto &cls : {QStringLiteral("Alacritty"), QStringLiteral("com.mitchellh.ghostty"),
                                QStringLiteral("kitty"), QStringLiteral("foot")}) {
            auto w = baseWindow(cls, QStringLiteral("Shell"));
            writeFakeState(w, QJsonArray{w}, QJsonArray{mon});
            const auto res = WindowFrame::perform(w, validArgs);
            QVERIFY2(res[QStringLiteral("error")].toString().contains(QStringLiteral("Terminal")), qPrintable(cls));
        }

        auto secretTitle = baseWindow(QStringLiteral("org.example.Notes"), QStringLiteral("Enter Password"));
        writeFakeState(secretTitle, QJsonArray{secretTitle}, QJsonArray{mon});
        QVERIFY(WindowFrame::perform(secretTitle, validArgs)[QStringLiteral("error")]
                    .toString()
                    .contains(QStringLiteral("Protected")));

        auto xw = baseWindow();
        xw[QStringLiteral("xwayland")] = true;
        writeFakeState(xw, QJsonArray{xw}, QJsonArray{mon});
        QVERIFY(WindowFrame::perform(xw, validArgs)[QStringLiteral("error")]
                    .toString()
                    .contains(QStringLiteral("XWayland")));

        auto missingExe = baseWindow();
        missingExe.remove(QStringLiteral("executable"));
        writeFakeState(missingExe, QJsonArray{missingExe}, QJsonArray{mon});
        QVERIFY(WindowFrame::perform(missingExe, validArgs)[QStringLiteral("error")]
                    .toString()
                    .contains(QStringLiteral("executable")));

        auto wrongExe = baseWindow();
        wrongExe[QStringLiteral("executable")] = QStringLiteral("/usr/bin/false");
        writeFakeState(wrongExe, QJsonArray{wrongExe}, QJsonArray{mon});
        // Untrusted arguments must never override pinned executable/start_time.
        auto argsWithOverride = validArgs;
        argsWithOverride.insert(QStringLiteral("executable"), m_exe);
        argsWithOverride.insert(QStringLiteral("start_time"), m_startTime);
        QVERIFY(WindowFrame::perform(wrongExe, argsWithOverride)[QStringLiteral("error")]
                    .toString()
                    .contains(QStringLiteral("executable")));

        auto wrongStart = baseWindow();
        wrongStart[QStringLiteral("start_time")] = m_startTime + 1;
        writeFakeState(wrongStart, QJsonArray{wrongStart}, QJsonArray{mon});
        QVERIFY(WindowFrame::perform(wrongStart, validArgs)[QStringLiteral("error")]
                    .toString()
                    .contains(QStringLiteral("restarted")));

        auto forgedId = baseWindow();
        forgedId[QStringLiteral("window_id")] = QStringLiteral("forged-window-id");
        writeFakeState(baseWindow(), QJsonArray{baseWindow()}, QJsonArray{mon});
        QVERIFY(WindowFrame::perform(forgedId, validArgs)[QStringLiteral("error")]
                    .toString()
                    .contains(QStringLiteral("window_id")));

        {
            ScopedEnv offlineEnv;
            offlineEnv.unset("HYPRLAND_INSTANCE_SIGNATURE");
            const auto res = WindowFrame::perform(baseWindow(), validArgs);
            QVERIFY(res[QStringLiteral("error")].toString().contains(QStringLiteral("Hyprland")));
        }

        QVERIFY(readEvalLog().isEmpty());
    }

    void rejectsPasswordFieldsTerminalsAndAmbiguousIdentity() {
        const auto win = baseWindow();
        const auto mon = makeMonitor(0, QStringLiteral("DP-1"), 0, 0, 1920, 1080);
        const QJsonObject validArgs{{"x", 200}, {"y", 160}, {"width", 700}, {"height", 500}};

        // Visible password role blocks frame mutation.
        writeFakeState(win, QJsonArray{win}, QJsonArray{mon});
        {
            atspiHarness().clear();
            FakeNode pw;
            pw.role = ATSPI_ROLE_PASSWORD_TEXT;
            pw.roleName = QStringLiteral("password text");
            pw.name = QStringLiteral("Passphrase");
            pw.pid = static_cast<guint>(m_pid);
            pw.path = "/pw/1";
            pw.states = {ATSPI_STATE_VISIBLE, ATSPI_STATE_SHOWING, ATSPI_STATE_ENABLED, ATSPI_STATE_SENSITIVE,
                         ATSPI_STATE_EDITABLE};
            pw.hasText = true;
            pw.hasEditable = true;
            auto *pwNode = atspiHarness().make(std::move(pw));
            // Attach to window directly without clearing harness.
            FakeNode frame;
            frame.role = ATSPI_ROLE_FRAME;
            frame.roleName = QStringLiteral("frame");
            frame.name = win[QStringLiteral("title")].toString();
            frame.pid = static_cast<guint>(m_pid);
            frame.path = "/win/1";
            frame.states = {ATSPI_STATE_ACTIVE, ATSPI_STATE_VISIBLE, ATSPI_STATE_SHOWING, ATSPI_STATE_ENABLED,
                            ATSPI_STATE_SENSITIVE};
            frame.children = {pwNode};
            auto *winNode = atspiHarness().make(std::move(frame));
            FakeNode app;
            app.role = ATSPI_ROLE_APPLICATION;
            app.roleName = QStringLiteral("application");
            app.toolkit = QStringLiteral("qt");
            app.pid = static_cast<guint>(m_pid);
            app.path = "/app/1";
            app.children = {winNode};
            auto *appNode = atspiHarness().make(std::move(app));
            FakeNode desk;
            desk.role = ATSPI_ROLE_DESKTOP_FRAME;
            desk.path = "/desktop";
            desk.children = {appNode};
            atspiHarness().desktop = atspiHarness().make(std::move(desk));

            const auto res = WindowFrame::perform(win, validArgs);
            QVERIFY2(res[QStringLiteral("error")].toString().contains(QStringLiteral("password")),
                     qPrintable(res[QStringLiteral("error")].toString()));
            QVERIFY(readEvalLog().isEmpty());
        }

        // Visible GTK masked single-line entry blocks frame mutation.
        writeFakeState(win, QJsonArray{win}, QJsonArray{mon});
        {
            atspiHarness().clear();
            FakeNode gtkEntry;
            gtkEntry.role = ATSPI_ROLE_ENTRY;
            gtkEntry.roleName = QStringLiteral("entry");
            gtkEntry.name = QStringLiteral("Secret");
            gtkEntry.pid = static_cast<guint>(m_pid);
            gtkEntry.path = "/gtk/entry/1";
            gtkEntry.states = {ATSPI_STATE_VISIBLE, ATSPI_STATE_SHOWING, ATSPI_STATE_ENABLED, ATSPI_STATE_SENSITIVE,
                               ATSPI_STATE_EDITABLE, ATSPI_STATE_SINGLE_LINE};
            gtkEntry.hasText = true;
            gtkEntry.hasEditable = true;
            auto *entryNode = atspiHarness().make(std::move(gtkEntry));
            FakeNode frame;
            frame.role = ATSPI_ROLE_FRAME;
            frame.roleName = QStringLiteral("frame");
            frame.name = win[QStringLiteral("title")].toString();
            frame.pid = static_cast<guint>(m_pid);
            frame.path = "/win/1";
            frame.states = {ATSPI_STATE_ACTIVE, ATSPI_STATE_VISIBLE, ATSPI_STATE_SHOWING, ATSPI_STATE_ENABLED,
                            ATSPI_STATE_SENSITIVE};
            frame.children = {entryNode};
            auto *winNode = atspiHarness().make(std::move(frame));
            FakeNode app;
            app.role = ATSPI_ROLE_APPLICATION;
            app.roleName = QStringLiteral("application");
            app.toolkit = QStringLiteral("gtk");
            app.pid = static_cast<guint>(m_pid);
            app.path = "/app/1";
            app.children = {winNode};
            auto *appNode = atspiHarness().make(std::move(app));
            FakeNode desk;
            desk.role = ATSPI_ROLE_DESKTOP_FRAME;
            desk.path = "/desktop";
            desk.children = {appNode};
            atspiHarness().desktop = atspiHarness().make(std::move(desk));

            const auto res = WindowFrame::perform(win, validArgs);
            QVERIFY2(res[QStringLiteral("error")].toString().contains(QStringLiteral("password")),
                     qPrintable(res[QStringLiteral("error")].toString()));
            QVERIFY(readEvalLog().isEmpty());
        }

        // Visible embedded terminal control blocks frame mutation.
        writeFakeState(win, QJsonArray{win}, QJsonArray{mon});
        {
            atspiHarness().clear();
            FakeNode term;
            term.role = ATSPI_ROLE_TERMINAL;
            term.roleName = QStringLiteral("terminal");
            term.pid = static_cast<guint>(m_pid);
            term.path = "/term/1";
            term.states = {ATSPI_STATE_VISIBLE, ATSPI_STATE_SHOWING, ATSPI_STATE_ENABLED, ATSPI_STATE_SENSITIVE};
            auto *termNode = atspiHarness().make(std::move(term));
            FakeNode frame;
            frame.role = ATSPI_ROLE_FRAME;
            frame.roleName = QStringLiteral("frame");
            frame.name = win[QStringLiteral("title")].toString();
            frame.pid = static_cast<guint>(m_pid);
            frame.path = "/win/1";
            frame.states = {ATSPI_STATE_ACTIVE, ATSPI_STATE_VISIBLE, ATSPI_STATE_SHOWING, ATSPI_STATE_ENABLED,
                            ATSPI_STATE_SENSITIVE};
            frame.children = {termNode};
            auto *winNode = atspiHarness().make(std::move(frame));
            FakeNode app;
            app.role = ATSPI_ROLE_APPLICATION;
            app.toolkit = QStringLiteral("qt");
            app.pid = static_cast<guint>(m_pid);
            app.path = "/app/1";
            app.children = {winNode};
            auto *appNode = atspiHarness().make(std::move(app));
            FakeNode desk;
            desk.role = ATSPI_ROLE_DESKTOP_FRAME;
            desk.path = "/desktop";
            desk.children = {appNode};
            atspiHarness().desktop = atspiHarness().make(std::move(desk));

            const auto res = WindowFrame::perform(win, validArgs);
            QVERIFY2(res[QStringLiteral("error")].toString().contains(QStringLiteral("terminal")),
                     qPrintable(res[QStringLiteral("error")].toString()));
            QVERIFY(readEvalLog().isEmpty());
        }

        // Ambiguous identity: two mapped clients share class+title without stableId.
        auto noStableA = baseWindow(QStringLiteral("org.example.Notes"), QStringLiteral("Shared"),
                                    QStringLiteral("0x101"), QString{});
        noStableA.remove(QStringLiteral("stableId"));
        noStableA[QStringLiteral("window_id")] = WindowDriver::windowId(noStableA, m_startTime);
        auto noStableB = baseWindow(QStringLiteral("org.example.Notes"), QStringLiteral("Shared"),
                                    QStringLiteral("0x102"), QString{});
        noStableB.remove(QStringLiteral("stableId"));
        writeFakeState(noStableA, QJsonArray{noStableA, noStableB}, QJsonArray{mon});
        setupAtspiTree(QStringLiteral("Shared"));

        const auto ambigRes = WindowFrame::perform(noStableA, validArgs);
        QVERIFY2(ambigRes[QStringLiteral("error")].toString().contains(QStringLiteral("ambiguous")),
                 qPrintable(ambigRes[QStringLiteral("error")].toString()));
        QVERIFY(readEvalLog().isEmpty());
    }

    void rejectsUnsupportedWindowStates() {
        const auto mon = makeMonitor(0, QStringLiteral("DP-1"), 0, 0, 1920, 1080);
        const QJsonObject validArgs{{"x", 200}, {"y", 160}, {"width", 700}, {"height", 500}};

        auto checkRejected = [&](QJsonObject w, const char *label) {
            writeFakeState(w, QJsonArray{w}, QJsonArray{mon});
            setupAtspiTree(w[QStringLiteral("title")].toString());
            const auto res = WindowFrame::perform(w, validArgs);
            QVERIFY2(res.contains(QStringLiteral("error")), label);
            QVERIFY2(!res[QStringLiteral("ok")].toBool(), label);
            QVERIFY2(readEvalLog().isEmpty(), label);
        };

        auto pinned = baseWindow();
        pinned[QStringLiteral("pinned")] = true;
        checkRejected(pinned, "pinned");

        auto fsMaximized = baseWindow();
        fsMaximized[QStringLiteral("fullscreen")] = 1;
        checkRejected(fsMaximized, "fullscreen=1");

        auto fsFull = baseWindow();
        fsFull[QStringLiteral("fullscreen")] = 2;
        checkRejected(fsFull, "fullscreen=2");

        auto fsBool = baseWindow();
        fsBool[QStringLiteral("fullscreen")] = true;
        checkRejected(fsBool, "fullscreen=true");

        auto fsClient = baseWindow();
        fsClient[QStringLiteral("fullscreenClient")] = 2;
        checkRejected(fsClient, "fullscreenClient=2");

        auto pinFs = baseWindow();
        pinFs[QStringLiteral("pinFullscreened")] = true;
        checkRejected(pinFs, "pinFullscreened=true");

        auto grouped = baseWindow();
        grouped[QStringLiteral("grouped")] = QJsonArray{QStringLiteral("0x55a605f68c30"), QStringLiteral("0x999")};
        checkRejected(grouped, "grouped");

        auto swallowing = baseWindow();
        swallowing[QStringLiteral("swallowing")] = QStringLiteral("0x999");
        checkRejected(swallowing, "swallowing");

        auto specialWs = baseWindow();
        specialWs[QStringLiteral("workspace")] = QJsonObject{
            {"id", -98}, {"name", QStringLiteral("special:scratchpad")},
            {"address", QStringLiteral("special:scratchpad")}, {"type", QStringLiteral("special")}};
        checkRejected(specialWs, "special workspace");

        auto missingFloat = baseWindow();
        missingFloat.remove(QStringLiteral("floating"));
        checkRejected(missingFloat, "missing floating");

        auto missingPinned = baseWindow();
        missingPinned.remove(QStringLiteral("pinned"));
        checkRejected(missingPinned, "missing pinned");

        auto missingFullscreen = baseWindow();
        missingFullscreen.remove(QStringLiteral("fullscreen"));
        checkRejected(missingFullscreen, "missing fullscreen");
    }

    void validatesUsableMonitorBoundsWithScaleTransformAndReserved() {
        const auto win = baseWindow();
        setupAtspiTree(win[QStringLiteral("title")].toString());

        // Scaled 2560x1440 @ 1.5x -> logical 1707x960; reserved [10, 32, 20, 48] -> usable x:[10, 1687], y:[32, 912].
        const auto scaledMon = makeMonitor(0, QStringLiteral("DP-1"), 0, 0, 2560, 1440, 1.5, 0,
                                           QJsonArray{10, 32, 20, 48});
        writeFakeState(win, QJsonArray{win}, QJsonArray{scaledMon});

        // Overlaps top reserved bar (y=20 < 32).
        QVERIFY(WindowFrame::perform(win, {{"x", 100}, {"y", 20}, {"width", 600}, {"height", 400}})
                    .contains(QStringLiteral("error")));
        // Overlaps left reserved area (x=5 < 10).
        QVERIFY(WindowFrame::perform(win, {{"x", 5}, {"y", 50}, {"width", 600}, {"height", 400}})
                    .contains(QStringLiteral("error")));
        // Overlaps right reserved / exceeds scaled logical width (1000+700=1700 > 1687).
        QVERIFY(WindowFrame::perform(win, {{"x", 1000}, {"y", 50}, {"width", 700}, {"height", 400}})
                    .contains(QStringLiteral("error")));
        // Overlaps bottom reserved area (500+420=920 > 912).
        QVERIFY(WindowFrame::perform(win, {{"x", 100}, {"y", 500}, {"width", 600}, {"height", 420}})
                    .contains(QStringLiteral("error")));
        QVERIFY(readEvalLog().isEmpty());

        // Exact usable bounds fit cleanly!
        const auto fitRes = WindowFrame::perform(win, {{"x", 10}, {"y", 32}, {"width", 1677}, {"height", 880}});
        QVERIFY2(fitRes[QStringLiteral("ok")].toBool(), qPrintable(fitRes[QStringLiteral("error")].toString()));

        // Rotated portrait monitor (transform=1 swaps 1920x1080 -> logical 1080x1920) at negative x=-1080.
        auto rotatedWin = baseWindow();
        rotatedWin[QStringLiteral("monitor")] = 1;
        rotatedWin[QStringLiteral("at")] = QJsonArray{-900, 100};
        const auto portraitMon = makeMonitor(1, QStringLiteral("DP-2"), -1080, 0, 1920, 1080, 1.0, 1,
                                             QJsonArray{0, 30, 0, 0});
        writeFakeState(rotatedWin, QJsonArray{rotatedWin}, QJsonArray{scaledMon, portraitMon});

        // Rejects width assuming unrotated landscape (1200 > 1080).
        QVERIFY(WindowFrame::perform(rotatedWin, {{"x", -1000}, {"y", 100}, {"width", 1200}, {"height", 500}})
                    .contains(QStringLiteral("error")));
        // Rejects straddling across DP-2 (-1080..0) and DP-1 (0..1707).
        QVERIFY(WindowFrame::perform(rotatedWin, {{"x", -200}, {"y", 100}, {"width", 500}, {"height", 400}})
                    .contains(QStringLiteral("error")));
        // Accepts valid portrait frame in negative desktop x coords.
        const auto portRes = WindowFrame::perform(
            rotatedWin, {{"x", -1000}, {"y", 100}, {"width", 900}, {"height", 1400}});
        QVERIFY2(portRes[QStringLiteral("ok")].toBool(), qPrintable(portRes[QStringLiteral("error")].toString()));
        QCOMPARE(portRes[QStringLiteral("monitor")].toString(), QStringLiteral("DP-2"));

        // Disabled / DPMS-off / mirrored monitors cannot be targeted.
        const auto disabledMon = makeMonitor(2, QStringLiteral("HDMI-1"), 2000, 0, 1920, 1080, 1.0, 0,
                                             QJsonArray{0, 0, 0, 0}, true);
        const auto dpmsOffMon = makeMonitor(3, QStringLiteral("HDMI-2"), 4000, 0, 1920, 1080, 1.0, 0,
                                            QJsonArray{0, 0, 0, 0}, false, false);
        const auto mirrorMon = makeMonitor(4, QStringLiteral("HDMI-3"), 6000, 0, 1920, 1080, 1.0, 0,
                                           QJsonArray{0, 0, 0, 0}, false, true, QStringLiteral("DP-1"));
        writeFakeState(win, QJsonArray{win}, QJsonArray{scaledMon, disabledMon, dpmsOffMon, mirrorMon});
        QVERIFY(WindowFrame::perform(win, {{"x", 2100}, {"y", 100}, {"width", 600}, {"height", 400}})
                    .contains(QStringLiteral("error")));
        QVERIFY(WindowFrame::perform(win, {{"x", 4100}, {"y", 100}, {"width", 600}, {"height", 400}})
                    .contains(QStringLiteral("error")));
        QVERIFY(WindowFrame::perform(win, {{"x", 6100}, {"y", 100}, {"width", 600}, {"height", 400}})
                    .contains(QStringLiteral("error")));

        // Overlapping monitors produce ambiguous target -> fail closed.
        const auto overlapMon = makeMonitor(5, QStringLiteral("DP-OVERLAP"), 0, 0, 1920, 1080);
        writeFakeState(win, QJsonArray{win}, QJsonArray{scaledMon, overlapMon});
        const auto overlapRes = WindowFrame::perform(win, {{"x", 100}, {"y", 100}, {"width", 600}, {"height", 400}});
        QVERIFY(overlapRes[QStringLiteral("error")].toString().contains(QStringLiteral("multiple")));
    }

    void movesAndResizesFloatingTiledAndCrossMonitorWithExactLua() {
        const auto mon0 = makeMonitor(0, QStringLiteral("DP-1"), 0, 0, 1920, 1080, 1.0, 0, QJsonArray{0, 32, 0, 0});
        const auto mon1 = makeMonitor(1, QStringLiteral("DP-2"), 1920, 0, 1920, 1080, 1.0, 0, QJsonArray{0, 32, 0, 0});

        // 1. Already-floating window: no float dispatch, resize BEFORE move, exact target assertions, safe escaping.
        auto floatingWin = baseWindow(QStringLiteral("org.example.Notes"),
                                      QStringLiteral("Draft \"quote\" \\ 'single' ; os.execute('id')"));
        floatingWin[QStringLiteral("floating")] = true;
        writeFakeState(floatingWin, QJsonArray{floatingWin}, QJsonArray{mon0, mon1});
        setupAtspiTree(floatingWin[QStringLiteral("title")].toString());

        const auto floatRes = WindowFrame::perform(
            floatingWin, {{"x", 240}, {"y", 180}, {"width", 900}, {"height", 620}});
        QVERIFY2(floatRes[QStringLiteral("ok")].toBool(), qPrintable(floatRes[QStringLiteral("error")].toString()));
        QCOMPARE(floatRes[QStringLiteral("floating")].toBool(), true);
        QCOMPARE(floatRes[QStringLiteral("floated")].toBool(), false);
        QCOMPARE(floatRes[QStringLiteral("monitor")].toString(), QStringLiteral("DP-1"));
        const auto frameObj = floatRes[QStringLiteral("frame")].toObject();
        QCOMPARE(frameObj[QStringLiteral("x")].toInt(), 240);
        QCOMPARE(frameObj[QStringLiteral("y")].toInt(), 180);
        QCOMPARE(frameObj[QStringLiteral("width")].toInt(), 900);
        QCOMPARE(frameObj[QStringLiteral("height")].toInt(), 620);

        const auto floatLogs = readEvalLog();
        QCOMPARE(floatLogs.size(), 1);
        const QString &lua = floatLogs[0];
        QVERIFY(lua.contains(QStringLiteral("hl.get_window('address:0x55a605f68c30')")));
        QVERIFY(lua.contains(QStringLiteral("hl.get_active_window()")));
        QVERIFY(lua.contains(QStringLiteral("w == a")));
        QVERIFY(lua.contains(QStringLiteral("w.stable_id ==")));
        QVERIFY(!lua.contains(QStringLiteral("hl.dsp.window.float")));
        QVERIFY(!lua.contains(QStringLiteral("os.execute('id')"))); // raw unescaped quote/parens must not appear
        QVERIFY(!lua.contains(QStringLiteral("hl.dsp.exec")));
        QVERIFY(!lua.contains(QStringLiteral("hl.dsp.cursor")));
        QVERIFY(!lua.contains(QStringLiteral("send_shortcut")));
        const int resizeIdx = lua.indexOf(QStringLiteral("hl.dsp.window.resize({ x = 900, y = 620, relative = false, window = w })"));
        const int moveIdx = lua.indexOf(QStringLiteral("hl.dsp.window.move({ x = 240, y = 180, relative = false, window = w })"));
        QVERIFY(resizeIdx > 0);
        QVERIFY(moveIdx > resizeIdx);

        // 2. Tiled window already at exact requested frame: does NOT float and runs zero evals!
        auto tiledSame = baseWindow();
        tiledSame[QStringLiteral("floating")] = false;
        tiledSame[QStringLiteral("at")] = QJsonArray{120, 140};
        tiledSame[QStringLiteral("size")] = QJsonArray{640, 480};
        writeFakeState(tiledSame, QJsonArray{tiledSame}, QJsonArray{mon0, mon1});
        setupAtspiTree(tiledSame[QStringLiteral("title")].toString());

        const auto noopRes = WindowFrame::perform(
            tiledSame, {{"x", 120}, {"y", 140}, {"width", 640}, {"height", 480}});
        QVERIFY2(noopRes[QStringLiteral("ok")].toBool(), qPrintable(noopRes[QStringLiteral("error")].toString()));
        QCOMPARE(noopRes[QStringLiteral("floating")].toBool(), false);
        QCOMPARE(noopRes[QStringLiteral("floated")].toBool(), false);
        QVERIFY(readEvalLog().isEmpty());

        // 3. Tiled window needing move/resize: floats with action='enable', resizes, moves.
        auto tiledWin = baseWindow();
        tiledWin[QStringLiteral("floating")] = false;
        writeFakeState(tiledWin, QJsonArray{tiledWin}, QJsonArray{mon0, mon1});
        setupAtspiTree(tiledWin[QStringLiteral("title")].toString());

        const auto tiledRes = WindowFrame::perform(
            tiledWin, {{"x", 300}, {"y", 200}, {"width", 800}, {"height", 550}});
        QVERIFY2(tiledRes[QStringLiteral("ok")].toBool(), qPrintable(tiledRes[QStringLiteral("error")].toString()));
        QCOMPARE(tiledRes[QStringLiteral("floating")].toBool(), true);
        QCOMPARE(tiledRes[QStringLiteral("floated")].toBool(), true);
        const auto tiledLogs = readEvalLog();
        QCOMPARE(tiledLogs.size(), 1);
        const int floatIdx = tiledLogs[0].indexOf(QStringLiteral("hl.dsp.window.float({ action = 'enable', window = w })"));
        const int tiledResizeIdx = tiledLogs[0].indexOf(QStringLiteral("hl.dsp.window.resize({ x = 800, y = 550, relative = false, window = w })"));
        const int tiledMoveIdx = tiledLogs[0].indexOf(QStringLiteral("hl.dsp.window.move({ x = 300, y = 200, relative = false, window = w })"));
        QVERIFY(floatIdx > 0);
        QVERIFY(tiledResizeIdx > floatIdx);
        QVERIFY(tiledMoveIdx > tiledResizeIdx);

        // 4. Cross-monitor move to DP-2.
        auto crossWin = baseWindow();
        crossWin[QStringLiteral("floating")] = true;
        writeFakeState(crossWin, QJsonArray{crossWin}, QJsonArray{mon0, mon1});
        setupAtspiTree(crossWin[QStringLiteral("title")].toString());

        const auto crossRes = WindowFrame::perform(
            crossWin, {{"x", 2020}, {"y", 100}, {"width", 800}, {"height", 600}});
        QVERIFY2(crossRes[QStringLiteral("ok")].toBool(), qPrintable(crossRes[QStringLiteral("error")].toString()));
        QCOMPARE(crossRes[QStringLiteral("monitor")].toString(), QStringLiteral("DP-2"));
        QCOMPARE(crossRes[QStringLiteral("frame")].toObject()[QStringLiteral("x")].toInt(), 2020);
        const auto crossLogs = readEvalLog();
        QCOMPARE(crossLogs.size(), 1);
        QVERIFY(crossLogs[0].contains(QStringLiteral("hl.dsp.window.move({ monitor = \"DP-2\", follow = true, window = w })")));

        // 5. Cross-monitor move blocked when target monitor has active special workspace.
        const auto mon1Special = makeMonitor(
            1, QStringLiteral("DP-2"), 1920, 0, 1920, 1080, 1.0, 0, QJsonArray{0, 32, 0, 0}, false, true,
            QStringLiteral("none"), QJsonObject{{"id", -98}, {"name", QStringLiteral("special:scratchpad")}});
        writeFakeState(crossWin, QJsonArray{crossWin}, QJsonArray{mon0, mon1Special});
        const auto blockedCross = WindowFrame::perform(
            crossWin, {{"x", 2020}, {"y", 100}, {"width", 800}, {"height", 600}});
        QVERIFY(blockedCross.contains(QStringLiteral("error")));
        QVERIFY(readEvalLog().isEmpty());
    }

    void handlesFocusDriftAndRollsBackOnVerificationFailure() {
        const auto mon = makeMonitor(0, QStringLiteral("DP-1"), 0, 0, 1920, 1080);

        // 1. Compositor eval failure (e.g. atomic focus assertion failed) returns error without extra rollback calls.
        auto w1 = baseWindow();
        writeFakeState(w1, QJsonArray{w1}, QJsonArray{mon}, {{"failEval", true}, {"failMessage", QStringLiteral("target changed")}});
        setupAtspiTree(w1[QStringLiteral("title")].toString());
        const auto evalFail = WindowFrame::perform(w1, {{"x", 200}, {"y", 200}, {"width", 700}, {"height", 500}});
        QVERIFY(evalFail.contains(QStringLiteral("error")));
        QCOMPARE(readEvalLog().size(), 1);

        // 2. Focus shifts to a DIFFERENT window right after eval: fail closed WITHOUT rolling back the newly active window!
        auto w2 = baseWindow();
        auto otherWin = baseWindow(QStringLiteral("org.example.Other"), QStringLiteral("Other Window"),
                                   QStringLiteral("0xdeadbeef"), QStringLiteral("99999999"));
        writeFakeState(w2, QJsonArray{w2, otherWin}, QJsonArray{mon}, {{"switchFocusAfterEval", otherWin}});
        setupAtspiTree(w2[QStringLiteral("title")].toString());
        const auto driftFail = WindowFrame::perform(w2, {{"x", 200}, {"y", 200}, {"width", 700}, {"height", 500}});
        QVERIFY(driftFail.contains(QStringLiteral("error")));
        // Only the initial eval ran — NO rollback eval was sent against otherWin.
        QCOMPARE(readEvalLog().size(), 1);

        // 3. Tiled window floated, then compositor/client clamped size away from requested -> guarded rollback unfloats it!
        auto wTiled = baseWindow();
        wTiled[QStringLiteral("floating")] = false;
        wTiled[QStringLiteral("at")] = QJsonArray{120, 140};
        wTiled[QStringLiteral("size")] = QJsonArray{640, 480};
        writeFakeState(wTiled, QJsonArray{wTiled}, QJsonArray{mon}, {{"clampSizeOnce", QJsonArray{500, 400}}});
        setupAtspiTree(wTiled[QStringLiteral("title")].toString());
        const auto clampTiled = WindowFrame::perform(wTiled, {{"x", 200}, {"y", 200}, {"width", 300}, {"height", 400}});
        QVERIFY(clampTiled.contains(QStringLiteral("error")));
        const auto clampTiledLogs = readEvalLog();
        QCOMPARE(clampTiledLogs.size(), 2);
        QVERIFY(clampTiledLogs[1].contains(QStringLiteral("hl.dsp.window.float({ action = 'disable', window = w })")));
        QCOMPARE(readFakeState()[QStringLiteral("active")].toObject()[QStringLiteral("floating")].toBool(), false);

        // 4. Floating window clamped -> guarded rollback restores original floating size and position!
        auto wFloat = baseWindow();
        wFloat[QStringLiteral("floating")] = true;
        wFloat[QStringLiteral("at")] = QJsonArray{120, 140};
        wFloat[QStringLiteral("size")] = QJsonArray{640, 480};
        writeFakeState(wFloat, QJsonArray{wFloat}, QJsonArray{mon}, {{"clampPosOnce", QJsonArray{900, 500}}});
        setupAtspiTree(wFloat[QStringLiteral("title")].toString());
        const auto clampFloat = WindowFrame::perform(wFloat, {{"x", 200}, {"y", 200}, {"width", 700}, {"height", 500}});
        QVERIFY(clampFloat.contains(QStringLiteral("error")));
        const auto clampFloatLogs = readEvalLog();
        QCOMPARE(clampFloatLogs.size(), 2);
        QVERIFY(clampFloatLogs[1].contains(QStringLiteral("hl.dsp.window.resize({ x = 640, y = 480, relative = false, window = w })")));
        QVERIFY(clampFloatLogs[1].contains(QStringLiteral("hl.dsp.window.move({ x = 120, y = 140, relative = false, window = w })")));
        const auto restoredActive = readFakeState()[QStringLiteral("active")].toObject();
        QCOMPARE(restoredActive[QStringLiteral("at")].toArray()[0].toInt(), 120);
        QCOMPARE(restoredActive[QStringLiteral("at")].toArray()[1].toInt(), 140);
        QCOMPARE(restoredActive[QStringLiteral("size")].toArray()[0].toInt(), 640);
        QCOMPARE(restoredActive[QStringLiteral("size")].toArray()[1].toInt(), 480);

        // 5. Cross-monitor move that fails geometry verification rolls back workspace and floating state!
        const auto mon1 = makeMonitor(1, QStringLiteral("DP-2"), 1920, 0, 1920, 1080);
        auto wCross = baseWindow();
        wCross[QStringLiteral("floating")] = false;
        wCross[QStringLiteral("at")] = QJsonArray{120, 140};
        wCross[QStringLiteral("size")] = QJsonArray{640, 480};
        writeFakeState(wCross, QJsonArray{wCross}, QJsonArray{mon, mon1}, {{"clampSizeOnce", QJsonArray{500, 500}}});
        setupAtspiTree(wCross[QStringLiteral("title")].toString());
        const auto crossFail = WindowFrame::perform(wCross, {{"x", 2020}, {"y", 100}, {"width", 800}, {"height", 600}});
        QVERIFY(crossFail.contains(QStringLiteral("error")));
        const auto crossFailLogs = readEvalLog();
        QCOMPARE(crossFailLogs.size(), 2);
        QVERIFY(crossFailLogs[1].contains(QStringLiteral("hl.dsp.window.move({ workspace = \"1\", follow = true, window = w })")));
        QVERIFY(crossFailLogs[1].contains(QStringLiteral("hl.dsp.window.float({ action = 'disable', window = w })")));
        const auto crossRestored = readFakeState()[QStringLiteral("active")].toObject();
        QCOMPARE(crossRestored[QStringLiteral("floating")].toBool(), false);
        QCOMPARE(crossRestored[QStringLiteral("monitor")].toInt(), 0);
    }
};

QTEST_GUILESS_MAIN(WindowFrameTest)
#include "windowframe_test.moc"
