// skqe_panel_query.dll -- SkQE's query + record view panel (id "skqe.query").
//
// Layout (WIREFRAMES.md part 2): a question bar with filter chips on top; the load
// order as a scope rail with issue badges and type facets on the left; the result
// in the middle with the record view ("how it got there") under it; an inspector
// (Refs / Files / Issues / Text) on the right; the changes tray at the bottom.
//
// All database work runs on one worker thread that owns a QueryData (SQLite + the
// dbq engine). The GUI thread only posts jobs and receives results queued back;
// host callbacks happen on the GUI thread only.
#include "skqe_panel_api.h"
#include "skqe_panel_t.h"
#include "query_data.h"
#include "query_results.h"
#include "sqlite3.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QEvent>
#include <QEventLoop>
#include <QFileInfo>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QStandardItemModel>
#include <QStringList>
#include <QTemporaryDir>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWidget>

#include <atomic>
#include <map>
#include <memory>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>

using skqe_panel::t;
using skqe::panel::FieldRow;
using skqe::panel::Inspect;
using skqe::panel::OpenResult;
using skqe::panel::QueryData;
using skqe::panel::RecordView;
using skqe::panel::Result;
using skqe::panel::ScopePlugin;
using skqe::panel::ResultEnv;
using skqe::panel::ListResultJson;
using skqe::panel::TimelineResultJson;
using skqe::panel::ErrorResultJson;
using skqe::panel::NonRowsResultJson;
using skqe::panel::ToPayload;
using skqe::panel::ValidateResultJson;

static const char *kPanelId = "skqe.query";
static const char *kVersion = "0.1.0";
static const int kMinSchema = 19, kMaxSchema = 19;
static const int kPage = 500;

namespace {

QString U(const std::string &s) { return QString::fromUtf8(s.data(), int(s.size())); }
std::string S(const QString &s) { const QByteArray b = s.toUtf8(); return std::string(b.constData(), size_t(b.size())); }

int writeReply(char *out, int cap, const char *s) {
    if (!out || cap <= 0) return 0;
    const int need = int(std::strlen(s)) + 1;
    if (need > cap) { std::snprintf(out, cap, "%d", need); return 3; }
    std::memcpy(out, s, size_t(need));
    return 0;
}

// One worker thread, one job queue. Jobs run in order; Cancel() interrupts the
// statement running now and drops queued asks.
class Worker {
public:
    Worker() : m_thread([this] { loop(); }) {}
    ~Worker() { stop(); }
    // sticky jobs (query.run / query.more) survive clearQueue(): each one must still answer or be cancelled by id.
    void post(std::function<void(QueryData &)> job, bool sticky = false) {
        { std::lock_guard<std::mutex> g(m_mu); m_jobs.push_back({std::move(job), sticky}); }
        m_cv.notify_one();
    }
    void interrupt() { m_data.Interrupt(); }
    void clearQueue() {
        std::lock_guard<std::mutex> g(m_mu);
        std::deque<Job> keep;
        for (auto &j : m_jobs) if (j.sticky) keep.push_back(std::move(j));
        m_jobs.swap(keep);
    }
    void stop() {
        {
            std::lock_guard<std::mutex> g(m_mu);
            if (m_stop) return;
            m_stop = true;
            m_jobs.clear();
        }
        m_data.Interrupt();
        m_cv.notify_one();
        if (m_thread.joinable()) m_thread.join();
    }
private:
    void loop() {
        for (;;) {
            std::function<void(QueryData &)> job;
            {
                std::unique_lock<std::mutex> lk(m_mu);
                m_cv.wait(lk, [this] { return m_stop || !m_jobs.empty(); });
                if (m_stop) break;
                job = std::move(m_jobs.front().fn);
                m_jobs.pop_front();
            }
            try { job(m_data); } catch (...) {}
        }
        m_data.Close();
    }
    QueryData m_data;
    std::mutex m_mu;
    std::condition_variable m_cv;
    struct Job { std::function<void(QueryData &)> fn; bool sticky = false; };
    std::deque<Job> m_jobs;
    bool m_stop = false;
    std::thread m_thread;   // last: starts after the members above exist
};

class QueryPanel : public QWidget {
    Q_OBJECT
public:
    QueryPanel(const SkqePanelHost &host, QWidget *parent) : QWidget(parent), m_host(host) {
        setObjectName(QStringLiteral("skqe.query.root"));
        buildUi();
        retranslate();
        QTimer::singleShot(0, this, [this] { openDatabases(); });
    }
    ~QueryPanel() override {
        if (m_buildPoll) m_buildPoll->stop();
        m_worker.stop();
    }

    // ---- host -> panel ---------------------------------------------------------
    int command(const QByteArray &verb, const QByteArray &json, char *out, int cap) {
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(json.isEmpty() ? QByteArray("{}") : json, &pe);
        const bool objOk = pe.error == QJsonParseError::NoError && doc.isObject();
        const QJsonObject o = doc.object();
        if (verb == "paths.changed") {
            openDatabases();
            return writeReply(out, cap, "{\"ok\":true}");
        }
        if (verb == "record.selected") {
            if (!objOk || !o.value(QLatin1String("plugin")).isString() || !o.value(QLatin1String("formid")).isString() ||
                o.value(QLatin1String("plugin")).toString().isEmpty() || o.value(QLatin1String("formid")).toString().isEmpty())
                return 2;
            const std::string plugin = S(o.value(QLatin1String("plugin")).toString());
            const std::string formid = S(o.value(QLatin1String("formid")).toString());
            QPointer<QueryPanel> self(this);
            m_worker.post([self, plugin, formid](QueryData &d) {
                const int64_t key = d.KeyOf(plugin, formid);
                QMetaObject::invokeMethod(qApp, [self, key, plugin, formid] {
                    if (!self) return;
                    if (key < 0) self->status(t("panel.skqe.query.status.no_record", "That record is not in this database: ") +
                                              U(plugin) + QLatin1Char(':') + U(formid));
                    else self->showRecord(key, true);
                }, Qt::QueuedConnection);
            });
            return writeReply(out, cap, "{\"ok\":true}");
        }
        if (verb == "query.run" || verb == "query.more" || verb == "query.cancel") return queryVerb(verb, o, objOk, out, cap);
        if (verb == "focus.query") {
            if (!objOk || !o.value(QLatin1String("text")).isString()) return 2;
            m_bar->setText(o.value(QLatin1String("text")).toString());
            m_bar->setFocus();
            return writeReply(out, cap, "{\"ok\":true}");
        }
        return 1;
    }

