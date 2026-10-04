#pragma once

// Statement correlation policy shared by every capture source (.pesession
// imports, .osession loads, live XE capture). Independent of the .pesession
// reader: callers supply only the evidence each rule consumes.

#include <showplan/showplan.hpp>

#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pesession {

// Statement text comparison ignores leading/trailing space, tab, CR and LF:
// trace text can carry whitespace that ShowPlan StatementText drops.
std::string_view trim_statement_text(std::string_view text);

struct TraceMatchKey {
    std::string_view text;
    int64_t object_id = 0;
    int64_t offset_bytes = -1;
    std::string_view plan_handle_hex;
    int handle_sequence_id = -1;
    int nest_level = -1;
};

// One parsed ShowPlan statement plus the capture provenance of its plan.
// Default provenance (empty handle, -1 sequence, 0 nest level) is unknown.
struct PlanMatchCandidate {
    const showplan::Statement* statement = nullptr;
    int snapshot_idx = -1;
    int plan_statement_index = -1;
    std::string_view plan_handle_hex;
    int handle_sequence_id = -1;
    int nest_level = 0;
};

// Candidates grouped by trimmed statement text, so a match scores only the
// candidates that share the trace's text. Refers to `candidates` and their
// statements, which must outlive the index unchanged.
class PlanMatchIndex {
public:
    explicit PlanMatchIndex(const std::vector<PlanMatchCandidate>& candidates);
    // The unique best candidate (its index in `candidates`), or -1 for
    // missing/ambiguous evidence. Never uses candidate position to
    // disambiguate identical statement text.
    int match(const TraceMatchKey& trace) const;

private:
    const std::vector<PlanMatchCandidate>& candidates_;
    std::unordered_map<std::string_view, std::vector<int>> by_text_;
};

// Ordering evidence of one captured statement completion. Unknown values
// keep their defaults; DateTimes are .NET raw bits (osession net_datetime).
struct TraceOrderKey {
    int64_t trace_id = -1;          // captured completion ID
    int nest_level = 0;
    uint64_t start_dt_raw = 0;      // canonical UTC start
    uint64_t end_dt_raw = 0;        // canonical UTC end
    int64_t session_id = -1;
    int request_id = -1;
    int server_scope = -1;          // distinguishes capture servers
};

// Parents are indices into `traces`, scoped by server/session/request. Unique
// captured completion IDs and nesting take precedence over timestamps. Without
// complete IDs, unambiguous completion timestamps require time containment.
// Unknown or ambiguous ordering leaves the scope's rows at the root.
std::vector<int> trace_parent_indices(const std::vector<TraceOrderKey>& traces);

}  // namespace pesession
