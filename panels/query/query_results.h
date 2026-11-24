// The query results contract (SkQE draws results; docs: C:\dbwork\panels\requests\2026-11-20-QUERY_RESULTS_SPEC.md):
// turns the data layer's Result / RecordView into versioned result JSON. Qt Core only (QJson), no widgets.
#pragma once

#include "query_data.h"

#include <QByteArray>
#include <QJsonObject>
#include <functional>
#include <string>
#include <vector>

namespace skqe::panel {

struct ResultEnv {
    std::string requestId, question;
    bool assetsAttached = false;        // an asset database is attached (as "assets")
    std::string buildState;             // skqe_meta.build_state: "" complete, "early", ...
    std::vector<std::string> notes;     // extra banner notes
};

constexpr int kResultVersion = 1;
constexpr int kFirstPageRows = 500;
constexpr int kMaxPayloadBytes = 4 * 1024 * 1024;   // a payload stays under this; rows beyond it go to the next page

// list layout from a dbq / filter answer. `cursorFor(nextOffset)` makes the "next" cursor (called only when
// there is more). `pageSize` = rows asked of the data layer; `rowsUsed` (optional) = rows put in this payload.
QJsonObject ListResultJson(const Result& r, const ResultEnv& env, int64_t offset, int64_t pageSize, bool append,
                           const std::function<std::string(int64_t)>& cursorFor, size_t* rowsUsed = nullptr);
// timeline (one row per plugin copy, load order, changed fields only unless allFields) or record layout (all fields).
QJsonObject TimelineResultJson(const RecordView& v, const ResultEnv& env, bool allFields, bool recordLayout);
// An answer that is not rows: kind not_understood / no_database / early_database / sql / stale_cursor.
// choices: {label, text} pairs (not_understood only).
QJsonObject ErrorResultJson(const ResultEnv& env, const std::string& kind, const std::string& message,
                            const std::vector<std::pair<std::string, std::string>>& choices = {});
// Any non-row Result (Choices / Message / Error / info answer) as a result object.
QJsonObject NonRowsResultJson(const Result& r, const ResultEnv& env);
QJsonObject StaleResultJson(const std::string& requestId);

QByteArray ToPayload(const QJsonObject& o);

// Checks a result object against the contract; returns "" when valid, else the first problem.
std::string ValidateResultJson(const QJsonObject& o);

// True when the SQL reads the attached asset database (attached as "assets").
bool UsesAssetsDb(const std::string& sql);

}  // namespace skqe::panel
