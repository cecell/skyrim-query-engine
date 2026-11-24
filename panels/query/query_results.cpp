#include "query_results.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <set>

namespace skqe::panel {
namespace {

QString U(const std::string& s) { return QString::fromUtf8(s.data(), int(s.size())); }

QJsonObject Obj(const char* kind) {
    QJsonObject o;
    o.insert(QStringLiteral("kind"), QLatin1String(kind));
    return o;
}

// "Plugin.esm:012EB7" optionally "EDID [TYPE Plugin.esm:012EB7]". Returns false when not a FormID string.
struct FormText { QString formid, edid, name; };
bool ParseForm(const QString& text, FormText* out) {
    static const QRegularExpression whole(QStringLiteral(R"(^\s*([^:\[\]]+\.(?:esm|esp|esl)):((?:0[xX])?[0-9A-Fa-f]{6,8})\s*$)"),
                                          QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression bracketed(QStringLiteral(R"(^\s*(.*?)\s*\[(?:\w+\s+)?([^:\[\]]+\.(?:esm|esp|esl)):((?:0[xX])?[0-9A-Fa-f]{6,8})\]\s*$)"),
                                              QRegularExpression::CaseInsensitiveOption);
    auto m = whole.match(text);
    if (m.hasMatch()) {
        out->formid = m.captured(1) + QLatin1Char(':') + m.captured(2);
        out->edid.clear();
        out->name.clear();
        return true;
    }
    static const QRegularExpression inline_(QStringLiteral(R"re(^\s*([^:\[\]]+\.(?:esm|esp|esl)):((?:0[xX])?[0-9A-Fa-f]{6,8})\s+([^\s"][^\s]*)(?:\s+"(.*)")?\s*$)re"),
                                            QRegularExpression::CaseInsensitiveOption);
    m = inline_.match(text);
    if (m.hasMatch()) {
        out->formid = m.captured(1) + QLatin1Char(':') + m.captured(2);
        out->edid = m.captured(3);
        out->name = m.captured(4);
        return true;
    }
    m = bracketed.match(text);
    if (m.hasMatch()) {
        out->formid = m.captured(2) + QLatin1Char(':') + m.captured(3);
        out->edid = m.captured(1);
        out->name.clear();
        return true;
    }
    return false;
}

QJsonObject RecordCell(const QString& formid, const QString& edid, const QString& name) {
    QJsonObject o = Obj("record");
    o.insert(QStringLiteral("formid"), formid);
    o.insert(QStringLiteral("edid"), edid);
    o.insert(QStringLiteral("name"), name);
    return o;
}

bool IsInt(const QString& s, qlonglong* v = nullptr) {
    bool ok = false;
    const qlonglong x = s.trimmed().toLongLong(&ok, 10);
    if (ok && v) *v = x;
    return ok && !s.trimmed().isEmpty() && !s.trimmed().startsWith(QLatin1Char('+'));
}
bool IsReal(const QString& s, double* v = nullptr) {
    static const QRegularExpression re(QStringLiteral(R"(^-?\d+\.\d+(?:[eE][-+]?\d+)?$)"));
    if (!re.match(s.trimmed()).hasMatch()) return false;
    if (v) *v = s.trimmed().toDouble();
    return true;
}
bool IsPlugin(const QString& s) {
    const QString l = s.trimmed().toLower();
    return l.size() > 4 && (l.endsWith(QLatin1String(".esm")) || l.endsWith(QLatin1String(".esp")) || l.endsWith(QLatin1String(".esl")));
}
bool IsAssetPath(const QString& s) {
    static const QRegularExpression re(QStringLiteral(R"(\.(nif|dds|tga|png|wav|xwm|fuz|lip|pex|psc|swf|hkx|hkt|kf|egm|egt|tri|btr|bto|bsa|ba2|ini|json|txt|seq|strings|dlstrings|ilstrings)$)"),
                                       QRegularExpression::CaseInsensitiveOption);
    return re.match(s.trimmed()).hasMatch();
}

// ---- the record flags (header) -------------------------------------------------------------------
QJsonObject RecordFlagsCell(const QString& text) {
    bool ok = false;
    QString t = text.trimmed();
    if (t.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) t = t.mid(2);
    const qulonglong v = t.toULongLong(&ok, 16);
    QJsonObject o = Obj("flags");
    o.insert(QStringLiteral("value"), qint64(ok ? v : 0));
    static const struct { uint32_t bit; const char* name; } names[] = {
        {0x1, "Master"}, {0x20, "Deleted"}, {0x40, "Localized / Hit Self"}, {0x80, "Light Master"}, {0x400, "Persistent"},
        {0x800, "Initially Disabled"}, {0x1000, "Ignored"}, {0x40000, "Compressed"}, {0x80000, "Cant Wait"}};
    QJsonArray n;
    for (const auto& f : names) if (ok && (v & f.bit)) n.append(QLatin1String(f.name));
    o.insert(QStringLiteral("names"), n);
    return o;
}

// A list of "N items: a | b" (the record view's list fields).
QJsonObject ListCellFromText(const QString& text) {
    QJsonObject o = Obj("list");
    const int colon = text.indexOf(QLatin1String(": "));
    o.insert(QStringLiteral("summary"), colon >= 0 ? text.left(colon) : text);
    QJsonArray items;
    if (colon >= 0)
        for (const QString& part : text.mid(colon + 2).split(QLatin1String(" | "))) {
            FormText f;
            if (ParseForm(part, &f)) items.append(RecordCell(f.formid, f.edid, QString()));
            else items.append(part);
        }
    o.insert(QStringLiteral("items"), items);
    return o;
}

// ---- list-layout columns -------------------------------------------------------------------------
struct ColInfo { QString name, kind; };

QString GuessKind(const std::string& nameStd, const std::vector<std::vector<std::string>>& rows, size_t c) {
    const QString name = U(nameStd).toLower();
    static const QRegularExpression plugRe(QStringLiteral("\\.(?:esm|esp|esl):"));
    bool any = false, allRecord = true, allPlugin = true, allInt = true, allReal = true, allFile = true, allList = true, allPath = true;
    for (const auto& row : rows) {
        if (c >= row.size() || row[c].empty()) continue;
        any = true;
        const QString v = U(row[c]);
        FormText f;
        if (!ParseForm(v, &f)) allRecord = false;
        if (!IsPlugin(v)) allPlugin = false;
        if (!IsInt(v)) allInt = false;
        if (!IsReal(v) && !IsInt(v)) allReal = false;
        if (!IsAssetPath(v)) allFile = false;
        if (!(v.contains(QLatin1String(" items: ")) || v.contains(QLatin1String(" item: ")))) allList = false;
        if (!(v.contains(QLatin1String(" -> ")) || v.contains(QLatin1String(" > "))) || v.count(plugRe) < 2) allPath = false;
    }
    if (!any) return name == QLatin1String("form") || name == QLatin1String("record") ? QStringLiteral("record") : QStringLiteral("text");
    if (allRecord) return QStringLiteral("record");
    if (allPath) return QStringLiteral("path");
    if (allList) return QStringLiteral("list");
    if (allPlugin) return QStringLiteral("plugin");
    if (allFile) return QStringLiteral("file");
    if (name.contains(QLatin1Char('%')) || name.contains(QLatin1String("chance")) || name.contains(QLatin1String("percent")))
        if (allReal) return QStringLiteral("percent");
    if (allInt) return QStringLiteral("int");
    if (allReal) return QStringLiteral("real");
    return QStringLiteral("text");
}

int FindColumn(const std::vector<std::string>& cols, std::initializer_list<const char*> names) {
    for (size_t i = 0; i < cols.size(); ++i) {
        const QString l = U(cols[i]).toLower();
        for (const char* n : names) if (l == QLatin1String(n)) return int(i);
    }
    return -1;
}

QJsonValue ListCell(const QString& kind, const std::string& colName, bool firstFile, const std::vector<std::string>& row, size_t c, int edidCol, int nameCol, int whereCol, int statusCol) {
    const QString v = c < row.size() ? U(row[c]) : QString();
    auto sib = [&](int col) { return col >= 0 && size_t(col) < row.size() ? U(row[size_t(col)]) : QString(); };
    if (kind == QLatin1String("record")) {
        FormText f;
        if (!ParseForm(v, &f)) return v;
        return RecordCell(f.formid, f.edid.isEmpty() ? sib(edidCol) : f.edid, f.name.isEmpty() ? sib(nameCol) : f.name);
    }
    if (kind == QLatin1String("int")) { qlonglong x; return IsInt(v, &x) ? QJsonValue(qint64(x)) : QJsonValue(v); }
    if (kind == QLatin1String("real") || kind == QLatin1String("percent")) {
        double d; qlonglong x;
        if (IsReal(v, &d)) return d;
        if (IsInt(v, &x)) return double(x);
        return v;
    }
    if (kind == QLatin1String("list")) return v.isEmpty() ? QJsonValue(v) : QJsonValue(ListCellFromText(v));
    if (kind == QLatin1String("path")) {
        QJsonObject o = Obj("path");
        QJsonArray items;
        for (const QString& part : v.split(QRegularExpression(QStringLiteral("\\s*(?:->|>)\\s*")))) {
            FormText f;
            if (ParseForm(part, &f)) items.append(RecordCell(f.formid, f.edid, QString()));
            else items.append(part);
        }
        o.insert(QStringLiteral("items"), items);
        return o;
    }
    if (kind == QLatin1String("file")) {
        if (v.isEmpty()) return v;
        QJsonObject o = Obj("file");
        o.insert(QStringLiteral("path"), v);
        o.insert(QStringLiteral("where"), firstFile ? sib(whereCol) : QString());   // where describes the first file column (the mesh, the mod copy)
        const QString lc = U(colName).toLower();
        QString status = QStringLiteral("ok");
        if (lc == QLatin1String("file") || lc == QLatin1String("path")) {      // a result about one file: its own status column
            if (statusCol >= 0 && sib(statusCol).toLower() == QLatin1String("missing")) status = QStringLiteral("missing");
        } else if (!firstFile && statusCol >= 0) {                             // a second file column (the texture next to its mesh): the status column is its
            if (sib(statusCol).toLower() != QLatin1String("ok")) status = QStringLiteral("missing");   // "missing" / "not loaded"
        }                                                                      // the first one (the mesh) exists: it is a row of the files table
        o.insert(QStringLiteral("status"), status);
        return o;
    }
    return v;   // plugin, text
}

QJsonArray Columns(const std::vector<ColInfo>& cols) {
    QJsonArray a;
    for (const auto& c : cols) {
        QJsonObject o;
        o.insert(QStringLiteral("name"), c.name);
        o.insert(QStringLiteral("kind"), c.kind);
        a.append(o);
    }
    return a;
}

QJsonArray Notes(const ResultEnv& env, const std::string& extra) {
    QJsonArray n;
    for (const auto& s : env.notes) n.append(U(s));
    if (!extra.empty()) n.append(U(extra));
    return n;
}

QJsonObject Base(const ResultEnv& env, const char* layout) {
    QJsonObject o;
    o.insert(QStringLiteral("result_version"), kResultVersion);
    o.insert(QStringLiteral("request_id"), U(env.requestId));
    o.insert(QStringLiteral("layout"), QLatin1String(layout));
    o.insert(QStringLiteral("question"), U(env.question));
    o.insert(QStringLiteral("db"), QStringLiteral("plugins"));
    return o;
}

void ApplyEarly(QJsonObject* o, const ResultEnv& env) {
    if (env.buildState == "early") o->insert(QStringLiteral("partial"), true);
}

}  // namespace