    // ---- selftest support (drives the panel through its own API) -------------------
    bool waitOpen(int ms) { return waitFor([this] { return m_opened; }, ms); }
    bool askAndWait(const QString &q, int ms) {
        const int before = m_answers;
        m_bar->setText(q);
        m_askButton->click();
        return waitFor([this, before] { return m_answers > before; }, ms);
    }
    bool openAndWait(int64_t key, int ms) {
        showRecord(key, true);
        const int gen = m_recGen;
        return waitFor([this, gen] { return m_recordShownGen == gen && m_inspectShownGen == gen; }, ms);
    }
    bool cancelTest(int ms) {
        const int before = m_answers;
        m_bar->setText(QStringLiteral("type:REFR"));
        m_askButton->click();
        m_cancelButton->click();
        // the cancelled ask must not show; the panel must be idle again
        const bool idle = waitFor([this] { return !m_busy; }, ms);
        return idle && m_answers == before;
    }
    // ---- selftest of the results contract: drives query.run / more / cancel through command() -----------------
    // Returns "" when everything passed, else the first problem. With fixtureDir set, also writes the fixture files.
    std::string resultsSelfTest(const QString &fixtureDir) {
        char reply[256];
        struct SinkGuard { bool &f; explicit SinkGuard(bool &x) : f(x) { f = true; } ~SinkGuard() { f = false; } } sink(m_testSink);
        std::set<QString> kindsSeen, statesSeen;
        auto noteCells = [&](const QJsonObject &o) {
            for (const auto &c : o.value(QLatin1String("columns")).toArray()) kindsSeen.insert(c.toObject().value(QLatin1String("kind")).toString());
            std::function<void(const QJsonValue &)> walk = [&](const QJsonValue &v) {
                if (!v.isObject()) return;
                const QJsonObject c = v.toObject();
                if (c.contains(QLatin1String("kind"))) kindsSeen.insert(c.value(QLatin1String("kind")).toString());
                if (c.contains(QLatin1String("state"))) statesSeen.insert(c.value(QLatin1String("state")).toString());
                for (const auto &it : c.value(QLatin1String("items")).toArray()) walk(it);
            };
            for (const auto &r : o.value(QLatin1String("rows")).toArray())
                for (const auto &c : r.toArray()) walk(c);
        };
        // sends a request and returns the result delivered for it ("" id check included)
        auto run = [&](const char *verb, const QString &id, const QString &extra, QJsonObject *res, std::string *err) -> bool {
            const size_t before = m_delivered.size();
            const QByteArray js = QStringLiteral("{\"request_id\":\"%1\"%2}").arg(id, extra).toUtf8();
            if (command(verb, js, reply, sizeof reply) != 0 || QByteArray(reply).indexOf("\"accepted\":true") < 0) {
                *err = std::string(verb) + " was not accepted at once";
                return false;
            }
            if (!waitDelivered(before + 1, 20000)) { *err = std::string(verb) + " " + S(id) + " was not answered in 20 s"; return false; }
            *res = QJsonDocument::fromJson(m_delivered.back()).object();
            const std::string v = ValidateResultJson(*res);
            if (!v.empty()) { *err = std::string(verb) + " " + S(id) + ": invalid result: " + v; return false; }
            if (res->value(QLatin1String("request_id")).toString() != id) { *err = "result echoes the wrong request_id"; return false; }
            noteCells(*res);
            return true;
        };
        std::string err;
        if (!openAndWait(0x801, 15000)) return "record Tiny.esm:000801 did not open";
        QJsonObject list, more, tl, tlAll, rec, bad, stale;
        // 1. a list; the first page is a fresh answer, the harness may answer show_result 1 (fallback shows it in the panel)
        if (!run("query.run", QStringLiteral("t-list"), QStringLiteral(",\"text\":\"type:WEAP\""), &list, &err)) return err;
        if (list.value(QLatin1String("layout")).toString() != QLatin1String("list") || list.value(QLatin1String("rows")).toArray().size() != 3 ||
            list.value(QLatin1String("total")).toInt() != 3 || list.contains(QLatin1String("next")) || list.value(QLatin1String("append")).toBool())
            return "type:WEAP list result has the wrong shape";
        if (list.value(QLatin1String("columns")).toArray().at(0).toObject().value(QLatin1String("kind")).toString() != QLatin1String("record"))
            return "the form column is not kind record";
        const QJsonObject c00 = list.value(QLatin1String("rows")).toArray().at(0).toArray().at(0).toObject();
        if (c00.value(QLatin1String("formid")).toString().isEmpty() || c00.value(QLatin1String("edid")).toString().isEmpty())
            return "a record cell has no formid/edid";
        // 2. paging: first page of 2, then query.more appends the rest; a stale cursor answers stale_cursor
        if (!run("query.run", QStringLiteral("t-page"), QStringLiteral(",\"text\":\"type:WEAP\",\"limit\":2"), &list, &err)) return err;
        if (list.value(QLatin1String("rows")).toArray().size() != 2 || !list.contains(QLatin1String("next"))) return "page 1 of 2 rows has no next cursor";
        const QString cursor = list.value(QLatin1String("next")).toString();
        if (!run("query.more", QStringLiteral("t-more"), QStringLiteral(",\"cursor\":\"%1\",\"limit\":2").arg(cursor), &more, &err)) return err;
        if (!more.value(QLatin1String("append")).toBool() || more.value(QLatin1String("rows")).toArray().size() != 1 || more.contains(QLatin1String("next")))
            return "query.more did not append the last row";
        if (!run("query.more", QStringLiteral("t-stale"), QStringLiteral(",\"cursor\":\"99:%1:2\",\"limit\":2").arg(m_dbGen), &stale, &err)) return err;
        if (stale.value(QLatin1String("error")).toObject().value(QLatin1String("kind")).toString() != QLatin1String("stale_cursor")) return "an unknown cursor did not answer stale_cursor";
        if (!stale.value(QLatin1String("append")).toBool()) return "a stale_cursor error answering query.more has append:false";
        {   // two requests paged in interleaved order; each continues correctly (cursors are per request)
            QJsonObject a1, a2, b1, b2;
            if (!run("query.run", QStringLiteral("r1"), QStringLiteral(",\"text\":\"type:WEAP\",\"limit\":2"), &a1, &err)) return err;
            if (!run("query.run", QStringLiteral("r2"), QStringLiteral(",\"text\":\"type:WEAP\",\"limit\":2"), &a2, &err)) return err;
            if (!a1.contains(QLatin1String("next")) || !a2.contains(QLatin1String("next"))) return "r1/r2 first pages have no next";
            if (!run("query.more", QStringLiteral("r1m"), QStringLiteral(",\"cursor\":\"%1\",\"limit\":2").arg(a1.value(QLatin1String("next")).toString()), &b1, &err)) return err;
            if (!run("query.more", QStringLiteral("r2m"), QStringLiteral(",\"cursor\":\"%1\",\"limit\":2").arg(a2.value(QLatin1String("next")).toString()), &b2, &err)) return err;
            if (b2.value(QLatin1String("rows")).toArray().size() != 1 || b2.contains(QLatin1String("next"))) return "r2 did not finish after r1 was paged";
            if (b1.value(QLatin1String("rows")).toArray().size() != 1 || b1.contains(QLatin1String("next"))) return "r1 page 2 is wrong";
            QJsonObject c1;   // r1's first cursor still works after r2 ran in between
            if (!run("query.more", QStringLiteral("r1n"), QStringLiteral(",\"cursor\":\"%1\",\"limit\":2").arg(a1.value(QLatin1String("next")).toString()), &c1, &err)) return err;
            if (c1.value(QLatin1String("rows")).toArray().size() != 1 || c1.contains(QLatin1String("next"))) return "r1 did not continue after r2 ran in between";
        }
        // 3. cancel: c2 is cancelled while queued or running and is never answered; c1 still is
        {
            clearDelivered();
            command("query.run", "{\"request_id\":\"t-c1\",\"text\":\"type:WEAP\"}", reply, sizeof reply);
            command("query.run", "{\"request_id\":\"t-c2\",\"text\":\"type:ARMO\"}", reply, sizeof reply);
            if (command("query.cancel", "{\"request_id\":\"t-c2\"}", reply, sizeof reply) != 0) return "query.cancel was not answered 0";
            if (!waitIdle(20000)) return "requests were still pending 20 s after cancel";
            bool c1 = false, c2 = false;
            for (const auto &b : m_delivered) {
                const QString id = QJsonDocument::fromJson(b).object().value(QLatin1String("request_id")).toString();
                if (id == QLatin1String("t-c1")) c1 = true;
                if (id == QLatin1String("t-c2")) c2 = true;
            }
            if (!c1) return "the uncancelled request t-c1 was not answered";
            if (c2) return "the cancelled request t-c2 was answered";
            if (command("query.cancel", "{\"request_id\":\"never-seen\"}", reply, sizeof reply) != 0) return "cancel of an unknown id was not rc 0";
        }
        // 4. timeline (bare FormID, as Ctrl+click sends it) and the all-fields variant
        if (!run("query.run", QStringLiteral("t-tl"), QStringLiteral(",\"text\":\"Tiny.esm:000801\""), &tl, &err)) return err;
        if (tl.value(QLatin1String("layout")).toString() != QLatin1String("timeline") || !tl.value(QLatin1String("differs_only")).toBool() ||
            tl.value(QLatin1String("row_label")).toInt(-1) != 0 || tl.value(QLatin1String("rows")).toArray().size() != 2)
            return "Tiny.esm:000801 did not answer a 2-row timeline with differs_only";
        {
            int dmg = -1;
            const QJsonArray cols = tl.value(QLatin1String("columns")).toArray();
            for (int i = 0; i < cols.size(); ++i) if (cols[i].toObject().value(QLatin1String("name")).toString() == QLatin1String("DATA.damage")) dmg = i;
            if (dmg < 0) return "the timeline has no DATA.damage column (the changed field)";
            const QJsonArray rows = tl.value(QLatin1String("rows")).toArray();
            const QJsonObject a = rows[0].toArray()[dmg].toObject(), b = rows[1].toArray()[dmg].toObject();
            if (rows[0].toArray()[0].toString() != QLatin1String("Tiny.esm") || rows[1].toArray()[0].toString() != QLatin1String("TinyPatch.esp"))
                return "timeline rows are not in load order (master first)";
            if (a.value(QLatin1String("value")).toInt() != 7 || a.value(QLatin1String("state")).toString() != QLatin1String("same") ||
                b.value(QLatin1String("value")).toInt() != 12 || b.value(QLatin1String("state")).toString() != QLatin1String("changed"))
                return "DATA.damage is not 7 (same) -> 12 (changed)";
        }
        if (!run("query.run", QStringLiteral("t-tl-all"), QStringLiteral(",\"text\":\"Tiny.esm:000801\",\"all_fields\":true"), &tlAll, &err)) return err;
        if (tlAll.value(QLatin1String("differs_only")).toBool() || tlAll.value(QLatin1String("columns")).toArray().size() <= tl.value(QLatin1String("columns")).toArray().size())
            return "all_fields did not add columns";
        // 5. a name that finds one record: the record layout
        if (!run("query.run", QStringLiteral("t-rec"), QStringLiteral(",\"text\":\"TinySword\""), &rec, &err)) return err;
        if (rec.value(QLatin1String("layout")).toString() != QLatin1String("record")) return "a one-record answer is not layout record";
        // 6. an error with choices; a question that is not understood
        if (!run("query.run", QStringLiteral("t-bad"), QStringLiteral(",\"text\":\"zzzz qqq\""), &bad, &err)) return err;
        if (!bad.contains(QLatin1String("error")) || bad.value(QLatin1String("error")).toObject().value(QLatin1String("kind")).toString() != QLatin1String("not_understood"))
            return "an unintelligible question is not error.kind not_understood";
        // 7. bad arguments
        if (command("query.run", "{}", reply, sizeof reply) != 2) return "query.run without request_id was not rc 2";
        if (command("query.run", "{\"request_id\":\"x\"}", reply, sizeof reply) != 2) return "query.run without text was not rc 2";
        if (command("query.more", "{\"request_id\":\"x\"}", reply, sizeof reply) != 2) return "query.more without cursor was not rc 2";
        if (command("query.cancel", "{}", reply, sizeof reply) != 2) return "query.cancel without request_id was not rc 2";
        // 8. hand-built inputs for what the tiny load order cannot produce
        ResultEnv env;
        env.requestId = "fx-kinds";
        env.question = "hand-crafted: every cell kind";
        env.assetsAttached = true;
        Result kr;
        kr.kind = Result::Kind::Rows;
        kr.interpreted = "hand-crafted rows with every cell kind";
        kr.sql = "SELECT 1 FROM asset_refs r JOIN assets.paths p ON p.path = r.path";   // plugins + attached assets: db both
        kr.columns = {"form", "edid", "name", "plugin", "count", "weight", "chance %", "chain", "keywords", "file", "where", "status", "note"};
        kr.rows = {{"Tiny.esm:000801", "TinySword", "Tiny Sword", "Tiny.esm", "3", "9.5", "16.7", "Tiny.esm:000801 -> TinyPatch.esp:000800",
                    "2 items: TinyKw [KYWD Tiny.esm:000900] | VendorItem", "meshes\\weapons\\tiny.nif", "loose (Data)", "ok", "free text"},
                   {"TinyPatch.esp:000800", "TinyDagger", "", "TinyPatch.esp", "0", "1.0", "120.5", "Tiny.esm:000802 -> TinyPatch.esp:000800",
                    "1 item: TinyKw [KYWD Tiny.esm:000900]", "textures\\tiny_n.dds", "", "missing", ""}};
        kr.total = 2;
        const QJsonObject kinds = ListResultJson(kr, env, 0, 500, false, nullptr);
        if (const std::string v = ValidateResultJson(kinds); !v.empty()) return "hand-crafted kinds list: " + v;
        noteCells(kinds);
        RecordView hv = lastRecordForFixture();
        if (!hv.ok) return "no record view for the timeline fixture";
        {
            FieldRow lost;   // a lost value needs 3 copies (Update.esm sets, a mod puts the old one back): the tiny load order has 2
            lost.label = "X.hand_lost"; lost.description = "hand-crafted"; lost.state = FieldRow::State::Lost;
            lost.perCopy = {"3", "4"}; lost.finalValue = "4"; lost.lostNote = "Tiny.esm set 3; TinyPatch.esp put back 4 (hand-crafted)";
            FieldRow absent;
            absent.label = "X.hand_absent"; absent.description = "hand-crafted"; absent.state = FieldRow::State::Changed;
            absent.perCopy = {"", "7"}; absent.finalValue = "7";
            FieldRow ref;
            ref.label = "X.hand_ref"; ref.description = "hand-crafted"; ref.state = FieldRow::State::Changed;
            ref.perCopy = {"TinyAxe [WEAP Tiny.esm:000802]", "TinyDagger [WEAP TinyPatch.esp:000800]"}; ref.finalValue = ref.perCopy[1];
            FieldRow lst;
            lst.label = "X.hand_keywords[]"; lst.description = "hand-crafted"; lst.state = FieldRow::State::Changed; lst.isList = true;
            lst.perCopy = {"1 item: TinyKw [KYWD Tiny.esm:000900]", "2 items: TinyKw [KYWD Tiny.esm:000900] | VendorItem"};
            lst.finalValue = "2 items";
            hv.fields.push_back(lost); hv.fields.push_back(absent); hv.fields.push_back(ref); hv.fields.push_back(lst);
        }
        ResultEnv tenv;
        tenv.requestId = "fx-timeline";
        tenv.question = "Tiny.esm:000801";
        tenv.notes = {"hand-crafted: the columns X.hand_* are added by the fixture generator (the tiny load order has no lost, absent, record or list values)"};
        const QJsonObject tlFx = TimelineResultJson(hv, tenv, false, false);
        if (const std::string v = ValidateResultJson(tlFx); !v.empty()) return "timeline fixture: " + v;
        noteCells(tlFx);
        // 9. the three texture questions of SkQE's image tab (stable texts; data-relative paths)
        QJsonObject texMeshes, texMods, texRecords;
        const bool strictTex = qEnvironmentVariableIsSet("SKQE_QUERY_TEXTURES");   // db copy with hand-injected mesh / ref rows
        {
            auto quoted = [](const QString &t) { QByteArray b = QJsonDocument(QJsonArray{t}).toJson(QJsonDocument::Compact); return QString::fromUtf8(b.mid(1, b.size() - 2)); };
            auto textOf = [&](const QString &q) { return QStringLiteral(",\"text\":%1").arg(quoted(q)); };
            const QString a = QStringLiteral("textures\\tiny\\a.dds"), b = QStringLiteral("textures\\tiny\\b.dds");
            if (!run("query.run", QStringLiteral("t-mods-b"), textOf(QStringLiteral("mods with file ") + b), &texMods, &err)) return err;
            {
                const QJsonArray cols = texMods.value(QLatin1String("columns")).toArray(), rows = texMods.value(QLatin1String("rows")).toArray();
                if (texMods.value(QLatin1String("layout")).toString() != QLatin1String("list") || cols.size() < 4 || rows.size() != 2)
                    return "mods with file b.dds: expected a list of 2 copies (the loose file and the BSA's)";
                if (cols[0].toObject().value(QLatin1String("name")).toString() != QLatin1String("source") || cols[1].toObject().value(QLatin1String("name")).toString() != QLatin1String("plugin") ||
                    cols[2].toObject().value(QLatin1String("name")).toString() != QLatin1String("winner"))
                    return "mods with file: columns are not source, plugin, winner, size";
                if (rows[0].toArray()[2].toString() != QLatin1String("Yes") || rows[1].toArray()[2].toString() != QLatin1String("No")) return "mods with file: the winner is not first";
                if (rows[0].toArray()[0].toString() != QLatin1String("loose (Data)") || rows[1].toArray()[0].toString() != QLatin1String("tiny.bsa") ||
                    rows[1].toArray()[1].toString() != QLatin1String("Tiny.esm"))
                    return "mods with file: source / plugin of the BSA copy are wrong";
                if (!texMods.value(QLatin1String("notes")).toArray().at(0).toString().contains(QLatin1String("--staging"))) return "mods with file: the footer does not mention --staging";
            }
            if (!run("query.run", QStringLiteral("t-mesh"), textOf(QStringLiteral("meshes using texture ") + a), &texMeshes, &err)) return err;
            if (!run("query.run", QStringLiteral("t-rec"), textOf(QStringLiteral("records using texture ") + a), &texRecords, &err)) return err;
            if (texMeshes.value(QLatin1String("layout")).toString() != QLatin1String("list") || texRecords.value(QLatin1String("layout")).toString() != QLatin1String("list"))
                return "texture questions are not layout list";
            {   // the record column set
                QStringList names;
                for (const auto &c : texRecords.value(QLatin1String("columns")).toArray()) names << c.toObject().value(QLatin1String("name")).toString();
                if (names != QStringList{QStringLiteral("plugin"), QStringLiteral("form"), QStringLiteral("type"), QStringLiteral("field"), QStringLiteral("via")})
                    return "records using texture: columns are not plugin, form, type, field, via";
                if (texRecords.value(QLatin1String("columns")).toArray()[1].toObject().value(QLatin1String("kind")).toString() != QLatin1String("record") && !texRecords.value(QLatin1String("rows")).toArray().isEmpty())
                    return "records using texture: form is not a record column";
            }
            if (strictTex) {
                const QJsonArray mrows = texMeshes.value(QLatin1String("rows")).toArray();
                if (mrows.size() != 1) return "meshes using texture a.dds: expected the 1 injected mesh";
                const QJsonObject mc = mrows[0].toArray()[0].toObject();
                if (mc.value(QLatin1String("kind")).toString() != QLatin1String("file") || mc.value(QLatin1String("path")).toString() != QLatin1String("meshes\\tiny\\sword.nif") ||
                    mc.value(QLatin1String("where")).toString() != QLatin1String("loose") || mc.value(QLatin1String("status")).toString() != QLatin1String("ok"))
                    return "the mesh column is not a file cell {path, where = loose, status ok}";
                QStringList mnames;
                for (const auto &c : texMeshes.value(QLatin1String("columns")).toArray()) mnames << c.toObject().value(QLatin1String("name")).toString();
                if (!mnames.contains(QLatin1String("slot"))) return "the slot is not its own column";
                const QJsonArray rrows = texRecords.value(QLatin1String("rows")).toArray();
                if (rrows.size() != 2) return "records using texture a.dds: expected 1 direct + 1 via mesh";
                if (!rrows[0].toArray()[4].toString().isEmpty() || rrows[1].toArray()[4].toString() != QLatin1String("meshes\\tiny\\sword.nif [0]"))
                    return "records using texture a.dds: direct row first, via = mesh [slot]";
                if (rrows[0].toArray()[2].toString() != QLatin1String("ARMO") || rrows[1].toArray()[2].toString() != QLatin1String("WEAP")) return "records using texture a.dds: wrong record types";
                QJsonObject m2;
                if (!run("query.run", QStringLiteral("t-mods-a"), textOf(QStringLiteral("mods with file ") + a), &texMods, &err)) return err;
                if (!run("query.run", QStringLiteral("t-mods-up"), textOf(QStringLiteral("MODS WITH FILE ") + a.toUpper().replace(QLatin1Char('\\'), QLatin1Char('/'))), &m2, &err)) return err;
                for (const QJsonObject &mo : {texMods, m2}) {
                    const QJsonArray r2 = mo.value(QLatin1String("rows")).toArray();
                    if (r2.size() != 2 || r2[0].toArray()[0].toString() != QLatin1String("Tiny Mod A") || r2[0].toArray()[2].toString() != QLatin1String("Yes") ||
                        r2[1].toArray()[0].toString() != QLatin1String("loose (Data)"))
                        return "mods with file a.dds (also upper case with forward slashes): expected the staging mod 'Tiny Mod A' as the winner, then loose (Data)";
                }
                const QJsonObject rc0 = texRecords.value(QLatin1String("rows")).toArray()[0].toArray()[1].toObject();
                if (rc0.value(QLatin1String("formid")).toString() != QLatin1String("Tiny.esm:000803") || rc0.value(QLatin1String("edid")).toString() != QLatin1String("TinyCuirass"))
                    return "records using texture: the form cell has no edid";
            }
            // The inspector's Files tab asks the attached asset database (alias "assets"): a file that is in it is "ok",
            // not "missing" (a copy of the plugin db gets paths on TinySword: one in the asset db, one not).
            {
                QTemporaryDir td;
                if (!td.isValid()) return "no temp folder for the inspector check";
                const QString copy = td.filePath(QStringLiteral("plugins_copy.db"));
                if (!QFile::copy(hostPath("plugins_db"), copy)) return "could not copy the plugin db for the inspector check";
                QFile::setPermissions(copy, QFile::ReadOwner | QFile::WriteOwner);
                sqlite3 *w = nullptr;
                if (sqlite3_open(S(copy).c_str(), &w) != SQLITE_OK) return "could not open the plugin db copy";
                const int urc = sqlite3_exec(w, "UPDATE t_weap SET modl='textures\\tiny\\a.dds', mod3='textures\\tiny\\zzz_nothere.dds' WHERE edid='TinySword'", nullptr, nullptr, nullptr);
                const int changed = sqlite3_changes(w);
                sqlite3_close(w);
                if (urc != SQLITE_OK || changed < 1) return "could not put file paths on TinySword in the db copy";
                QueryData both;
                const OpenResult bo = both.Open(S(copy), S(hostPath("assets_db")));
                if (!bo.ok) return "could not open the plugin db copy with the asset db: " + bo.error;
                Result ir = both.Ask("TinySword", {}, 0, 5);
                if (ir.openKey < 0) return "inspector check: TinySword was not found";
                const Inspect ii = both.InspectRecord(ir.openKey);
                bool present = false, missing = false;
                for (const auto &f : ii.files) {
                    if (f[0].find("textures\\tiny\\a.dds") != std::string::npos && f[2] == "ok") present = true;
                    if (f[0].find("zzz_nothere.dds") != std::string::npos && f[2] == "missing") missing = true;
                }
                if (!present) return "inspector: a file that exists in the attached asset db is not reported ok";
                if (!missing) return "inspector: a file that is not in the asset db is not reported missing";
            }
            // a missing asset database: error.kind no_database, the message names it. (A second connection to the plugin db only.)
            {
                QueryData plugOnly;
                const OpenResult po = plugOnly.Open(S(hostPath("plugins_db")), "");
                if (!po.ok) return "could not open the plugin db alone: " + po.error;
                Result nr = plugOnly.Ask("mods with file " + S(b), {}, 0, 50);
                ResultEnv env2;
                env2.requestId = "t-nodb";
                const QJsonObject nj = NonRowsResultJson(nr, env2);
                if (!ValidateResultJson(nj).empty() || nj.value(QLatin1String("error")).toObject().value(QLatin1String("kind")).toString() != QLatin1String("no_database") ||
                    !nj.value(QLatin1String("error")).toObject().value(QLatin1String("message")).toString().contains(QLatin1String("asset database"), Qt::CaseInsensitive))
                    return "a missing asset database did not answer error.kind no_database naming the asset database";
                Result er;
                er.kind = Result::Kind::Message;
                er.source = "dbq";
                er.message = "Questions work when the full build finishes.";
                ResultEnv env3;
                env3.requestId = "t-early";
                env3.buildState = "early";
                const QJsonObject ej = NonRowsResultJson(er, env3);
                if (ej.value(QLatin1String("error")).toObject().value(QLatin1String("kind")).toString() != QLatin1String("early_database") || !ej.value(QLatin1String("partial")).toBool())
                    return "an early database did not answer error.kind early_database (+ partial)";
            }
        }
        // coverage
        for (const char *k : {"record", "plugin", "int", "real", "percent", "text", "flags", "path", "list", "file"})
            if (!kindsSeen.count(QLatin1String(k))) return std::string("cell kind never produced: ") + k;
        for (const char *k : {"same", "changed", "lost", "absent"})
            if (!statesSeen.count(QLatin1String(k))) return std::string("cell state never produced: ") + k;
        if (!fixtureDir.isEmpty()) {
            QDir().mkpath(fixtureDir);
            auto save = [&](const char *name, const QJsonObject &o) {
                QFile f(QDir(fixtureDir).filePath(QString::fromLatin1(name)));
                if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
                f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
                return true;
            };
            QJsonObject listFx = QJsonDocument::fromJson(deliveredFor("t-list")).object();
            if (!save("list.json", listFx) || !save("timeline.json", tlFx) || !save("record.json", QJsonDocument::fromJson(deliveredFor("t-rec")).object()) ||
                !save("error.json", QJsonDocument::fromJson(deliveredFor("t-bad")).object()) || !save("kinds.json", kinds) ||
                !save("stale.json", stale) || !save("page1.json", QJsonDocument::fromJson(deliveredFor("t-page")).object()) ||
                !save("page2.json", more))
                return "could not write the fixtures";
            if (strictTex) {   // the texture questions' fixtures (hand-injected rows: say so in the notes)
                auto withNote = [](QJsonObject o) {
                    QJsonArray n = o.value(QLatin1String("notes")).toArray();
                    n.append(QStringLiteral("hand-crafted data: the tiny load order has no meshes or texture references; make_texture_fixture_dbs.py injected a mesh, "
                                            "a staging root and two asset_refs rows into a temp copy"));
                    o.insert(QStringLiteral("notes"), n);
                    return o;
                };
                if (!save("texture-meshes.json", withNote(texMeshes)) || !save("texture-mods.json", withNote(texMods)) || !save("texture-records.json", withNote(texRecords)))
                    return "could not write the texture fixtures";
            }
        }
        return "";
    }
    RecordView lastRecordForFixture() const { return m_record; }
    QByteArray deliveredFor(const char *id) const {
        for (const auto &b : m_allDelivered)
            if (QJsonDocument::fromJson(b).object().value(QLatin1String("request_id")).toString() == QLatin1String(id)) return b;
        return QByteArray("{}");
    }
    const std::vector<QByteArray> &delivered() const { return m_delivered; }
    void clearDelivered() { m_delivered.clear(); }
    int fallbackShown() const { return m_fallbackShown; }
    void forceFallback(bool on) { m_hostShowsResults = !on; }
    bool pendingRequests() const { return !m_reqFlags.empty(); }
    int dbGeneration() const { return m_dbGen; }
    bool waitDelivered(size_t count, int ms) { return waitFor([this, count] { return m_delivered.size() >= count; }, ms); }
    bool waitIdle(int ms) { return waitFor([this] { return m_reqFlags.empty(); }, ms); }
    const Result &lastResult() const { return m_result; }
    const RecordView &lastRecord() const { return m_record; }
    const Inspect &lastInspect() const { return m_inspect; }
    int scopeCount() const { return m_scopeList->count(); }
    QString barText() const { return m_bar->text(); }
    QString hostPath(const char *kind) const {
        const char *s = m_host.path ? m_host.path(m_host.host_ctx, kind) : "";
        return QString::fromUtf8(s ? s : "");
    }
    int dbSchema() const { return m_open.schema; }
    QString openError() const { return U(m_open.error); }

protected:
    void showEvent(QShowEvent *e) override {
        QWidget::showEvent(e);
        if (!m_sized && width() > 200) {   // first show: split the width 18 / 54 / 28
            m_sized = true;
            const int w = m_hsplit->width();
            m_hsplit->setSizes({w * 18 / 100, w * 54 / 100, w * 28 / 100});
            const int h = m_vsplit->height();
            m_vsplit->setSizes({h * 45 / 100, h * 55 / 100});
        }
    }
    void changeEvent(QEvent *e) override {
        if (e->type() == QEvent::LanguageChange) retranslate();
        if (e->type() == QEvent::PaletteChange) { renderRecord(); renderScope(); }
        QWidget::changeEvent(e);
    }

private:
    // ---- the query results contract (query.run / query.more / query.cancel -> host show_result) ----------
    struct Fallback {   // what the panel's own table shows when the host answers show_result with 1 (unknown verb)
        Result r;
        int64_t offset = 0;
        bool isRecord = false;
        int64_t recordKey = -1;
    };
    struct CursorInfo { std::string text; int dbGen = 0; };

