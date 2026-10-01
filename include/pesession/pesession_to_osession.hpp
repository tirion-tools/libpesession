#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <string_view>

#include "pesession.hpp"

namespace pesession {

struct ConvertReport {
    int items          = 0;     // total items in the source index
    int blocks         = 0;     // <ShowPlanXML> snapshots written
    int statements     = 0;
    int runtime_rows   = 0;     // proven per-invocation runtime rows
    int trace_events   = 0;     // TraceRowEx records
    int waits          = 0;
    int64_t in_size    = 0;     // source pesession bytes on disk
    int64_t out_size   = 0;     // osession bytes on disk after close
    double elapsed_s   = 0.0;   // wall time spent converting
    std::string error;          // empty on success
};

struct TraceMatchKey {
    std::string_view text;
    int64_t object_id = 0;
    int64_t offset_bytes = -1;
    std::string_view plan_handle_hex;
    int handle_sequence_id = -1;
    int nest_level = -1;
};

struct PlanMatchCandidate {
    const showplan::Statement* statement = nullptr;
    const PlanMetadata* metadata = nullptr;
    int snapshot_idx = -1;
    int plan_statement_index = -1;
};

// Returns the unique best candidate, or -1 for missing/ambiguous evidence.
// Never uses candidate position to disambiguate identical statement text.
int match_trace_to_plan(const TraceMatchKey& trace,
                        const std::vector<PlanMatchCandidate>& candidates);

// Parents are source trace indices, scoped by server/session/request. Unique
// captured completion IDs and nesting take precedence over timestamps. Without
// complete IDs, unambiguous completion timestamps require time containment.
// Unknown or ambiguous ordering leaves the scope's rows at the root.
std::vector<int> trace_parent_indices(const std::vector<TraceMetrics>& traces);

// Preserves every captured XML snapshot and supported trace field. Unknown
// NRBF fields are not reconstructed. Removes any pre-existing output file
// first. Throws nothing; failures land in report.error.
// Safe to call from a background thread.
ConvertReport convert_pesession_to_osession(const std::string& in_path,
                                            const std::string& out_path);

}  // namespace pesession