// True when the SQL reads the attached asset database: a table qualified with "assets." or one of the asset
// database's own tables after FROM or JOIN. The plugin database has none of these names.
bool UsesAssetsDb(const std::string& sql) {
    static const QRegularExpression re(QStringLiteral(
        R"(\bassets\.[A-Za-z_]|\b(?:FROM|JOIN)\s+(?:archives|audio|conflicts|dds|facegen|files|hkx|hkx_names|lip|nif|nif_textures|paths|pex|roots|tga|tri|tri_morphs|voice|winning_files)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    return re.match(QString::fromUtf8(sql.data(), int(sql.size()))).hasMatch();
}

namespace {

QString Understood(const Result& r) {
    QString s = U(r.interpreted);
    if (!r.resolved.empty()) s += (s.isEmpty() ? QString() : QStringLiteral(" | ")) + U(r.resolved);
    return s;
}

}  // namespace

QByteArray ToPayload(const QJsonObject& o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }

QJsonObject ListResultJson(const Result& r, const ResultEnv& env, int64_t offset, int64_t pageSize, bool append,
                           const std::function<std::string(int64_t)>& cursorFor, size_t* rowsUsed) {
    QJsonObject o = Base(env, "list");
    o.insert(QStringLiteral("understood"), Understood(r));
    o.insert(QStringLiteral("sql"), r.sql.empty() ? QStringLiteral("-- no SQL ran: answered from the plugin database directly") : U(r.sql));
    if (env.assetsAttached && UsesAssetsDb(r.sql)) {
        o.insert(QStringLiteral("db"), QStringLiteral("both"));
        o.insert(QStringLiteral("assets_alias"), QStringLiteral("assets"));
    }
    const int edidCol = FindColumn(r.columns, {"edid"}), nameCol = FindColumn(r.columns, {"name"});
    const int whereCol = FindColumn(r.columns, {"where", "mesh_from", "found in", "loaded_from", "location", "source", "archive"});
    const int statusCol = FindColumn(r.columns, {"status"});
    std::vector<ColInfo> cols;
    for (size_t c = 0; c < r.columns.size(); ++c) cols.push_back({U(r.columns[c]), GuessKind(r.columns[c], r.rows, c)});
    size_t firstFileCol = cols.size();
    for (size_t c = 0; c < cols.size(); ++c) if (cols[c].kind == QLatin1String("file")) { firstFileCol = c; break; }
    o.insert(QStringLiteral("columns"), Columns(cols));
    QJsonArray rows;
    size_t bytes = 0, used = 0;
    for (const auto& row : r.rows) {
        QJsonArray cells;
        for (size_t c = 0; c < cols.size(); ++c) cells.append(ListCell(cols[c].kind, r.columns[c], c == firstFileCol, row, c, edidCol, nameCol, whereCol, statusCol));
        const size_t sz = size_t(QJsonDocument(cells).toJson(QJsonDocument::Compact).size()) + 1;
        if (bytes + sz > size_t(kMaxPayloadBytes) - 64 * 1024 && used > 0) break;
        bytes += sz;
        rows.append(cells);
        ++used;
    }
    if (rowsUsed) *rowsUsed = used;
    o.insert(QStringLiteral("rows"), rows);
    o.insert(QStringLiteral("total"), qint64(r.total));
    const bool trimmed = used < r.rows.size();
    const int64_t nextOffset = trimmed ? offset + int64_t(used) : offset + pageSize;
    if (nextOffset < r.total && cursorFor) o.insert(QStringLiteral("next"), U(cursorFor(nextOffset)));
    o.insert(QStringLiteral("append"), append);
    ApplyEarly(&o, env);
    o.insert(QStringLiteral("notes"), Notes(env, r.note));
    return o;
}

QJsonObject TimelineResultJson(const RecordView& v, const ResultEnv& env, bool allFields, bool recordLayout) {
    QJsonObject o = Base(env, recordLayout ? "record" : "timeline");
    o.insert(QStringLiteral("understood"), U("the record " + v.form + (v.edid.empty() ? std::string() : " (" + v.edid + ", " + v.type + ")") +
                                           ", one row per plugin copy, in load order"));
    o.insert(QStringLiteral("sql"), QStringLiteral("SELECT p.name AS plugin, f.edid, f.type, f.flags, f.is_winner FROM forms f "
                                                    "JOIN plugins p USING(plugin_no) WHERE f.form_key = %1 ORDER BY coalesce(p.load_order, 1000000 + f.plugin_no)")
                                         .arg(qlonglong(v.key)));
    std::vector<ColInfo> cols{{QStringLiteral("plugin"), QStringLiteral("plugin")}};
    std::vector<const FieldRow*> fields;
    for (const auto& f : v.fields) {
        if (f.state == FieldRow::State::Absent) continue;   // in no copy
        const bool differs = f.state == FieldRow::State::Changed || f.state == FieldRow::State::Lost;
        if (!allFields && !differs) continue;
        fields.push_back(&f);
    }
    auto fieldKind = [&](const FieldRow& f) {
        if (f.label == "Record Flags") return QStringLiteral("flags");
        if (f.isList) return QStringLiteral("list");
        bool any = false, allRec = true, allInt = true, allReal = true;
        for (const auto& s : f.perCopy) {
            if (s.empty()) continue;
            any = true;
            FormText ft;
            if (!ParseForm(U(s), &ft)) allRec = false;
            if (!IsInt(U(s))) allInt = false;
            if (!IsReal(U(s)) && !IsInt(U(s))) allReal = false;
        }
        if (!any) return QStringLiteral("text");
        if (allRec) return QStringLiteral("record");
        if (allInt) return QStringLiteral("int");
        if (allReal) return QStringLiteral("real");
        return QStringLiteral("text");
    };
    std::vector<QString> kinds;
    for (const FieldRow* f : fields) {
        kinds.push_back(fieldKind(*f));
        cols.push_back({U(f->label), kinds.back()});
    }
    o.insert(QStringLiteral("columns"), Columns(cols));
    QJsonArray rows;
    const size_t nc = v.copies.size();
    for (size_t ci = 0; ci < nc; ++ci) {
        QJsonArray cells;
        cells.append(QJsonValue(U(v.copies[ci])));
        for (size_t fi = 0; fi < fields.size(); ++fi) {
            const FieldRow& f = *fields[fi];
            const std::string raw = ci < f.perCopy.size() ? f.perCopy[ci] : std::string();
            QString state;
            if (raw.empty()) state = QStringLiteral("absent");
            else {
                // the previous copy that has the field decides: same value = same, different = changed
                int prev = -1;
                for (int pi = int(ci) - 1; pi >= 0; --pi) if (!f.perCopy[size_t(pi)].empty()) { prev = pi; break; }
                state = prev < 0 || f.perCopy[size_t(prev)] == raw ? QStringLiteral("same") : QStringLiteral("changed");
                if (f.state == FieldRow::State::Lost && ci + 1 == nc) state = QStringLiteral("lost");
            }
            const QString kind = kinds[fi];
            QJsonObject cell;
            if (state == QLatin1String("absent")) {
                cell = Obj("text");
                cell.insert(QStringLiteral("value"), QString());
            } else if (kind == QLatin1String("flags")) {
                cell = RecordFlagsCell(U(raw));
            } else if (kind == QLatin1String("list")) {
                cell = ListCellFromText(U(raw));
            } else if (kind == QLatin1String("record")) {
                FormText ft;
                ParseForm(U(raw), &ft);
                cell = RecordCell(ft.formid, ft.edid, ft.name);
            } else if (kind == QLatin1String("int")) {
                cell = Obj("int");
                cell.insert(QStringLiteral("value"), qint64(U(raw).trimmed().toLongLong()));
            } else if (kind == QLatin1String("real")) {
                cell = Obj("real");
                cell.insert(QStringLiteral("value"), U(raw).trimmed().toDouble());
            } else {
                cell = Obj("text");
                cell.insert(QStringLiteral("value"), U(raw));
            }
            cell.insert(QStringLiteral("state"), state);
            if (state == QLatin1String("lost") && !f.lostNote.empty()) cell.insert(QStringLiteral("note"), U(f.lostNote));
            cells.append(cell);
        }
        rows.append(cells);
    }
    o.insert(QStringLiteral("rows"), rows);
    o.insert(QStringLiteral("total"), qint64(nc));
    o.insert(QStringLiteral("append"), false);
    o.insert(QStringLiteral("row_label"), 0);
    o.insert(QStringLiteral("differs_only"), !allFields && !recordLayout);
    QJsonArray notes = Notes(env, std::string());
    if (v.injected) notes.append(QStringLiteral("injected: the plugin this FormID names does not contain the record"));
    if (!allFields && fields.empty()) notes.append(QStringLiteral("no field differs between the copies"));
    o.insert(QStringLiteral("notes"), notes);
    ApplyEarly(&o, env);
    return o;
}

QJsonObject ErrorResultJson(const ResultEnv& env, const std::string& kind, const std::string& message,
                            const std::vector<std::pair<std::string, std::string>>& choices) {
    QJsonObject o = Base(env, "list");
    o.insert(QStringLiteral("understood"), U(message));
    o.insert(QStringLiteral("sql"), QStringLiteral("-- no SQL ran: %1").arg(U(kind)));   // always present, never empty
    o.insert(QStringLiteral("columns"), QJsonArray());
    o.insert(QStringLiteral("rows"), QJsonArray());
    o.insert(QStringLiteral("total"), 0);
    o.insert(QStringLiteral("append"), false);
    QJsonObject e;
    e.insert(QStringLiteral("message"), U(message));
    e.insert(QStringLiteral("kind"), U(kind));
    if (!choices.empty()) {
        QJsonArray ch;
        for (const auto& [label, text] : choices) {
            QJsonObject c;
            c.insert(QStringLiteral("label"), U(label));
            c.insert(QStringLiteral("text"), U(text));
            ch.append(c);
        }
        e.insert(QStringLiteral("choices"), ch);
    }
    o.insert(QStringLiteral("error"), e);
    ApplyEarly(&o, env);
    if (!env.notes.empty()) o.insert(QStringLiteral("notes"), Notes(env, std::string()));
    return o;
}

QJsonObject NonRowsResultJson(const Result& r, const ResultEnv& env) {
    if (r.kind == Result::Kind::Choices) {
        std::vector<std::pair<std::string, std::string>> ch;
        for (const auto& c : r.choices) ch.push_back({c, c});   // the choice text is what dbq understood: re-asking it runs it
        QJsonObject o = ErrorResultJson(env, "not_understood", r.message, ch);
        if (!r.sql.empty()) o.insert(QStringLiteral("sql"), U(r.sql));
        return o;
    }
    if (r.kind == Result::Kind::Message && r.info) {   // "3 records": one row, one column
        Result one;
        one.kind = Result::Kind::Rows;
        one.interpreted = r.interpreted;
        one.resolved = r.resolved;
        one.note = r.note;
        one.sql = r.sql;
        one.columns = {"answer"};
        one.rows = {{r.message}};
        one.total = 1;
        return ListResultJson(one, env, 0, 1, false, nullptr);
    }
    if ((r.message.find("asset database") != std::string::npos || r.message.find("both databases") != std::string::npos) && r.kind != Result::Kind::Rows)
        return ErrorResultJson(env, "no_database", r.message);   // "needs an asset database (skqe build-assets)"
    if (r.kind == Result::Kind::Message) {
        if (!env.buildState.empty() && r.source == "dbq") return ErrorResultJson(env, "early_database", r.message);
        if (r.message.rfind("No plugin database", 0) == 0) return ErrorResultJson(env, "no_database", r.message);
        return ErrorResultJson(env, "not_understood", r.message);
    }
    if (r.message.rfind("No plugin database", 0) == 0) return ErrorResultJson(env, "no_database", r.message);
    return ErrorResultJson(env, "sql", r.message);
}

QJsonObject StaleResultJson(const std::string& requestId) {
    QJsonObject o;
    o.insert(QStringLiteral("result_version"), kResultVersion);
    o.insert(QStringLiteral("request_id"), U(requestId));
    o.insert(QStringLiteral("stale"), true);
    return o;
}

// ---- validation (used by the selftest) -------------------------------------------------------------
namespace {
const std::set<QString>& CellKinds() {
    static const std::set<QString> k{QStringLiteral("record"), QStringLiteral("plugin"), QStringLiteral("int"), QStringLiteral("real"),
                                     QStringLiteral("percent"), QStringLiteral("text"), QStringLiteral("flags"), QStringLiteral("path"),
                                     QStringLiteral("list"), QStringLiteral("file")};
    return k;
}
std::string CheckCell(const QJsonValue& c, const QString& colKind, int depth) {
    if (c.isString() || c.isDouble() || c.isNull()) return "";
    if (!c.isObject()) return "cell is neither a plain value nor an object";
    const QJsonObject o = c.toObject();
    const QString kind = o.contains(QLatin1String("kind")) ? o.value(QLatin1String("kind")).toString() : colKind;
    static const std::set<QString> states{QStringLiteral("same"), QStringLiteral("changed"), QStringLiteral("lost"), QStringLiteral("absent")};
    if (o.contains(QLatin1String("state")) && !states.count(o.value(QLatin1String("state")).toString())) return "cell state is not same/changed/lost/absent";
    if (!CellKinds().count(kind)) return "unknown cell kind " + kind.toStdString();
    if (kind == QLatin1String("record")) {
        FormText f;
        if (!ParseForm(o.value(QLatin1String("formid")).toString(), &f)) return "record cell without a Plugin.esm:XXXXXX formid";
        if (!o.contains(QLatin1String("edid")) || !o.contains(QLatin1String("name"))) return "record cell without edid/name";
    }
    if (kind == QLatin1String("flags") && (!o.value(QLatin1String("value")).isDouble() || !o.value(QLatin1String("names")).isArray())) return "flags cell without value/names";
    if (kind == QLatin1String("file")) {
        if (!o.value(QLatin1String("path")).isString() || !o.contains(QLatin1String("where"))) return "file cell without path/where";
        const QString st = o.value(QLatin1String("status")).toString();
        if (st != QLatin1String("ok") && st != QLatin1String("missing")) return "file cell status is not ok/missing";
    }
    if (kind == QLatin1String("path") || kind == QLatin1String("list")) {
        if (!o.value(QLatin1String("items")).isArray()) return "path/list cell without items";
        if (kind == QLatin1String("list") && !o.value(QLatin1String("summary")).isString()) return "list cell without summary";
        if (depth < 3)
            for (const auto& it : o.value(QLatin1String("items")).toArray()) {
                const std::string e = CheckCell(it, QStringLiteral("text"), depth + 1);
                if (!e.empty()) return e;
            }
    }
    return "";
}
}  // namespace

std::string ValidateResultJson(const QJsonObject& o) {
    if (o.value(QLatin1String("result_version")).toInt() != kResultVersion) return "result_version is not 1";
    if (!o.value(QLatin1String("request_id")).isString()) return "request_id missing";
    if (o.value(QLatin1String("stale")).toBool()) return "";
    const QString layout = o.value(QLatin1String("layout")).toString();
    if (layout != QLatin1String("list") && layout != QLatin1String("timeline") && layout != QLatin1String("record")) return "bad layout";
    for (const char* k : {"question", "understood", "sql"})
        if (!o.value(QLatin1String(k)).isString()) return std::string(k) + " missing";
    const QString db = o.value(QLatin1String("db")).toString();
    if (db != QLatin1String("plugins") && db != QLatin1String("assets") && db != QLatin1String("both")) return "bad db";
    if (db == QLatin1String("both") && !o.value(QLatin1String("assets_alias")).isString()) return "db both without assets_alias";
    if (!o.value(QLatin1String("columns")).isArray() || !o.value(QLatin1String("rows")).isArray()) return "columns/rows missing";
    if (!o.value(QLatin1String("total")).isDouble()) return "total missing";
    if (!o.value(QLatin1String("append")).isBool()) return "append missing";
    const QJsonArray cols = o.value(QLatin1String("columns")).toArray();
    std::vector<QString> kinds;
    for (const auto& c : cols) {
        const QJsonObject co = c.toObject();
        if (!co.value(QLatin1String("name")).isString() || !CellKinds().count(co.value(QLatin1String("kind")).toString())) return "bad column";
        kinds.push_back(co.value(QLatin1String("kind")).toString());
    }
    for (const auto& r : o.value(QLatin1String("rows")).toArray()) {
        const QJsonArray row = r.toArray();
        if (size_t(row.size()) != kinds.size()) return "row width differs from columns";
        for (int i = 0; i < row.size(); ++i) {
            const std::string e = CheckCell(row[i], kinds[size_t(i)], 0);
            if (!e.empty()) return e;
        }
    }
    if (layout != QLatin1String("list")) {
        if (!o.value(QLatin1String("row_label")).isDouble()) return "timeline/record without row_label";
        if (kinds.empty() || kinds[0] != QLatin1String("plugin")) return "timeline/record first column is not the plugin";
    }
    if (o.contains(QLatin1String("error"))) {
        const QJsonObject e = o.value(QLatin1String("error")).toObject();
        static const std::set<QString> ek{QStringLiteral("not_understood"), QStringLiteral("no_database"), QStringLiteral("early_database"),
                                          QStringLiteral("sql"), QStringLiteral("stale_cursor")};
        if (!e.value(QLatin1String("message")).isString() || !ek.count(e.value(QLatin1String("kind")).toString())) return "bad error";
        if (!o.value(QLatin1String("rows")).toArray().isEmpty()) return "error with rows";
    }
    if (o.contains(QLatin1String("notes")) && !o.value(QLatin1String("notes")).isArray()) return "notes is not an array";
    return "";
}

}  // namespace skqe::panel
