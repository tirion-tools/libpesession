#include "pesession/correlation.hpp"

#include <osession/net_datetime.hpp>

#include <algorithm>
#include <map>
#include <tuple>

namespace pesession {

std::string_view trim_statement_text(std::string_view text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) return {};
    const auto end = text.find_last_not_of(" \t\r\n");
    return text.substr(begin, end - begin + 1);
}

PlanMatchIndex::PlanMatchIndex(const std::vector<PlanMatchCandidate>& candidates)
    : candidates_(candidates) {
    for (size_t i = 0; i < candidates.size(); ++i) {
        if (!candidates[i].statement) continue;
        const auto text = trim_statement_text(candidates[i].statement->text);
        if (!text.empty()) by_text_[text].push_back(static_cast<int>(i));
    }
}

int PlanMatchIndex::match(const TraceMatchKey& trace) const {
    const auto text = trim_statement_text(trace.text);
    if (text.empty()) return -1;
    const auto same_text = by_text_.find(text);
    if (same_text == by_text_.end()) return -1;
    int best = -1;
    int best_score = -1;
    bool ambiguous = false;
    for (const int i : same_text->second) {
        const auto& candidate = candidates_[static_cast<size_t>(i)];
        const auto& statement = *candidate.statement;
        int score = 0;
        if (trace.object_id != 0 && statement.parent_object_id != 0) {
            if (trace.object_id != statement.parent_object_id) continue;
            score += 8;
        }
        if (trace.offset_bytes >= 0 && statement.statement_start_offset >= 0) {
            if (trace.offset_bytes != statement.statement_start_offset) continue;
            score += 4;
        }
        if (!trace.plan_handle_hex.empty() && !candidate.plan_handle_hex.empty()) {
            if (trace.plan_handle_hex != candidate.plan_handle_hex) continue;
            score += 16;
        }
        if (trace.handle_sequence_id != -1 && candidate.handle_sequence_id != -1) {
            if (trace.handle_sequence_id != candidate.handle_sequence_id) continue;
            score += 32;
        }
        // Nest level is corroborating evidence only: one XML may also
        // contain nested module statements at deeper execution levels.
        if (trace.nest_level >= 0 && candidate.nest_level > 0 &&
            trace.nest_level == candidate.nest_level) ++score;
        if (score > best_score) {
            best = i;
            best_score = score;
            ambiguous = false;
        } else if (score == best_score) {
            ambiguous = true;
        }
    }
    return ambiguous ? -1 : best;
}

std::vector<int> trace_parent_indices(const std::vector<TraceOrderKey>& traces) {
    std::vector<int> parents(traces.size(), -1);
    using Scope = std::tuple<int, int64_t, int>;
    std::map<Scope, std::vector<int>> scopes;
    for (size_t i = 0; i < traces.size(); ++i) {
        const auto& trace = traces[i];
        scopes[{trace.server_scope, trace.session_id, trace.request_id}]
            .push_back(static_cast<int>(i));
    }
    using osession::net_datetime::ticks;
    for (auto& entry : scopes) {
        auto& order = entry.second;
        const bool have_ids = std::all_of(order.begin(), order.end(),
            [&](int i) { return traces[i].trace_id >= 0; });
        if (!have_ids && !std::all_of(order.begin(), order.end(),
            [&](int i) { return ticks(traces[i].end_dt_raw) != 0; }))
            continue;
        const auto completion = [&](int i) -> uint64_t {
            return have_ids ? static_cast<uint64_t>(traces[i].trace_id) :
                              ticks(traces[i].end_dt_raw);
        };
        std::sort(order.begin(), order.end(),
            [&](int a, int b) { return completion(a) < completion(b); });
        if (std::adjacent_find(order.begin(), order.end(),
            [&](int a, int b) { return completion(a) == completion(b); }) != order.end())
            continue;
        std::vector<int> ancestors;
        for (auto it = order.rbegin(); it != order.rend(); ++it) {
            const int index = *it;
            const auto& child = traces[index];
            while (!ancestors.empty() &&
                   traces[ancestors.back()].nest_level >= child.nest_level)
                ancestors.pop_back();
            if (!ancestors.empty()) {
                const int parent_index = ancestors.back();
                if (have_ids) {
                    // Native trace parenting uses captured completion IDs and
                    // nesting, not timestamp containment. Captured child end
                    // times can exceed their enclosing EXEC's end time.
                    parents[index] = parent_index;
                } else {
                    const auto& parent = traces[parent_index];
                    const uint64_t cs = ticks(child.start_dt_raw);
                    const uint64_t ce = ticks(child.end_dt_raw);
                    const uint64_t ps = ticks(parent.start_dt_raw);
                    const uint64_t pe = ticks(parent.end_dt_raw);
                    if (!(cs && ps && cs < ps) && !(ce && pe && ce > pe))
                        parents[index] = parent_index;
                }
            }
            ancestors.push_back(index);
        }
    }
    return parents;
}

}  // namespace pesession