    int queryVerb(const QByteArray &verb, const QJsonObject &o, bool objOk, char *out, int cap) {
        if (!objOk || !o.value(QLatin1String("request_id")).isString() || o.value(QLatin1String("request_id")).toString().isEmpty()) return 2;
        const std::string id = S(o.value(QLatin1String("request_id")).toString());
        if (verb == "query.cancel") {
            auto tk = m_idToken.find(id);   // a cancelled request's cursor is dropped
            if (tk != m_idToken.end()) { m_cursors.erase(tk->second); m_idToken.erase(tk); }
            auto it = m_reqFlags.find(id);
            if (it != m_reqFlags.end()) {
                it->second->store(true);
                { std::lock_guard<std::mutex> g(m_runMu); if (m_runningId == id) m_worker.interrupt(); }
            }
            return writeReply(out, cap, "{\"ok\":true}");
        }
        std::string text;
        int64_t offset = 0, pageSize = kPage;
        int tokenNo = 0;
        bool allFields = false;
        if (verb == "query.run") {
            if (!o.value(QLatin1String("text")).isString()) return 2;
            text = S(o.value(QLatin1String("text")).toString().trimmed());
            allFields = o.value(QLatin1String("all_fields")).toBool(false);
            pageSize = std::max(1, std::min(o.value(QLatin1String("limit")).toInt(kPage), kPage));   // optional, add-only
            if (text.empty()) return 2;
            tokenNo = ++m_tokenSeq;
            m_cursors[tokenNo] = CursorInfo{text, m_dbGen};
            m_idToken[id] = tokenNo;
            while (m_cursors.size() > 32) m_cursors.erase(m_cursors.begin());   // oldest evicted: its query.more answers stale_cursor
        } else {
            if (!o.value(QLatin1String("cursor")).isString()) return 2;
            const int lim = o.value(QLatin1String("limit")).toInt(kPage);
            pageSize = std::max(1, std::min(lim, 5000));
            // cursor = "<token>:<dbgen>:<offset>"
            const QStringList parts = o.value(QLatin1String("cursor")).toString().split(QLatin1Char(':'));
            bool ok1 = false, ok2 = false, ok3 = false;
            const int tok = parts.size() == 3 ? parts[0].toInt(&ok1) : 0;
            const int gen = parts.size() == 3 ? parts[1].toInt(&ok2) : 0;
            const qlonglong off = parts.size() == 3 ? parts[2].toLongLong(&ok3) : 0;
            auto ci = ok1 && ok2 && ok3 ? m_cursors.find(tok) : m_cursors.end();
            if (ci == m_cursors.end() || ci->second.dbGen != gen || gen != m_dbGen || off < 0) {
                ResultEnv env;
                env.requestId = id;
                QJsonObject se = ErrorResultJson(env, "stale_cursor", "This result is out of date; run the question again.");
                se.insert(QStringLiteral("append"), true);   // any error answering query.more carries append:true
                const QByteArray payload = ToPayload(se);
                QPointer<QueryPanel> self(this);
                QMetaObject::invokeMethod(qApp, [self, payload] { if (self) self->deliver(payload, nullptr); }, Qt::QueuedConnection);
                return writeReply(out, cap, "{\"accepted\":true}");
            }
            text = ci->second.text;
            offset = off;
            tokenNo = tok;
        }
        auto flag = std::make_shared<std::atomic<bool>>(false);
        m_reqFlags[id] = flag;
        const int dbGen = m_dbGen;
        const bool assets = m_open.assetSchema > 0, more = verb == "query.more";
        QPointer<QueryPanel> self(this);
        m_worker.post([self, id, text, offset, pageSize, tokenNo, dbGen, assets, more, allFields, flag](QueryData &d) {
            if (!self) return;
            if (flag->load()) {
                QMetaObject::invokeMethod(qApp, [self, id] { if (self) self->m_reqFlags.erase(id); }, Qt::QueuedConnection);
                return;
            }
            { std::lock_guard<std::mutex> g(self->m_runMu); self->m_runningId = id; }
            ResultEnv env;
            env.requestId = id;
            env.question = text;
            env.assetsAttached = assets;
            env.buildState = d.IsOpen() ? d.BuildState() : std::string();
            if (env.buildState == "?") env.buildState.clear();
            auto fb = std::make_shared<Fallback>();
            QJsonObject res;
            if (!d.IsOpen()) {
                Result r;
                r.kind = Result::Kind::Error;
                r.message = "No plugin database is open.";
                res = NonRowsResultJson(r, env);
                fb->r = r;
            } else {
                const int64_t bare = more ? -1 : d.BareFormKey(text);
                if (bare >= 0) {
                    RecordView v = d.Record(bare);
                    if (!v.ok) {
                        Result r;
                        r.kind = Result::Kind::Message;
                        r.message = v.error;
                        res = ErrorResultJson(env, "not_understood", v.error);
                        fb->r = r;
                    } else {
                        res = TimelineResultJson(v, env, allFields, false);
                        fb->isRecord = true;
                        fb->recordKey = bare;
                    }
                } else {
                    Result r = d.Ask(text, {}, offset, pageSize);
                    fb->r = r;
                    fb->offset = offset;
                    if (r.kind == Result::Kind::Rows && r.openKey >= 0 && !more) {   // one record: the record layout
                        RecordView v = d.Record(r.openKey);
                        if (v.ok) {
                            res = TimelineResultJson(v, env, true, true);
                            fb->isRecord = true;
                            fb->recordKey = r.openKey;
                        }
                    }
                    if (res.isEmpty()) {
                        if (r.kind == Result::Kind::Rows)
                            res = ListResultJson(r, env, offset, pageSize, more, [tokenNo, dbGen](int64_t next) {
                                return std::to_string(tokenNo) + ":" + std::to_string(dbGen) + ":" + std::to_string(next);
                            });
                        else
                            res = NonRowsResultJson(r, env);
                    }
                }
            }
            { std::lock_guard<std::mutex> g(self->m_runMu); self->m_runningId.clear(); }
            if (more && res.contains(QLatin1String("error"))) res.insert(QStringLiteral("append"), true);
            const QByteArray payload = ToPayload(res);
            QMetaObject::invokeMethod(qApp, [self, id, payload, fb, flag] {
                if (!self) return;
                self->m_reqFlags.erase(id);
                if (flag->load()) return;   // cancelled: that id is never answered
                self->deliver(payload, fb);
            }, Qt::QueuedConnection);
        }, true);
        return writeReply(out, cap, "{\"accepted\":true}");
    }

