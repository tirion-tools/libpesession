#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <osession/osession.hpp>
#include <showplan/showplan.hpp>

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
    // One per item with unreadable plan snapshots: those snapshots are
    // preserved verbatim but skipped for statement linking (count + first
    // parse error), matching a direct .pesession open.
    std::vector<std::string> warnings;
};

// Origin of one parsed XML statement: its snapshot (index into
// scan_showplan_blocks()) and its position within that snapshot.
struct PlanStatementSlot {
    int snapshot_idx = -1;
    int statement_index = -1;
};

// The osession rows of one .pesession item. The converter persists them and
// a direct .pesession open assembles the same rows, so both show identical
// statements and numbers.
struct ItemRows {
    // One per trace invocation (statement_id = trace index), or, for a
    // trace-free item, one per parsed XML statement. Plan links are
    // snapshot_idx / plan_statement_index; plan_id is left 0.
    std::vector<osession::Statement> statements;
    std::vector<osession::RuntimeSample> runtime;
    // One per trace invocation, parallel to its statement.
    std::vector<osession::TraceEvent> events;
    std::vector<osession::WaitAggregate> waits;
};

// Maps one item's traces, liveexecution profiles and parsed plan to osession
// rows. `plan` holds every parsed snapshot's statements appended in snapshot
// order (showplan::append); `slots[i]` is the origin of plan.statements[i].
// Liveexecution and QueryStats enrichments attach only through a unique
// captured offset or plan handle; waits through a unique plan handle.
ItemRows to_osession_rows(int item, const SessionTraceData& traces,
                          const std::vector<StatementRuntimeAgg>& profiles,
                          const showplan::Plan& plan,
                          const std::vector<PlanStatementSlot>& slots);

// Preserves every captured XML snapshot and supported trace field. Unknown
// NRBF fields are not reconstructed. Removes any pre-existing output file
// first. Throws nothing; failures land in report.error (unreadable item
// content included) and leave no output file. An unparseable plan snapshot
// is not a failure: it is kept verbatim, its statements stay text-only, and
// report.warnings says so. An item
// whose entries are absent from the archive converts as an empty item.
// Safe to call from a background thread.
ConvertReport convert_pesession_to_osession(const std::string& in_path,
                                            const std::string& out_path);

}  // namespace pesession