    // GUI thread. Hands the payload to the host; with no show_result verb it shows the answer in the panel's own widgets.
    void deliver(const QByteArray &payload, const std::shared_ptr<Fallback> &fb) {
        if (testMode()) {
            m_delivered.push_back(payload);
            if (m_delivered.size() > 64) m_delivered.erase(m_delivered.begin());
            m_allDelivered.push_back(payload);
            if (m_allDelivered.size() > 256) m_allDelivered.erase(m_allDelivered.begin());
        }
        if (m_testSink) return;   // the panel's own selftest: payloads are captured above, never sent to the host
        if (m_hostShowsResults && m_host.invoke) {
            char reply[256] = {0};
            const int rc = m_host.invoke(m_host.host_ctx, "show_result", payload.constData(), reply, int(sizeof reply));
            if (rc == 0) return;
            if (rc == 1) m_hostShowsResults = false;   // the host does not know the verb: show results here from now on
            else return;                                // bad args or other: nothing more to do
        }
        ++m_fallbackShown;
        if (!fb) return;
        if (fb->isRecord) {
            showRecord(fb->recordKey, true);
            ++m_answers;
        } else {
            takeResult(fb->r, fb->offset);
        }
    }
    void openSql() {
        if (m_result.sql.empty() || !m_host.invoke) return;
        const std::string sql = m_result.sql;
        const bool both = m_open.assetSchema > 0 && skqe::panel::UsesAssetsDb(sql);
        QJsonObject o;
        o.insert(QStringLiteral("db"), both ? QStringLiteral("both") : QStringLiteral("plugins"));
        o.insert(QStringLiteral("sql"), U(sql));
        o.insert(QStringLiteral("title"), U(m_result.interpreted.empty() ? std::string("Query SQL") : m_result.interpreted));
        if (both) o.insert(QStringLiteral("assets_alias"), QStringLiteral("assets"));
        const QByteArray js = QJsonDocument(o).toJson(QJsonDocument::Compact);
        char reply[256] = {0};
        const int rc = m_host.invoke(m_host.host_ctx, "open_sql", js.constData(), reply, int(sizeof reply));
        if (rc == 1) {   // no SQL console in this host: show the text
            QJsonObject t;
            t.insert(QStringLiteral("title"), o.value(QLatin1String("title")));
            t.insert(QStringLiteral("text"), U(sql));
            t.insert(QStringLiteral("lang"), QStringLiteral("sql"));
            const QByteArray tj = QJsonDocument(t).toJson(QJsonDocument::Compact);
            m_host.invoke(m_host.host_ctx, "open_text", tj.constData(), reply, int(sizeof reply));
        }
    }

    // ---- host helpers --------------------------------------------------------------
    void status(const QString &s) {
        if (m_host.status_message) m_host.status_message(m_host.host_ctx, s.toUtf8().constData(), 4000);
    }
    QColor themeColor(const char *role, const QColor &fb) const {
        if (!m_host.theme_color) return fb;
        return QColor::fromRgba(m_host.theme_color(m_host.host_ctx, role));
    }
    QString setting(const char *key, const char *fb) const {
        if (!m_host.setting_get) return QString::fromUtf8(fb);
        const char *s = m_host.setting_get(m_host.host_ctx, key, fb);
        return QString::fromUtf8(s ? s : fb);
    }
    void setSetting(const char *key, const QString &v) {
        if (m_host.setting_set) m_host.setting_set(m_host.host_ctx, key, v.toUtf8().constData());
    }
    bool testMode() const { return m_host.test_mode && m_host.test_mode(m_host.host_ctx); }

    template <class F> bool waitFor(F done, int ms) {
        QEventLoop loop;
        QTimer t;
        t.setInterval(10);
        QObject::connect(&t, &QTimer::timeout, &loop, [&] { if (done()) loop.quit(); });
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        t.start();
        if (!done()) loop.exec();
        return done();
    }

    static void name(QWidget *w, const char *objName) { w->setObjectName(QString::fromLatin1(objName)); }
    static void dataWidget(QWidget *w) { w->setProperty("skqePanelData", true); }
    // Item views carry Qt-made interactive children (header views, the table's corner
    // button): they get names and accessible names too.
    void nameViewParts(QAbstractItemView *v) {
        const QString base = v->objectName();
        int n = 0;
        for (QHeaderView *h : v->findChildren<QHeaderView *>(QString(), Qt::FindDirectChildrenOnly)) {
            h->setObjectName(base + (h->orientation() == Qt::Horizontal ? QStringLiteral(".header") : QStringLiteral(".rows")) +
                             (n++ ? QString::number(n) : QString()));
            dataWidget(h);
            m_viewParts.push_back(h);
        }
        for (QAbstractButton *b : v->findChildren<QAbstractButton *>(QString(), Qt::FindDirectChildrenOnly)) {
            b->setObjectName(base + QStringLiteral(".corner"));
            dataWidget(b);
            m_viewParts.push_back(b);
        }
    }

    // ---- building the UI --------------------------------------------------------------
    void buildUi() {
        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(6, 6, 6, 6);
        root->setSpacing(4);

        // Question bar
        auto *barRow = new QHBoxLayout;
        m_bar = new QLineEdit(this);
        name(m_bar, "skqe.query.bar");
        m_bar->setClearButtonEnabled(true);
        m_askButton = new QPushButton(this);
        name(m_askButton, "skqe.query.ask_button");
        m_askButton->setDefault(true);
        m_cancelButton = new QPushButton(this);
        name(m_cancelButton, "skqe.query.cancel_button");
        m_backButton = new QToolButton(this);
        name(m_backButton, "skqe.query.back_button");
        barRow->addWidget(m_backButton);
        barRow->addWidget(m_bar, 1);
        barRow->addWidget(m_askButton);
        barRow->addWidget(m_cancelButton);
        root->addLayout(barRow);

        // Chips + saved views
        auto *chipRow = new QHBoxLayout;
        m_chipsLabel = new QLabel(this);
        m_chipBox = new QHBoxLayout;
        m_chipBox->setSpacing(4);
        m_addChip = new QToolButton(this);
        name(m_addChip, "skqe.query.add_filter");
        m_addChip->setPopupMode(QToolButton::InstantPopup);
        m_addChipMenu = new QMenu(m_addChip);
        m_addChip->setMenu(m_addChipMenu);
        m_viewsLabel = new QLabel(this);
        chipRow->addWidget(m_chipsLabel);
        chipRow->addLayout(m_chipBox);
        chipRow->addWidget(m_addChip);
        chipRow->addStretch(1);
        chipRow->addWidget(m_viewsLabel);
        const char *viewIds[] = {"overridden", "injected", "deleted", "persistent"};
        for (const char *v : viewIds) {
            auto *b = new QToolButton(this);
            b->setObjectName(QStringLiteral("skqe.query.view.") + QLatin1String(v));
            b->setProperty("chip", QLatin1String(v));
            connect(b, &QToolButton::clicked, this, [this, v] { addChip(QLatin1String(v), QString()); });
            m_viewButtons.push_back(b);
            chipRow->addWidget(b);
        }
        root->addLayout(chipRow);

        // Answer line (what was understood)
        m_answerLine = new QLabel(this);
        name(m_answerLine, "skqe.query.answer_line");
        m_answerLine->setWordWrap(true);
        m_answerLine->setTextInteractionFlags(Qt::TextSelectableByMouse);
        dataWidget(m_answerLine);
        root->addWidget(m_answerLine);

        // Three columns
        m_hsplit = new QSplitter(Qt::Horizontal, this);
        m_hsplit->setObjectName(QStringLiteral("skqe.query.hsplit"));
        root->addWidget(m_hsplit, 1);

        // Left: scope rail + facets
        auto *left = new QWidget(m_hsplit);
        auto *ll = new QVBoxLayout(left);
        ll->setContentsMargins(0, 0, 0, 0);
        m_scopeTitle = new QLabel(left);
        m_scopeFilter = new QLineEdit(left);
        name(m_scopeFilter, "skqe.query.scope_filter");
        m_scopeFilter->setClearButtonEnabled(true);
        m_issuesOnly = new QCheckBox(left);
        name(m_issuesOnly, "skqe.query.scope_issues_only");
        m_scopeList = new QListWidget(left);
        name(m_scopeList, "skqe.query.scope");
        dataWidget(m_scopeList);
        auto *scopeBtns = new QHBoxLayout;
        m_scopeAll = new QToolButton(left);
        name(m_scopeAll, "skqe.query.scope_all");
        m_scopeNone = new QToolButton(left);
        name(m_scopeNone, "skqe.query.scope_none");
        scopeBtns->addWidget(m_scopeAll);
        scopeBtns->addWidget(m_scopeNone);
        scopeBtns->addStretch(1);
        m_facetsTitle = new QLabel(left);
        m_facets = new QListWidget(left);
        name(m_facets, "skqe.query.facets");
        dataWidget(m_facets);
        ll->addWidget(m_scopeTitle);
        ll->addWidget(m_scopeFilter);
        ll->addWidget(m_issuesOnly);
        ll->addWidget(m_scopeList, 3);
        ll->addLayout(scopeBtns);
        ll->addWidget(m_facetsTitle);
        ll->addWidget(m_facets, 1);

        // Middle: result over record view
        m_vsplit = new QSplitter(Qt::Vertical, m_hsplit);
        m_vsplit->setObjectName(QStringLiteral("skqe.query.vsplit"));
        auto *resBox = new QWidget(m_vsplit);
        auto *rl = new QVBoxLayout(resBox);
        rl->setContentsMargins(0, 0, 0, 0);
        auto *resHead = new QHBoxLayout;
        m_resultTitle = new QLabel(resBox);
        m_resultCount = new QLabel(resBox);
        dataWidget(m_resultCount);
        m_moreButton = new QPushButton(resBox);
        name(m_moreButton, "skqe.query.more_button");
        m_copyCsv = new QToolButton(resBox);
        name(m_copyCsv, "skqe.query.copy_csv");
        m_showSql = new QToolButton(resBox);
        name(m_showSql, "skqe.query.show_sql");
        m_showSql->setCheckable(true);
        m_openSql = new QToolButton(resBox);
        name(m_openSql, "skqe.query.open_sql");
        m_copyAll = new QToolButton(resBox);
        name(m_copyAll, "skqe.query.copy_all");
        m_openTable = new QToolButton(resBox);
        name(m_openTable, "skqe.query.open_table");
        resHead->addWidget(m_resultTitle);
        resHead->addWidget(m_resultCount, 1);
        resHead->addWidget(m_showSql);
        resHead->addWidget(m_openSql);
        resHead->addWidget(m_copyCsv);
        resHead->addWidget(m_copyAll);
        resHead->addWidget(m_openTable);
        resHead->addWidget(m_moreButton);
        rl->addLayout(resHead);
        m_choices = new QListWidget(resBox);
        name(m_choices, "skqe.query.choices");
        dataWidget(m_choices);
        m_table = new QTableView(resBox);
        name(m_table, "skqe.query.results");
        dataWidget(m_table);
        m_model = new QStandardItemModel(this);
        m_table->setModel(m_model);
        m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
        m_table->setSelectionMode(QAbstractItemView::SingleSelection);
        m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        m_table->setSortingEnabled(true);
        m_table->verticalHeader()->setDefaultSectionSize(m_table->fontMetrics().height() + 6);
        m_table->horizontalHeader()->setStretchLastSection(true);
        m_sqlView = new QLabel(resBox);
        name(m_sqlView, "skqe.query.sql");
        m_sqlView->setWordWrap(true);
        m_sqlView->setTextInteractionFlags(Qt::TextSelectableByMouse);
        dataWidget(m_sqlView);
        rl->addWidget(m_choices);
        rl->addWidget(m_table, 1);
        rl->addWidget(m_sqlView);

        auto *recBox = new QWidget(m_vsplit);
        auto *recl = new QVBoxLayout(recBox);
        recl->setContentsMargins(0, 0, 0, 0);
        auto *recHead = new QHBoxLayout;
        m_recordTitle = new QLabel(recBox);
        m_recordHead = new QLabel(recBox);
        dataWidget(m_recordHead);
        m_recordHead->setTextInteractionFlags(Qt::TextSelectableByMouse);
        recHead->addWidget(m_recordTitle);
        recHead->addWidget(m_recordHead, 1);
        m_modeDiff = new QToolButton(recBox);
        name(m_modeDiff, "skqe.query.record.only_diff");
        m_modeAll = new QToolButton(recBox);
        name(m_modeAll, "skqe.query.record.all");
        m_modeWinner = new QToolButton(recBox);
        name(m_modeWinner, "skqe.query.record.winner");
        m_copyForm = new QToolButton(recBox);
        name(m_copyForm, "skqe.query.record.copy_formid");
        m_modeGroup = new QButtonGroup(this);
        for (auto *b : {m_modeDiff, m_modeAll, m_modeWinner}) {
            b->setCheckable(true);
            m_modeGroup->addButton(b);
            recHead->addWidget(b);
        }
        recHead->addWidget(m_copyForm);
        m_modeDiff->setChecked(true);
        recl->addLayout(recHead);
        m_recordCopies = new QLabel(recBox);
        dataWidget(m_recordCopies);
        m_recordCopies->setWordWrap(true);
        recl->addWidget(m_recordCopies);
        m_fields = new QTreeWidget(recBox);
        name(m_fields, "skqe.query.record.fields");
        dataWidget(m_fields);
        m_fields->setColumnCount(3);
        m_fields->setRootIsDecorated(false);
        m_fields->setUniformRowHeights(true);
        m_fields->setWordWrap(false);
        m_fields->header()->setStretchLastSection(true);
        recl->addWidget(m_fields, 1);
        m_folded = new QLabel(recBox);
        dataWidget(m_folded);
        recl->addWidget(m_folded);
        m_vsplit->setStretchFactor(0, 2);
        m_vsplit->setStretchFactor(1, 3);

        // Right: inspector
        auto *right = new QWidget(m_hsplit);
        auto *rr = new QVBoxLayout(right);
        rr->setContentsMargins(0, 0, 0, 0);
        m_inspectTitle = new QLabel(right);
        m_inspectHead = new QLabel(right);
        dataWidget(m_inspectHead);
        m_tabs = new QTabWidget(right);
        name(m_tabs, "skqe.query.inspector");
        m_refs = makeTree(right, "skqe.query.inspector.refs", 1);
        m_files = makeTree(right, "skqe.query.inspector.files", 3);
        m_issues = makeTree(right, "skqe.query.inspector.issues", 2);
        m_text = makeTree(right, "skqe.query.inspector.text", 3);
        m_tabs->addTab(m_refs, QString());
        m_tabs->addTab(m_files, QString());
        m_tabs->addTab(m_issues, QString());
        m_tabs->addTab(m_text, QString());
        m_tabs->tabBar()->setObjectName(QStringLiteral("skqe.query.inspector.tabs"));
        rr->addWidget(m_inspectTitle);
        rr->addWidget(m_inspectHead);
        rr->addWidget(m_tabs, 1);

        m_hsplit->setStretchFactor(0, 1);
        m_hsplit->setStretchFactor(1, 4);
        m_hsplit->setStretchFactor(2, 2);

        // Changes tray
        auto *tray = new QFrame(this);
        tray->setFrameShape(QFrame::StyledPanel);
        auto *tl = new QHBoxLayout(tray);
        tl->setContentsMargins(6, 3, 6, 3);
        m_trayLabel = new QLabel(tray);
        m_trayReview = new QPushButton(tray);
        name(m_trayReview, "skqe.query.changes.review");
        m_traySave = new QPushButton(tray);
        name(m_traySave, "skqe.query.changes.save");
        m_trayUndo = new QPushButton(tray);
        name(m_trayUndo, "skqe.query.changes.undo");
        for (auto *b : {m_trayReview, m_traySave, m_trayUndo}) b->setEnabled(false);
        tl->addWidget(m_trayLabel, 1);
        tl->addWidget(m_trayReview);
        tl->addWidget(m_traySave);
        tl->addWidget(m_trayUndo);
        root->addWidget(tray);

        // Behaviour
        connect(m_askButton, &QPushButton::clicked, this, [this] { ask(0); });
        connect(m_bar, &QLineEdit::returnPressed, this, [this] { ask(0); });
        connect(m_bar, &QLineEdit::textChanged, this, [this] { renderChips(); });
        connect(m_cancelButton, &QPushButton::clicked, this, &QueryPanel::cancel);
        connect(m_backButton, &QToolButton::clicked, this, &QueryPanel::goBack);
        connect(m_moreButton, &QPushButton::clicked, this, [this] { ask(m_result.rows.size() + m_offset); });
        connect(m_scopeFilter, &QLineEdit::textChanged, this, [this] { renderScope(); });
        connect(m_issuesOnly, &QCheckBox::toggled, this, [this] { renderScope(); });
        connect(m_scopeList, &QListWidget::itemChanged, this, [this](QListWidgetItem *it) {
            if (m_renderingScope) return;
            const qint64 no = it->data(Qt::UserRole).toLongLong();
            if (it->checkState() == Qt::Checked) m_excluded.erase(no); else m_excluded.insert(no);
            renderScopeTitle();
        });
        connect(m_scopeAll, &QToolButton::clicked, this, [this] { m_excluded.clear(); renderScope(); });
        connect(m_scopeNone, &QToolButton::clicked, this, [this] {
            for (const auto &p : m_scope) m_excluded.insert(p.no);
            renderScope();
        });
        connect(m_facets, &QListWidget::itemActivated, this, [this](QListWidgetItem *it) {
            addChip(QStringLiteral("type"), it->data(Qt::UserRole).toString());
        });
        connect(m_choices, &QListWidget::itemActivated, this, [this](QListWidgetItem *it) { choose(it->data(Qt::UserRole).toInt()); });
        connect(m_table->selectionModel(), &QItemSelectionModel::currentRowChanged, this, [this](const QModelIndex &cur) {
            if (!cur.isValid()) return;
            const qint64 key = m_model->item(cur.row(), 0) ? m_model->item(cur.row(), 0)->data(Qt::UserRole).toLongLong() : -1;
            if (key >= 0) showRecord(key, true);
        });
        connect(m_modeGroup, &QButtonGroup::buttonClicked, this, [this] { renderRecord(); });
        connect(m_fields, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem *it) {
            const qint64 k = it->data(0, Qt::UserRole).toLongLong();
            if (k > 0) showRecord(k, true);
        });
        for (QTreeWidget *t : {m_refs}) {
            connect(t, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem *it) {
                const qint64 k = it->data(0, Qt::UserRole).toLongLong();
                if (k > 0) showRecord(k, true);
            });
        }
        connect(m_showSql, &QToolButton::toggled, this, [this] { renderResult(); });
        connect(m_copyCsv, &QToolButton::clicked, this, &QueryPanel::copyCsv);
        connect(m_openSql, &QToolButton::clicked, this, &QueryPanel::openSql);
        connect(m_copyAll, &QToolButton::clicked, this, [this] { exportAll(Export::CopyTsv); });
        connect(m_openTable, &QToolButton::clicked, this, [this] { exportAll(Export::OpenCsv); });
        connect(m_copyForm, &QToolButton::clicked, this, [this] {
            if (m_record.ok && !testMode()) QApplication::clipboard()->setText(U(m_record.form));
        });
        auto *focusBar = new QShortcut(QKeySequence(QStringLiteral("Ctrl+L")), this);
        focusBar->setContext(Qt::WidgetWithChildrenShortcut);
        connect(focusBar, &QShortcut::activated, this, [this] { m_bar->setFocus(); m_bar->selectAll(); });

        for (QAbstractItemView *v : std::initializer_list<QAbstractItemView *>{m_table, m_fields, m_refs, m_files, m_issues, m_text})
            nameViewParts(v);
        m_bar->setText(setting("last_question", ""));
        m_buildPoll = new QTimer(this);
        connect(m_buildPoll, &QTimer::timeout, this, &QueryPanel::checkBuildState);
        setBusy(false);
    }

    QTreeWidget *makeTree(QWidget *parent, const char *objName, int cols) {
        auto *t = new QTreeWidget(parent);
        name(t, objName);
        dataWidget(t);
        t->setColumnCount(cols);
        t->setUniformRowHeights(true);
        t->header()->setStretchLastSection(true);
        return t;
    }

    // ---- text -----------------------------------------------------------------------
    void retranslate() {
        m_bar->setPlaceholderText(t("panel.skqe.query.bar.placeholder",
            "Ask a question, type a name or a FormID (Skyrim.esm:013105, D62), or add filters like type:ARMO plugin:Update"));
        m_bar->setAccessibleName(t("panel.skqe.query.a11y.bar", "Question or filter"));
        m_askButton->setText(t("panel.skqe.query.bar.ask", "Ask"));
        m_askButton->setAccessibleName(t("panel.skqe.query.a11y.ask", "Ask the question"));
        m_cancelButton->setText(t("panel.skqe.query.bar.cancel", "Cancel"));
        m_cancelButton->setAccessibleName(t("panel.skqe.query.a11y.cancel", "Cancel the running question"));
        m_backButton->setText(t("panel.skqe.query.bar.back", "Back"));
        m_backButton->setAccessibleName(t("panel.skqe.query.a11y.back", "Back to the previous record"));
        m_chipsLabel->setText(t("panel.skqe.query.chips.title", "Filters:"));
        m_addChip->setText(t("panel.skqe.query.chips.add", "+ add filter"));
        m_addChip->setAccessibleName(t("panel.skqe.query.a11y.add_filter", "Add a filter"));
        m_addChipMenu->clear();
        struct K { const char *chip; const char *key; const char *en; };
        static const K keys[] = {
            {"type", "panel.skqe.query.chips.type", "type: record type (ARMO, WEAP, NPC_ or a word: armor)"},
            {"id", "panel.skqe.query.chips.id", "id: FormID without the load-order byte (D62)"},
            {"name", "panel.skqe.query.chips.name", "name: words in the name or EditorID"},
            {"edid", "panel.skqe.query.chips.edid", "edid: part of the EditorID"},
            {"plugin", "panel.skqe.query.chips.plugin", "plugin: has a copy in this plugin"},
            {"changed-by", "panel.skqe.query.chips.changed_by", "changed-by: overridden by this plugin"},
            {"winner", "panel.skqe.query.chips.winner", "winner: this plugin wins"},
            {"from", "panel.skqe.query.chips.from", "from: the plugin its FormID belongs to"},
        };
        for (const auto &k : keys) {
            QAction *a = m_addChipMenu->addAction(t(k.key, k.en));
            const QString chip = QLatin1String(k.chip);
            connect(a, &QAction::triggered, this, [this, chip] {
                m_bar->setText((m_bar->text().trimmed() + QLatin1Char(' ') + chip + QLatin1Char(':')).trimmed());
                m_bar->setFocus();
                m_bar->end(false);
            });
        }
        m_viewsLabel->setText(t("panel.skqe.query.views.title", "Views:"));
        for (auto *b : m_viewButtons) {
            const QString v = b->property("chip").toString();
            if (v == QLatin1String("overridden")) {
                b->setText(t("panel.skqe.query.views.overridden", "Overridden"));
                b->setAccessibleName(t("panel.skqe.query.a11y.views.overridden", "Show records with more than one copy"));
            } else if (v == QLatin1String("injected")) {
                b->setText(t("panel.skqe.query.views.injected", "Injected"));
                b->setAccessibleName(t("panel.skqe.query.a11y.views.injected", "Show injected records"));
            } else if (v == QLatin1String("deleted")) {
                b->setText(t("panel.skqe.query.views.deleted", "Deleted"));
                b->setAccessibleName(t("panel.skqe.query.a11y.views.deleted", "Show deleted records"));
            } else {
                b->setText(t("panel.skqe.query.views.persistent", "Persistent"));
                b->setAccessibleName(t("panel.skqe.query.a11y.views.persistent", "Show persistent records"));
            }
        }
        m_scopeFilter->setPlaceholderText(t("panel.skqe.query.scope.filter", "Find a plugin"));
        m_scopeFilter->setAccessibleName(t("panel.skqe.query.a11y.scope_filter", "Find a plugin in the load order"));
        m_issuesOnly->setText(t("panel.skqe.query.scope.issues_only", "Only plugins with issues"));
        m_issuesOnly->setAccessibleName(t("panel.skqe.query.a11y.issues_only", "Show only plugins with issues"));
        m_scopeList->setAccessibleName(t("panel.skqe.query.a11y.scope", "Load order: untick plugins to leave them out"));
        m_scopeAll->setText(t("panel.skqe.query.scope.all", "All"));
        m_scopeAll->setAccessibleName(t("panel.skqe.query.a11y.scope_all", "Include every plugin"));
        m_scopeNone->setText(t("panel.skqe.query.scope.none", "None"));
        m_scopeNone->setAccessibleName(t("panel.skqe.query.a11y.scope_none", "Leave every plugin out"));
        m_facetsTitle->setText(t("panel.skqe.query.facets.title", "Record types in the result (double-click to filter)"));
        m_facets->setAccessibleName(t("panel.skqe.query.a11y.facets", "Record types in the result"));
        m_resultTitle->setText(t("panel.skqe.query.result.title", "Result:"));
        m_moreButton->setText(t("panel.skqe.query.result.more", "Show more"));
        m_moreButton->setAccessibleName(t("panel.skqe.query.a11y.more", "Show the next rows"));
        m_copyCsv->setText(t("panel.skqe.query.result.copy_csv", "Copy CSV"));
        m_copyCsv->setAccessibleName(t("panel.skqe.query.a11y.copy_csv", "Copy the result as CSV"));
        m_copyAll->setText(t("panel.skqe.query.result.copy_all", "Copy all"));
        m_copyAll->setAccessibleName(t("panel.skqe.query.a11y.copy_all", "Copy every row of the result as tab-separated text"));
        m_openTable->setText(t("panel.skqe.query.result.open_table", "Open as table"));
        m_openTable->setAccessibleName(t("panel.skqe.query.a11y.open_table", "Open every row of the result in a table tab"));
        m_openSql->setText(t("panel.skqe.query.result.open_sql", "SQL console"));
        m_openSql->setAccessibleName(t("panel.skqe.query.a11y.open_sql", "Open the SQL in a read-only SQL console tab"));
        m_showSql->setText(t("panel.skqe.query.result.show_sql", "SQL"));
        m_showSql->setAccessibleName(t("panel.skqe.query.a11y.show_sql", "Show the SQL that ran"));
        m_choices->setAccessibleName(t("panel.skqe.query.a11y.choices", "What the question could mean"));
        m_table->setAccessibleName(t("panel.skqe.query.a11y.results", "Result rows"));
        m_recordTitle->setText(t("panel.skqe.query.record.title", "Record:"));
        m_modeDiff->setText(t("panel.skqe.query.record.only_diff", "Only what differs"));
        m_modeDiff->setAccessibleName(t("panel.skqe.query.a11y.only_diff", "Show only fields that differ between copies"));
        m_modeAll->setText(t("panel.skqe.query.record.all", "All fields"));
        m_modeAll->setAccessibleName(t("panel.skqe.query.a11y.all", "Show every field"));
        m_modeWinner->setText(t("panel.skqe.query.record.winner", "Winner only"));
        m_modeWinner->setAccessibleName(t("panel.skqe.query.a11y.winner", "Show only the winning values"));
        m_copyForm->setText(t("panel.skqe.query.record.copy_formid", "Copy FormID"));
        m_copyForm->setAccessibleName(t("panel.skqe.query.a11y.copy_formid", "Copy the record's FormID"));
        m_fields->setHeaderLabels({t("panel.skqe.query.record.col_field", "Field"),
                                   t("panel.skqe.query.record.col_final", "Final value"),
                                   t("panel.skqe.query.record.col_how", "How it got there")});
        m_fields->setAccessibleName(t("panel.skqe.query.a11y.fields", "Fields of the record"));
        m_inspectTitle->setText(t("panel.skqe.query.inspector.title", "Inspector"));
        m_tabs->setTabText(0, t("panel.skqe.query.inspector.refs", "Refs"));
        m_tabs->setTabText(1, t("panel.skqe.query.inspector.files", "Files"));
        m_tabs->setTabText(2, t("panel.skqe.query.inspector.issues", "Issues"));
        m_tabs->setTabText(3, t("panel.skqe.query.inspector.text", "Text"));
        m_tabs->setAccessibleName(t("panel.skqe.query.a11y.inspector", "Inspector"));
        m_tabs->tabBar()->setAccessibleName(t("panel.skqe.query.a11y.inspector_tabs", "Inspector tabs"));
        m_refs->setHeaderLabels({t("panel.skqe.query.inspector.col_ref", "Reference")});
        m_refs->setAccessibleName(t("panel.skqe.query.a11y.refs", "References both ways"));
        m_files->setHeaderLabels({t("panel.skqe.query.inspector.col_path", "File"),
                                  t("panel.skqe.query.inspector.col_where", "Where the game finds it"),
                                  t("panel.skqe.query.inspector.col_status", "Status")});
        m_files->setAccessibleName(t("panel.skqe.query.a11y.files", "Files the record uses"));
        m_issues->setHeaderLabels({t("panel.skqe.query.inspector.col_issue", "Issue"),
                                   t("panel.skqe.query.inspector.col_detail", "Detail")});
        m_issues->setAccessibleName(t("panel.skqe.query.a11y.issues", "Issues of the record and its plugins"));
        m_text->setHeaderLabels({t("panel.skqe.query.inspector.col_field", "Field"),
                                 t("panel.skqe.query.inspector.col_plugin", "Plugin"),
                                 t("panel.skqe.query.inspector.col_text", "Text")});
        m_text->setAccessibleName(t("panel.skqe.query.a11y.text", "The record's text"));
        m_trayReview->setText(t("panel.skqe.query.changes.review", "Review"));
        m_trayReview->setAccessibleName(t("panel.skqe.query.a11y.changes.review", "Review the staged changes"));
        m_traySave->setText(t("panel.skqe.query.changes.save", "Save to mod folder..."));
        m_traySave->setAccessibleName(t("panel.skqe.query.a11y.changes.save", "Save the staged changes to a mod folder"));
        m_trayUndo->setText(t("panel.skqe.query.changes.undo", "Undo"));
        m_trayUndo->setAccessibleName(t("panel.skqe.query.a11y.changes.undo", "Undo the last staged change"));
        m_trayLabel->setText(t("panel.skqe.query.changes.label",
                                 "Changes (staged, nothing written yet): 0. Editing comes from skqeedit and is not wired into this preview."));
        for (QWidget *w : m_viewParts) {
            const QString on = w->objectName();
            if (on.endsWith(QLatin1String(".corner"))) w->setAccessibleName(t("panel.skqe.query.a11y.select_all", "Select all rows"));
            else if (on.contains(QLatin1String(".rows"))) w->setAccessibleName(t("panel.skqe.query.a11y.row_header", "Row numbers"));
            else w->setAccessibleName(t("panel.skqe.query.a11y.column_header", "Column headers: click to sort"));
        }
        renderChips();
        renderScopeTitle();
        renderResult();
        renderRecord();
        renderInspect();
    }

    // ---- databases --------------------------------------------------------------------
    void openDatabases() {
        const std::string pdb = S(hostPath("plugins_db")), adb = S(hostPath("assets_db"));
        m_opened = false;
        ++m_dbGen;   // cursors from the old database are stale
        m_open = OpenResult();
        m_scope.clear();
        renderScope();
        m_answerLine->setText(t("panel.skqe.query.status.opening", "Opening the database..."));
        QPointer<QueryPanel> self(this);
        m_worker.post([self, pdb, adb](QueryData &d) {
            OpenResult r = (pdb == adb && !adb.empty()) ? d.Open(pdb, "") : d.Open(pdb, adb);
            if (r.buildState == "superseded") d.Close();   // never hold the file the full build is replacing
            std::vector<ScopePlugin> scope;
            if (r.ok && d.IsOpen()) scope = d.Scope();
            QMetaObject::invokeMethod(qApp, [self, r, scope] {
                if (!self) return;
                // While the full database replaces the early one the file can briefly be missing: try again.
                if (!r.ok && self->m_swapTries > 0) {
                    --self->m_swapTries;
                    QTimer::singleShot(1500, self.data(), [self] { if (self) self->openDatabases(); });
                    return;
                }
                if (r.ok && r.buildState.empty()) self->m_swapTries = 0;
                self->m_open = r;
                self->m_scope = scope;
                self->m_opened = true;
                self->renderScope();
                self->renderOpenState();
            }, Qt::QueuedConnection);
        });
    }
    void renderOpenState() {
        if (!m_open.ok) {
            const bool none = m_open.error == "no plugin database configured";
            m_answerLine->setText(none ? t("panel.skqe.query.status.no_db",
                                             "No plugin database is configured. Build one with skqe build-db, then set it in SkQE's paths.")
                                       : t("panel.skqe.query.status.open_failed", "The plugin database could not be opened: ") + U(m_open.error));
            return;
        }
        if (m_open.schema < kMinSchema || m_open.schema > kMaxSchema) {
            m_answerLine->setText(t("panel.skqe.query.status.schema", "This database was built by an older skqe (schema %1); this panel needs schema %2. Rebuild it with skqe build-db.")
                                      .arg(m_open.schema).arg(kMinSchema));
            return;
        }
        if (m_open.buildState == "superseded") {   // the full database is replacing this one: try again shortly
            if (m_swapTries <= 0) m_swapTries = 40;
            m_answerLine->setText(t("panel.skqe.query.status.swapping", "The full database is replacing the early one..."));
            QTimer::singleShot(1500, this, [this] { openDatabases(); });
            return;
        }
        if (m_open.buildState == "failed") {
            m_answerLine->setText(t("panel.skqe.query.status.build_failed",
                                      "This database's build did not finish. Build it again with skqe build-db."));
            return;
        }
        const bool early = m_open.buildState == "early";
        m_buildPoll->setInterval(2000);
        if (early) m_buildPoll->start(); else m_buildPoll->stop();
        QString s = early ? t("panel.skqe.query.status.early",
                                "Early database: %1 plugins, %2 records. Names, FormIDs and filters work now; the record view reads "
                                "the plugin files. Questions, references and plugin checks arrive when the full build finishes.")
                                .arg(QLocale().toString(qlonglong(m_open.plugins)), QLocale().toString(qlonglong(m_open.forms)))
                          : t("panel.skqe.query.status.ready", "Ready: %1 plugins, %2 records.")
                                .arg(QLocale().toString(qlonglong(m_open.plugins)), QLocale().toString(qlonglong(m_open.forms)));
        if (m_open.assetSchema > 0) s += QLatin1Char(' ') + t("panel.skqe.query.status.assets", "Asset database attached.");
        else if (!m_open.assetError.empty()) s += QLatin1Char(' ') + t("panel.skqe.query.status.assets_failed", "Asset database not usable: ") + U(m_open.assetError);
        else s += QLatin1Char(' ') + t("panel.skqe.query.status.no_assets", "No asset database (the Files tab needs one).");
        m_answerLine->setText(s);
        if (!m_bar->text().trimmed().isEmpty() && !testMode()) ask(0);
    }

    // An early database: ask the worker what the build is doing. When the full database is about to
    // replace it ("superseded") the worker closes the file at once so the swap can happen, then the
    // panel reopens; a complete database ("") is reopened too (dbq, references and checks come with it).
    void checkBuildState() {
        if (m_pollPending) return;
        m_pollPending = true;
        QPointer<QueryPanel> self(this);
        m_worker.post([self](QueryData &d) {
            std::string st = d.BuildState();
            const bool reopen = st != "early";
            if (reopen) d.Close();
            QMetaObject::invokeMethod(qApp, [self, reopen] {
                if (!self) return;
                self->m_pollPending = false;
                if (!reopen) return;
                self->m_buildPoll->stop();
                self->m_swapTries = 40;
                self->m_answerLine->setText(t("panel.skqe.query.status.swapping", "The full database is replacing the early one..."));
                QTimer::singleShot(1500, self.data(), [self] { if (self) self->openDatabases(); });
            }, Qt::QueuedConnection);
        });
    }

    // ---- scope rail ----------------------------------------------------------------------
    void renderScope() {
        m_renderingScope = true;
        m_scopeList->clear();
        const QString f = m_scopeFilter->text().trimmed();
        const QColor warn = themeColor("warning", palette().color(QPalette::WindowText));
        const QColor dim = themeColor("placeholder", palette().color(QPalette::PlaceholderText));
        for (const auto &p : m_scope) {
            const QString nm = U(p.name);
            if (!f.isEmpty() && !nm.contains(f, Qt::CaseInsensitive)) continue;
            if (m_issuesOnly->isChecked() && p.issues == 0) continue;
            QString label = nm;
            if (p.issues > 0) label += QStringLiteral("   ! ") + U(p.issueText);
            auto *it = new QListWidgetItem(label, m_scopeList);
            it->setData(Qt::UserRole, qlonglong(p.no));
            it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
            it->setCheckState(m_excluded.count(p.no) ? Qt::Unchecked : Qt::Checked);
            QString tip = QStringLiteral("%1\n%2 records").arg(nm).arg(p.forms);
            if (p.loadOrder < 0) { it->setForeground(dim); tip += QStringLiteral("\nnot in the load order"); }
            else if (p.issues > 0) { it->setForeground(warn); tip += QStringLiteral("\n") + U(p.issueText); }
            it->setToolTip(tip);
        }
        m_renderingScope = false;
        renderScopeTitle();
    }
    void renderScopeTitle() {
        if (m_scope.empty()) {
            m_scopeTitle->setText(t("panel.skqe.query.scope.title_empty", "Load order"));
            return;
        }
        m_scopeTitle->setText(t("panel.skqe.query.scope.title", "Load order: %1 of %2 in scope")
                                  .arg(qlonglong(m_scope.size() - m_excluded.size())).arg(qlonglong(m_scope.size())));
    }

    // ---- chips --------------------------------------------------------------------------
    void renderChips() {
        for (auto *b : m_chipButtons) b->deleteLater();
        m_chipButtons.clear();
        std::vector<QueryData::Chip> chips;
        std::string rest;
        QueryData::SplitChips(S(m_bar->text()), &chips, &rest);
        for (size_t i = 0; i < chips.size(); ++i) {
            auto *b = new QToolButton(this);
            b->setObjectName(QStringLiteral("skqe.query.chip.%1").arg(int(i)));
            const QString txt = chips[i].value.empty() ? U(chips[i].key) : U(chips[i].key) + QLatin1Char(':') + U(chips[i].value);
            b->setText(txt + QStringLiteral("  x"));
            dataWidget(b);
            b->setAccessibleName(t("panel.skqe.query.a11y.chip", "Remove filter ") + txt);
            connect(b, &QToolButton::clicked, this, [this, i] { removeChip(int(i)); });
            m_chipBox->addWidget(b);
            m_chipButtons.push_back(b);
        }
    }
    void addChip(const QString &key, const QString &value) {
        QString t = m_bar->text().trimmed();
        t += (t.isEmpty() ? QString() : QStringLiteral(" ")) + key;
        if (!value.isEmpty()) t += QLatin1Char(':') + (value.contains(QLatin1Char(' ')) ? QLatin1Char('"') + value + QLatin1Char('"') : value);
        m_bar->setText(t);
        ask(0);
    }
    void removeChip(int index) {
        std::vector<QueryData::Chip> chips;
        std::string rest;
        QueryData::SplitChips(S(m_bar->text()), &chips, &rest);
        if (index < 0 || index >= int(chips.size())) return;
        chips.erase(chips.begin() + index);
        m_bar->setText(U(QueryData::JoinChips(chips, rest)));
        if (!m_bar->text().trimmed().isEmpty()) ask(0);
    }

    // ---- asking ---------------------------------------------------------------------------
    void setBusy(bool b) {
        m_busy = b;
        m_cancelButton->setEnabled(b);
        m_askButton->setEnabled(!b);
    }
    void ask(int64_t offset) {
        const QString q = m_bar->text().trimmed();
        if (q.isEmpty() || !m_open.ok) return;
        setSetting("last_question", q);
        const int gen = ++m_gen;
        m_offset = offset;
        setBusy(true);
        m_answerLine->setText(t("panel.skqe.query.status.asking", "Working..."));
        const std::string text = S(q);
        const std::set<int64_t> excluded = m_excluded;
        QPointer<QueryPanel> self(this);
        m_worker.post([self, gen, text, excluded, offset](QueryData &d) {
            Result r = d.Ask(text, excluded, offset, kPage);
            QMetaObject::invokeMethod(qApp, [self, gen, r, offset] {
                if (!self || gen != self->m_gen) return;   // cancelled or superseded
                self->takeResult(r, offset);
            }, Qt::QueuedConnection);
        });
    }
    void choose(int index) {
        const int gen = ++m_gen;
        m_offset = 0;
        setBusy(true);
        const std::set<int64_t> excluded = m_excluded;
        QPointer<QueryPanel> self(this);
        m_worker.post([self, gen, index, excluded](QueryData &d) {
            Result r = d.Choose(index, excluded, kPage);
            QMetaObject::invokeMethod(qApp, [self, gen, r] {
                if (!self || gen != self->m_gen) return;
                self->takeResult(r, 0);
            }, Qt::QueuedConnection);
        });
    }
    void cancel() {
        ++m_gen;                  // whatever comes back is dropped
        m_worker.clearQueue();
        m_worker.interrupt();
        setBusy(false);
        m_answerLine->setText(t("panel.skqe.query.status.cancelled", "Cancelled."));
    }
    void takeResult(const Result &r, int64_t offset) {
        setBusy(false);
        if (offset > 0 && r.kind == Result::Kind::Rows && m_result.kind == Result::Kind::Rows) {
            // "show more": append
            Result merged = m_result;
            merged.rows.insert(merged.rows.end(), r.rows.begin(), r.rows.end());
            merged.keys.insert(merged.keys.end(), r.keys.begin(), r.keys.end());
            merged.hiddenByScope += r.hiddenByScope;
            m_result = merged;
            m_offset = 0;
        } else {
            m_result = r;
        }
        ++m_answers;
        renderResult();
        if (r.openKey >= 0 && offset == 0) showRecord(r.openKey, true);
    }
    void renderResult() {
        const Result &r = m_result;
        // answer line
        QString line;
        switch (r.kind) {
        case Result::Kind::Rows:
            if (!r.interpreted.empty()) line = t("panel.skqe.query.result.understood", "Understood: ") + U(r.interpreted);
            if (!r.resolved.empty()) line += QStringLiteral(" | ") + U(r.resolved);
            if (!r.note.empty()) line += QStringLiteral(" | ") + U(r.note);
            break;
        case Result::Kind::Choices:
        case Result::Kind::Message:
        case Result::Kind::Error:
            line = U(r.message);
            if (!r.interpreted.empty()) line = U(r.interpreted) + QStringLiteral(" | ") + line;
            break;
        }
        if (m_answers > 0) m_answerLine->setText(line);
        // count
        if (r.kind == Result::Kind::Rows) {
            QString c = t("panel.skqe.query.result.count", "%1 shown of %2").arg(qlonglong(r.rows.size())).arg(qlonglong(r.total));
            if (r.hiddenByScope) c += QStringLiteral(", ") + t("panel.skqe.query.result.hidden", "%1 hidden by scope").arg(qlonglong(r.hiddenByScope));
            if (r.ms > 0) c += QStringLiteral("  (%1 ms)").arg(qlonglong(r.ms));
            m_resultCount->setText(c);
        } else {
            m_resultCount->clear();
        }
        m_moreButton->setVisible(r.kind == Result::Kind::Rows && int64_t(r.rows.size()) < r.total && r.source != "record");
        m_sqlView->setVisible(m_showSql->isChecked() && !r.sql.empty());
        m_sqlView->setText(U(r.sql));
        // choices
        m_choices->clear();
        m_choices->setVisible(r.kind == Result::Kind::Choices);
        for (size_t i = 0; i < r.choices.size(); ++i) {
            auto *it = new QListWidgetItem(QStringLiteral("%1  %2").arg(int(i + 1)).arg(U(r.choices[i])), m_choices);
            it->setData(Qt::UserRole, int(i));
        }
        // table
        m_model->clear();
        if (r.kind == Result::Kind::Rows) {
            QStringList heads;
            for (const auto &c : r.columns) heads << U(c);
            m_model->setHorizontalHeaderLabels(heads);
            m_table->setSortingEnabled(false);
            for (size_t i = 0; i < r.rows.size(); ++i) {
                QList<QStandardItem *> items;
                for (size_t c = 0; c < r.columns.size(); ++c) {
                    auto *it = new QStandardItem(c < r.rows[i].size() ? U(r.rows[i][c]) : QString());
                    if (c == 0) it->setData(qlonglong(i < r.keys.size() ? r.keys[i] : -1), Qt::UserRole);
                    items << it;
                }
                m_model->appendRow(items);
            }
            m_table->setSortingEnabled(true);
            m_table->resizeColumnsToContents();
            for (int c = 0; c < m_model->columnCount(); ++c)
                if (m_table->columnWidth(c) > 360) m_table->setColumnWidth(c, 360);
        }
        // facets
        m_facets->clear();
        std::vector<std::pair<std::string, int64_t>> fs(r.facets.begin(), r.facets.end());
        std::sort(fs.begin(), fs.end(), [](auto &a, auto &b) { return a.second > b.second; });
        for (const auto &[t, n] : fs) {
            auto *it = new QListWidgetItem(QStringLiteral("%1   %2").arg(U(t), -6).arg(QLocale().toString(qlonglong(n))), m_facets);
            it->setData(Qt::UserRole, U(t));
        }
    }
    void copyCsv() {
        if (m_result.kind != Result::Kind::Rows || testMode()) return;
        auto esc = [](const std::string &s) {
            QString q = U(s);
            if (q.contains(QLatin1Char(',')) || q.contains(QLatin1Char('"')) || q.contains(QLatin1Char('\n')))
                q = QLatin1Char('"') + q.replace(QLatin1String("\""), QLatin1String("\"\"")) + QLatin1Char('"');
            return q;
        };
        QString out;
        for (size_t c = 0; c < m_result.columns.size(); ++c) out += (c ? QStringLiteral(",") : QString()) + esc(m_result.columns[c]);
        out += QLatin1Char('\n');
        for (const auto &row : m_result.rows) {
            for (size_t c = 0; c < row.size(); ++c) out += (c ? QStringLiteral(",") : QString()) + esc(row[c]);
            out += QLatin1Char('\n');
        }
        QApplication::clipboard()->setText(out);
        status(t("panel.skqe.query.status.copied", "Copied %1 rows as CSV").arg(qlonglong(m_result.rows.size())));
    }

    // "Copy all" and "Open as table": every row of the current result, not only the rows shown. Rows past the
    // ones loaded are fetched the way "Show more" fetches them, into a copy (the view is left as it is).
    enum class Export { CopyTsv, OpenCsv };
    static QString TsvCell(const std::string &s) {
        QString q = U(s);
        q.replace(QLatin1Char('\t'), QLatin1Char(' ')).replace(QLatin1String("\r\n"), QLatin1String(" "));
        q.replace(QLatin1Char('\n'), QLatin1Char(' ')).replace(QLatin1Char('\r'), QLatin1Char(' '));
        return q;
    }
    static QString CsvCell(const std::string &s) {
        QString q = U(s);
        if (q.contains(QLatin1Char(',')) || q.contains(QLatin1Char('"')) || q.contains(QLatin1Char('\n')) || q.contains(QLatin1Char('\r')))
            q = QLatin1Char('"') + q.replace(QLatin1String("\""), QLatin1String("\"\"")) + QLatin1Char('"');
        return q;
    }
    static QString JoinTable(const Result &r, QChar sep, QString (*cell)(const std::string &)) {
        QString out;
        for (size_t c = 0; c < r.columns.size(); ++c) out += (c ? QString(sep) : QString()) + cell(r.columns[c]);
        out += QLatin1Char('\n');
        for (const auto &row : r.rows) {
            for (size_t c = 0; c < row.size(); ++c) out += (c ? QString(sep) : QString()) + cell(row[c]);
            out += QLatin1Char('\n');
        }
        return out;
    }
    void exportAll(Export kind) {
        if (m_result.kind != Result::Kind::Rows) return;
        const int64_t loaded = int64_t(m_result.rows.size());
        if (loaded >= m_result.total || m_result.source == "record") {
            exportRows(kind, m_result);
            return;
        }
        const int gen = ++m_exportGen;
        const std::string text = S(m_bar->text().trimmed());
        const std::set<int64_t> excluded = m_excluded;
        const int64_t rest = m_result.total - loaded;
        Result base = m_result;
        m_answerLine->setText(t("panel.skqe.query.status.fetching_all", "Fetching every row..."));
        QPointer<QueryPanel> self(this);
        m_worker.post([self, gen, text, excluded, loaded, rest, base, kind](QueryData &d) {
            Result r = d.Ask(text, excluded, loaded, rest);
            QMetaObject::invokeMethod(qApp, [self, gen, r, base, kind] {
                if (!self || gen != self->m_exportGen) return;
                if (r.kind != Result::Kind::Rows) {
                    self->status(t("panel.skqe.query.status.fetch_failed", "Could not fetch the remaining rows: ") + U(r.message));
                    return;
                }
                Result all = base;
                all.rows.insert(all.rows.end(), r.rows.begin(), r.rows.end());
                self->exportRows(kind, all);
            }, Qt::QueuedConnection);
        });
    }
    void exportRows(Export kind, const Result &r) {
        const qlonglong n = qlonglong(r.rows.size());
        if (kind == Export::CopyTsv) {
            if (!testMode()) QApplication::clipboard()->setText(JoinTable(r, QLatin1Char('\t'), &TsvCell));
            status(t("panel.skqe.query.status.copied_all", "Copied all %1 rows as tab-separated text").arg(n));
            return;
        }
        if (!m_host.invoke) return;
        QJsonObject o;
        o.insert(QStringLiteral("title"), U(r.interpreted.empty() ? std::string("Query result") : r.interpreted));
        o.insert(QStringLiteral("text"), JoinTable(r, QLatin1Char(','), &CsvCell));
        o.insert(QStringLiteral("lang"), QStringLiteral("csv"));
        const QByteArray js = QJsonDocument(o).toJson(QJsonDocument::Compact);
        char reply[256] = {0};
        m_host.invoke(m_host.host_ctx, "open_text", js.constData(), reply, int(sizeof reply));
        status(t("panel.skqe.query.status.opened_table", "Opened all %1 rows as a table").arg(n));
    }

    // ---- the record view ------------------------------------------------------------------
    void showRecord(int64_t key, bool pushHistory) {
        if (!m_open.ok) return;
        if (pushHistory && m_record.ok && m_record.key != key) m_history.push_back(m_record.key);
        const int gen = ++m_recGen;
        QPointer<QueryPanel> self(this);
        m_worker.post([self, gen, key](QueryData &d) {
            RecordView v = d.Record(key);
            QMetaObject::invokeMethod(qApp, [self, gen, v] {
                if (!self || gen != self->m_recGen) return;
                self->m_record = v;
                self->m_recordShownGen = gen;
                self->renderRecord();
            }, Qt::QueuedConnection);
            Inspect in = d.InspectRecord(key);
            QMetaObject::invokeMethod(qApp, [self, gen, in] {
                if (!self || gen != self->m_recGen) return;
                self->m_inspect = in;
                self->m_inspectShownGen = gen;
                self->renderInspect();
            }, Qt::QueuedConnection);
        });
    }
    void goBack() {
        if (m_history.empty()) return;
        const int64_t k = m_history.back();
        m_history.pop_back();
        showRecord(k, false);
    }
    void renderRecord() {
        m_backButton->setEnabled(!m_history.empty());
        m_fields->clear();
        const RecordView &v = m_record;
        if (!v.ok) {
            m_recordHead->setText(v.error.empty() ? t("panel.skqe.query.record.none", "Pick a row, or type a FormID.") : U(v.error));
            m_recordCopies->clear();
            m_folded->clear();
            m_copyForm->setEnabled(false);
            return;
        }
        m_copyForm->setEnabled(true);
        QString head = QStringLiteral("%1  %2").arg(U(v.type), U(v.edid));
        if (!v.name.empty()) head += QStringLiteral("  \"%1\"").arg(U(v.name));
        head += QStringLiteral("   %1").arg(U(v.form));
        if (v.deleted) head += QStringLiteral("   [") + t("panel.skqe.query.record.deleted", "deleted") + QLatin1Char(']');
        if (v.injected) head += QStringLiteral("   [") + t("panel.skqe.query.record.injected", "injected") + QLatin1Char(']');
        m_recordHead->setText(head);
        QString copies;
        for (size_t i = 0; i < v.copies.size(); ++i) copies += (i ? QStringLiteral("  ->  ") : QString()) + U(v.copies[i]);
        m_recordCopies->setText(t("panel.skqe.query.record.copies", "%1 copies: ").arg(qlonglong(v.copies.size())) + copies +
                                QStringLiteral("   (") + t("panel.skqe.query.record.winner_is", "winner ") + U(v.winner) + QLatin1Char(')'));
        const bool onlyDiff = m_modeDiff->isChecked(), winnerOnly = m_modeWinner->isChecked();
        const QColor warn = themeColor("warning", palette().color(QPalette::WindowText));
        const QColor accent = themeColor("accent", palette().color(QPalette::Highlight));
        int same = 0, absent = 0;
        for (const auto &f : v.fields) {
            if (f.state == FieldRow::State::Absent) { ++absent; continue; }
            if (onlyDiff && f.state == FieldRow::State::Same) { ++same; continue; }
            auto *it = new QTreeWidgetItem(m_fields);
            it->setText(0, U(f.label) + (f.description.empty() ? QString() : QStringLiteral("  ") + U(f.description)));
            QString fin = U(f.finalValue);
            if (fin.size() > 200) fin = fin.left(197) + QStringLiteral("...");
            it->setText(1, fin);
            it->setToolTip(1, U(f.fullValue.empty() ? f.finalValue : f.fullValue).replace(QStringLiteral(" | "), QStringLiteral("\n")));
            if (!winnerOnly) {
                QString how = f.state == FieldRow::State::Lost ? QStringLiteral("! LOST: ") + U(f.lostNote) + QStringLiteral("   ") + U(f.chain)
                                                               : U(f.chain);
                it->setText(2, how);
                it->setToolTip(2, how);
            }
            if (f.refKey > 0) {
                it->setData(0, Qt::UserRole, qlonglong(f.refKey));
                it->setForeground(1, accent);
            }
            if (f.state == FieldRow::State::Lost) for (int c = 0; c < 3; ++c) it->setForeground(c, warn);
        }
        m_fields->resizeColumnToContents(0);
        if (m_fields->columnWidth(0) > 320) m_fields->setColumnWidth(0, 320);
        m_fields->resizeColumnToContents(1);
        if (m_fields->columnWidth(1) > 260) m_fields->setColumnWidth(1, 260);
        QString fold;
        if (same) fold = t("panel.skqe.query.record.folded", "%1 fields are the same in every copy").arg(same);
        if (absent) fold += (fold.isEmpty() ? QString() : QStringLiteral("; ")) +
                            t("panel.skqe.query.record.absent", "%1 fields are not in any copy").arg(absent);
        m_folded->setText(fold);
    }

    // ---- the inspector -------------------------------------------------------------------
    void renderInspect() {
        const Inspect &in = m_inspect;
        m_inspectHead->setText(m_record.ok ? U(m_record.edid.empty() ? m_record.form : m_record.edid) : QString());
        m_refs->clear();
        auto addGroups = [&](const QString &title, int64_t total, const std::vector<skqe::panel::InspectGroup> &gs) {
            auto *top = new QTreeWidgetItem(m_refs, {title.arg(qlonglong(total))});
            for (const auto &g : gs) {
                auto *gi = new QTreeWidgetItem(top, {QStringLiteral("%1  %2").arg(qlonglong(g.items.size())).arg(U(g.title))});
                for (const auto &[txt, key] : g.items) {
                    auto *li = new QTreeWidgetItem(gi, {U(txt)});
                    li->setData(0, Qt::UserRole, qlonglong(key));
                }
            }
            top->setExpanded(true);
        };
        if (m_record.ok && m_open.buildState == "early") {
            new QTreeWidgetItem(m_refs, {t("panel.skqe.query.inspector.refs_later",
                                             "References are added when the full build finishes.")});
        } else if (m_record.ok) {
            addGroups(t("panel.skqe.query.inspector.uses", "Uses (%1)"), in.usesTotal, in.refsUses);
            addGroups(t("panel.skqe.query.inspector.used_by", "Used by (%1)"), in.usedByTotal, in.refsUsedBy);
        }
        m_files->clear();
        for (const auto &f : in.files) new QTreeWidgetItem(m_files, {U(f[0]), U(f[1]), U(f[2])});
        if (m_record.ok && in.files.empty())
            new QTreeWidgetItem(m_files, {t("panel.skqe.query.inspector.no_files", "This record names no files.")});
        m_issues->clear();
        for (const auto &f : in.issues) new QTreeWidgetItem(m_issues, {U(f[0]), U(f[1])});
        if (m_record.ok && in.issues.empty())
            new QTreeWidgetItem(m_issues, {t("panel.skqe.query.inspector.no_issues", "No issues found.")});
        m_text->clear();
        for (const auto &f : in.text) new QTreeWidgetItem(m_text, {U(f[0]), U(f[1]), U(f[2])});
        m_tabs->setTabText(2, t("panel.skqe.query.inspector.issues", "Issues") +
                                  (in.issues.empty() ? QString() : QStringLiteral(" (%1)").arg(qlonglong(in.issues.size()))));
        m_files->resizeColumnToContents(0);
        m_issues->resizeColumnToContents(0);
    }

    SkqePanelHost m_host;
    Worker m_worker;

    QLineEdit *m_bar, *m_scopeFilter;
    QPushButton *m_askButton, *m_cancelButton, *m_moreButton, *m_trayReview, *m_traySave, *m_trayUndo;
    QToolButton *m_backButton, *m_addChip, *m_scopeAll, *m_scopeNone, *m_copyCsv, *m_showSql, *m_modeDiff, *m_modeAll,
        *m_modeWinner, *m_copyForm;
    QMenu *m_addChipMenu;
    QHBoxLayout *m_chipBox;
    std::vector<QToolButton *> m_chipButtons, m_viewButtons;
    QLabel *m_chipsLabel, *m_viewsLabel, *m_answerLine, *m_scopeTitle, *m_facetsTitle, *m_resultTitle, *m_resultCount,
        *m_sqlView, *m_recordTitle, *m_recordHead, *m_recordCopies, *m_folded, *m_inspectTitle, *m_inspectHead, *m_trayLabel;
    QCheckBox *m_issuesOnly;
    QListWidget *m_scopeList, *m_facets, *m_choices;
    QTableView *m_table;
    QStandardItemModel *m_model;
    QTreeWidget *m_fields, *m_refs, *m_files, *m_issues, *m_text;
    QTabWidget *m_tabs;
    QButtonGroup *m_modeGroup;
    QSplitter *m_hsplit, *m_vsplit;
    std::vector<QWidget *> m_viewParts;

    std::map<std::string, std::shared_ptr<std::atomic<bool>>> m_reqFlags;   // GUI thread: requests queued or running
    std::mutex m_runMu;
    std::string m_runningId;                 // guarded by m_runMu
    std::map<std::string, int> m_idToken;    // request_id of a query.run -> its cursor token
    std::map<int, CursorInfo> m_cursors;     // GUI thread: query.more cursors by token
    int m_tokenSeq = 0, m_dbGen = 0, m_fallbackShown = 0;
    bool m_hostShowsResults = true;
    bool m_testSink = false;   // selftest: deliver() only records payloads
    std::vector<QByteArray> m_delivered;     // test mode: every payload handed to the host (clearable)
    std::vector<QByteArray> m_allDelivered;  // test mode: the same, never cleared (last 256)
    QToolButton *m_openSql = nullptr;
    QToolButton *m_copyAll = nullptr, *m_openTable = nullptr;
    int m_exportGen = 0;

    OpenResult m_open;
    bool m_opened = false;
    std::vector<ScopePlugin> m_scope;
    std::set<int64_t> m_excluded;
    bool m_renderingScope = false;
    Result m_result;
    int64_t m_offset = 0;
    RecordView m_record;
    Inspect m_inspect;
    std::vector<int64_t> m_history;
    int m_gen = 0, m_recGen = 0;
    int m_answers = 0, m_recordShownGen = 0, m_inspectShownGen = 0;
    bool m_busy = false;
    bool m_sized = false;
    QTimer *m_buildPoll = nullptr;
    bool m_pollPending = false;
    int m_swapTries = 0;   // reopen attempts left while the full database replaces the early one
};

}  // namespace

// ---- C ABI ---------------------------------------------------------------------------------

extern "C" {

SKQE_PANEL_EXPORT uint32_t skqe_panel_api_version(void) { return SKQE_PANEL_API_VERSION; }

SKQE_PANEL_EXPORT int skqe_panel_info(SkqePanelInfo *out) {
    if (!out) return 0;
    out->id = kPanelId;
    out->title_key = "panel.skqe.query.panel.title";
    out->title_fallback = "Query";
    out->version = kVersion;
    if (SKQE_PANEL_HAS_FIELD(out, SkqePanelInfo, max_db_schema)) {
        out->min_db_schema = kMinSchema;
        out->max_db_schema = kMaxSchema;
    }
    return 1;
}

SKQE_PANEL_EXPORT void *skqe_panel_create(const SkqePanelHost *host, void *parent) {
    try {
        if (!host) return nullptr;
        skqe_panel::init(host);
        SkqePanelHost h{};
        std::memcpy(&h, host, host->struct_size < sizeof(h) ? host->struct_size : sizeof(h));
        return new QueryPanel(h, static_cast<QWidget *>(parent));
    } catch (...) {
        return nullptr;
    }
}

SKQE_PANEL_EXPORT void skqe_panel_shutdown(void) {
    // The worker thread belongs to the widget and stops in its destructor.
}

SKQE_PANEL_EXPORT int skqe_panel_command(void *panel_qwidget, const char *verb, const char *json, char *out, int cap) {
    try {
        auto *p = qobject_cast<QueryPanel *>(static_cast<QWidget *>(panel_qwidget));
        if (!p || !verb) return 2;
        return p->command(QByteArray(verb), QByteArray(json ? json : "{}"), out, cap);
    } catch (...) {
        return 2;
    }
}

static int fail(char *report, int cap, const std::string &msg) {
    if (report && cap > 0) std::snprintf(report, cap, "%s", msg.c_str());
    return 1;
}

// Needs the tiny test databases (skqe_tests --make-tiny): Tiny.esm + TinyPatch.esp.
SKQE_PANEL_EXPORT int skqe_panel_selftest(const SkqePanelHost *host, void *panel_qwidget, char *report, int cap) {
    try {
        auto *p = qobject_cast<QueryPanel *>(static_cast<QWidget *>(panel_qwidget));
        if (!p) return fail(report, cap, "panel widget is not a QueryPanel");
        if (SKQE_PANEL_HAS_FIELD(host, SkqePanelHost, test_mode) && host->test_mode && !host->test_mode(host->host_ctx))
            return fail(report, cap, "host did not report test mode");
        if (p->hostPath("plugins_db").isEmpty())
            return fail(report, cap, "needs --path plugins_db (the tiny test database: skqe_tests --make-tiny)");
        if (!p->waitOpen(20000)) return fail(report, cap, "the database did not open in 20 s");
        if (!p->openError().isEmpty()) return fail(report, cap, "open failed: " + S(p->openError()));
        if (p->dbSchema() < kMinSchema || p->dbSchema() > kMaxSchema)
            return fail(report, cap, "database schema " + std::to_string(p->dbSchema()) + " is not 19");
        if (p->scopeCount() < 2) return fail(report, cap, "the scope rail lists fewer than 2 plugins");

        // 1. A short FormID (id: chip) finds TinySword and TinyDagger's neighbours.
        if (!p->askAndWait(QStringLiteral("id:801"), 15000)) return fail(report, cap, "id:801 gave no answer in 15 s");
        {
            const Result &r = p->lastResult();
            if (r.kind != Result::Kind::Rows || r.rows.empty()) return fail(report, cap, "id:801 found no rows: " + r.message);
            bool sword = false;
            for (const auto &row : r.rows)
                for (const auto &c : row) if (c == "TinySword") sword = true;
            if (!sword) return fail(report, cap, "id:801 did not list TinySword");
        }
        // 2. The record view: TinySword's damage goes Tiny.esm -> TinyPatch.esp 12.
        const int64_t swordKey = 0x801;   // Tiny.esm is plugin_no 0 in the tiny load order
        if (!p->openAndWait(swordKey, 15000)) return fail(report, cap, "record Tiny.esm:000801 did not open in 15 s");
        {
            const RecordView &v = p->lastRecord();
            if (!v.ok) return fail(report, cap, "record view: " + v.error);
            if (v.copies.size() != 2) return fail(report, cap, "TinySword should have 2 copies, has " + std::to_string(v.copies.size()));
            if (v.winner != "TinyPatch.esp") return fail(report, cap, "winner should be TinyPatch.esp, is " + v.winner);
            bool damage = false;
            for (const auto &f : v.fields)
                if (f.state == FieldRow::State::Changed && f.finalValue == "12" && f.chain.find("TinyPatch.esp 12") != std::string::npos)
                    damage = true;
            if (!damage) return fail(report, cap, "no changed field ends in TinyPatch.esp 12 (the damage override)");
        }
        // 3. A typed FormID opens the record at once.
        if (!p->askAndWait(QStringLiteral("Tiny.esm:000802"), 15000)) return fail(report, cap, "FormID lookup gave no answer");
        if (p->lastResult().openKey != 0x802) return fail(report, cap, "Tiny.esm:000802 did not resolve to one record");
        // 4. Cancel: the answer of a cancelled question never shows and the panel is idle.
        if (!p->cancelTest(10000)) return fail(report, cap, "cancel left the panel busy or showed the cancelled answer");
        // 5. Host -> panel commands.
        char reply[64];
        if (p->command("no.such.verb", "{}", reply, sizeof reply) != 1) return fail(report, cap, "unknown verb was not answered 1");
        if (p->command("record.selected", "{}", reply, sizeof reply) != 2) return fail(report, cap, "record.selected without args was not answered 2");
        if (p->command("focus.query", "{\"text\":\"iron sword\"}", reply, sizeof reply) != 0 || p->barText() != QLatin1String("iron sword"))
            return fail(report, cap, "focus.query did not reach the bar");
        if (p->command("record.selected", "{\"plugin\":\"TinyPatch.esp\",\"formid\":\"0x00000800\"}", reply, sizeof reply) != 0)
            return fail(report, cap, "record.selected was not handled");
        // TinyPatch.esp's own TinyDagger (0x01000800 in the file = plugin_no 1 << 24 | 0x800)
        const int64_t daggerKey = (int64_t(1) << 24) | 0x800;
        const bool shown = [&] {
            QEventLoop loop;
            QTimer t;
            t.setInterval(10);
            QObject::connect(&t, &QTimer::timeout, &loop, [&] { if (p->lastRecord().key == daggerKey) loop.quit(); });
            QTimer::singleShot(10000, &loop, &QEventLoop::quit);
            t.start();
            loop.exec();
            return p->lastRecord().key == daggerKey && p->lastRecord().ok;
        }();
        if (!shown) return fail(report, cap, "record.selected TinyPatch.esp:000800 did not show TinyDagger");
        {   // the results contract: query.run / more / cancel -> show_result JSON (validated), every cell kind and state
            const QByteArray fx = qgetenv("SKQE_QUERY_FIXTURE_DIR");
            const std::string e = p->resultsSelfTest(QString::fromLocal8Bit(fx));
            if (!e.empty()) return fail(report, cap, "results contract: " + e);
        }
        if (report && cap > 0)
            std::snprintf(report, cap, "short-id search ok, record view ok (damage chain), FormID lookup ok, cancel ok, commands ok, "
                                       "results contract ok (run/more/cancel, list/timeline/record/error, all kinds and states)");
        return 0;
    } catch (...) {
        return fail(report, cap, "exception in selftest");
    }
}

}  // extern "C"

#include "query_panel.moc"
