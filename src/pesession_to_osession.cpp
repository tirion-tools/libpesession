#include "pesession/pesession_to_osession.hpp"

#include "pesession/pesession.hpp"
#include <osession/osession.hpp>
#include <showplan/showplan.hpp>

#include <algorithm>
#include <map>
#include <tuple>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pesession {

namespace {

// ── XML normalization for plan-shape dedup ──────────────────────────────────
// The osession `plans` table is a dedup index keyed by the hash of a
// "shape-only" version of the XML. Per-snapshot runtime data
// (RunTimeInformation / QueryTimeStats / MemoryGrantInfo / WaitStats)
// and per-call attribute values (StatementId, ParameterRuntimeValue,
// compile-timing noise) all get stripped or blanked before hashing.
// The original XML is preserved verbatim in plan_snapshots. see the
// lossless verifier.

std::string strip_element(std::string_view xml, std::string_view tag) {
    std::string out;
    out.reserve(xml.size());
    const std::string open_prefix = "<" + std::string(tag);
    const std::string close       = "</" + std::string(tag) + ">";
    size_t pos = 0;
    while (pos < xml.size()) {
        size_t p = xml.find(open_prefix, pos);
        if (p == std::string_view::npos) {
            out.append(xml.data() + pos, xml.size() - pos);
            break;
        }
        char next = (p + open_prefix.size() < xml.size())
                        ? xml[p + open_prefix.size()] : '\0';
        if (next != ' ' && next != '/' && next != '>'
            && next != '\t' && next != '\r' && next != '\n') {
            out.append(xml.data() + pos, p + open_prefix.size() - pos);
            pos = p + open_prefix.size();
            continue;
        }
        out.append(xml.data() + pos, p - pos);
        size_t end = xml.find('>', p + open_prefix.size());
        if (end == std::string_view::npos) {
            out.append(xml.data() + p, xml.size() - p);
            break;
        }
        if (xml[end - 1] == '/') {
            pos = end + 1;
            continue;
        }
        size_t close_pos = xml.find(close, end + 1);
        if (close_pos == std::string_view::npos) {
            out.append(xml.data() + p, xml.size() - p);
            break;
        }
        pos = close_pos + close.size();
    }
    return out;
}

std::string blank_attr(std::string_view xml, std::string_view name) {
    std::string out;
    out.reserve(xml.size());
    const std::string needle = std::string(name) + "=\"";
    size_t pos = 0;
    while (pos < xml.size()) {
        size_t p = xml.find(needle, pos);
        if (p == std::string_view::npos) {
            out.append(xml.data() + pos, xml.size() - pos);
            break;
        }
        char prev = (p > 0) ? xml[p - 1] : '\0';
        if (prev != ' ' && prev != '\t' && prev != '\r' && prev != '\n'
            && prev != '<') {
            out.append(xml.data() + pos, p + needle.size() - pos);
            pos = p + needle.size();
            continue;
        }
        out.append(xml.data() + pos, p - pos);
        out.append(needle);
        size_t qpos = xml.find('"', p + needle.size());
        if (qpos == std::string_view::npos) {
            out.append(xml.data() + p + needle.size(),
                       xml.size() - p - needle.size());
            break;
        }
        out.append("\"");
        pos = qpos + 1;
    }
    return out;
}

std::string_view trim_text(std::string_view s) {
    const auto begin = s.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) return {};
    const auto end = s.find_last_not_of(" \t\r\n");
    return s.substr(begin, end - begin + 1);
}

std::string normalize_plan_xml(std::string_view xml) {
    std::string s = strip_element(xml, "RunTimeInformation");
    s = strip_element(s, "QueryTimeStats");
    s = strip_element(s, "WaitStats");
    s = strip_element(s, "MemoryGrantInfo");
    s = blank_attr(s, "StatementId");
    s = blank_attr(s, "StatementCompId");
    s = blank_attr(s, "RetrievedFromCache");
    s = blank_attr(s, "ParameterRuntimeValue");
    s = blank_attr(s, "CompileTime");
    s = blank_attr(s, "CompileCPU");
    return s;
}

}  // namespace

int match_trace_to_plan(const TraceMatchKey& trace,
                        const std::vector<PlanMatchCandidate>& candidates) {
    const auto text = trim_text(trace.text);
    if (text.empty()) return -1;
    int best = -1;
    int best_score = -1;
    bool ambiguous = false;
    for (size_t i = 0; i < candidates.size(); ++i) {
        const auto& candidate = candidates[i];
        if (!candidate.statement) continue;
        const auto& statement = *candidate.statement;
        if (trim_text(statement.text) != text) continue;
        int score = 0;
        if (trace.object_id != 0 && statement.parent_object_id != 0) {
            if (trace.object_id != statement.parent_object_id) continue;
            score += 8;
        }
        if (trace.offset_bytes >= 0 && statement.statement_start_offset >= 0) {
            if (trace.offset_bytes != statement.statement_start_offset) continue;
            score += 4;
        }
        if (candidate.metadata) {
            const auto& metadata = *candidate.metadata;
            if (!trace.plan_handle_hex.empty() && !metadata.plan_handle_hex.empty()) {
                if (trace.plan_handle_hex != metadata.plan_handle_hex) continue;
                score += 16;
            }
            if (trace.handle_sequence_id != -1 && metadata.handle_sequence_id != -1) {
                if (trace.handle_sequence_id != metadata.handle_sequence_id) continue;
                score += 32;
            }
            // Nest level is corroborating evidence only: one XML may also
            // contain nested module statements at deeper execution levels.
            if (trace.nest_level >= 0 && metadata.nest_level > 0 &&
                trace.nest_level == metadata.nest_level) ++score;
        }
        if (score > best_score) {
            best = static_cast<int>(i);
            best_score = score;
            ambiguous = false;
        } else if (score == best_score) {
            ambiguous = true;
        }
    }
    return ambiguous ? -1 : best;
}

std::vector<int> trace_parent_indices(const std::vector<TraceMetrics>& traces) {
    std::vector<int> parents(traces.size(), -1);
    using Scope = std::tuple<int, int64_t, int>;
    std::map<Scope, std::vector<int>> scopes;
    for (size_t i = 0; i < traces.size(); ++i) {
        const auto& trace = traces[i];
        scopes[{trace.trace_server_id, trace.session_id, trace.request_id}]
            .push_back(static_cast<int>(i));
    }
    constexpr uint64_t ticks_mask = (uint64_t{1} << 62) - 1;
    for (auto& entry : scopes) {
        auto& order = entry.second;
        const bool have_ids = std::all_of(order.begin(), order.end(),
            [&](int i) { return traces[i].trace_id >= 0; });
        if (!have_ids && !std::all_of(order.begin(), order.end(),
            [&](int i) { return (traces[i].end_dt_raw & ticks_mask) != 0; }))
            continue;
        const auto completion = [&](int i) -> uint64_t {
            return have_ids ? static_cast<uint64_t>(traces[i].trace_id) :
                              traces[i].end_dt_raw & ticks_mask;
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
                    const uint64_t cs = child.start_dt_raw & ticks_mask;
                    const uint64_t ce = child.end_dt_raw & ticks_mask;
                    const uint64_t ps = parent.start_dt_raw & ticks_mask;
                    const uint64_t pe = parent.end_dt_raw & ticks_mask;
                    if (!(cs && ps && cs < ps) && !(ce && pe && ce > pe))
                        parents[index] = parent_index;
                }
            }
            ancestors.push_back(index);
        }
    }
    return parents;
}

ConvertReport convert_pesession_to_osession(const std::string& in_path,
                                            const std::string& out_path) {
    ConvertReport rep;
    namespace fs = std::filesystem;
    if (!fs::exists(in_path)) {
        rep.error = "input does not exist: " + in_path;
        return rep;
    }
    std::error_code ec;
    fs::remove(out_path, ec);  // start clean

    auto t0 = std::chrono::steady_clock::now();

    std::vector<PeSessionMeta> idx;
    try {
        idx = read_pesession_index(in_path);
    } catch (const std::exception& e) {
        rep.error = std::string("index error: ") + e.what();
        return rep;
    }
    rep.items = static_cast<int>(idx.size());

    try {
        osession::File out(out_path, osession::File::Mode::Write);
        out.set_meta("source_pesession", in_path);
        out.begin_transaction();

        for (auto& meta : idx) {
            osession::ItemMeta im;
            im.file_number = meta.file_number;
            im.instance    = meta.instance;
            im.database    = meta.database;
            im.login       = meta.login;
            im.created_utc = meta.created_utc;
            im.total_time  = meta.total_time;
            im.comments    = std::move(meta.comments);
            im.actual_rows = meta.actual_rows;
            im.plan_type   = meta.plan_type;
            // One pass over the blob for every artefact, vs five extracts before.
            auto payload = read_pesession_item_payload(in_path,
                                                       meta.file_number);

            // Pull the user-submitted batch SQL (the QueryAnalyzer
            // context's traceRowText) and persist it alongside the
            // item so the openplan reader can show it without re-
            // parsing the NRBF.
            im.batch_text = std::move(payload.batch_text);

            // Stored gzipped; the Index Analysis panel decompresses on demand.
            im.index_analyzer_gz = std::move(payload.index_analyzer_gz);

            // ConnectionParameters. auth type + server version round-
            // trip so openplan can show the same identity SQL Sentry
            // would. Login from ConnectionParameters wins over the
            // PeSessionMeta login only when the meta value is empty
            // (the JSON manifest sometimes omits it).
            im.auth_type      = std::move(payload.connection_params.auth_type);
            im.server_version = std::move(payload.connection_params.server_version);
            if (im.login.empty()) {
                im.login = std::move(payload.connection_params.login);
            }
            out.add_item(im);

            auto& blocks = payload.showplan_xml_blocks;

            // Read trace events once. Each TraceRowEx is one
            // sp_statement_completed firing. including EXEC
            // dispatcher statements that have no ShowPlanXML of
            // their own. We emit one statements-row per trace event
            // so the grid matches what SQL Sentry shows.
            auto& td = payload.traces;

            // Preserve each XML and its parsed statement slots independently
            // of shape deduplication. Matching never chooses a same-text plan
            // just because it appeared first (or last) in the archive.
            std::vector<showplan::Plan> parsed(blocks.size());
            std::vector<int64_t> plan_ids(blocks.size());
            std::vector<PlanMatchCandidate> candidates;
            for (size_t b = 0; b < blocks.size(); ++b) {
                const auto& xml = blocks[b];
                plan_ids[b] = out.add_plan(normalize_plan_xml(xml));
                osession::PlanSnapshot snap;
                snap.item = meta.file_number;
                snap.snapshot_idx = static_cast<int>(b);
                snap.plan_id = plan_ids[b];
                out.add_plan_snapshot(snap, xml);
                ++rep.blocks;
                try {
                    parsed[b] = showplan::parse_xml(xml);
                    for (size_t s = 0; s < parsed[b].statements.size(); ++s)
                        candidates.push_back({&parsed[b].statements[s],
                            b < td.plans.size() ? &td.plans[b] : nullptr,
                            static_cast<int>(b), static_cast<int>(s)});
                } catch (const showplan::ParseError&) {}
            }

            const auto parents = trace_parent_indices(td.traces);
            std::unordered_map<std::string, int> unique_handle_statement;
            std::vector<osession::TraceEvent> event_batch(1);
            for (size_t i = 0; i < td.traces.size(); ++i) {
                const auto& m = td.traces[i];
                osession::Statement st;
                st.item = meta.file_number;
                st.statement_id = static_cast<int>(i);
                st.text = m.text;
                st.object_name = m.object_name;
                st.parent_object_id = m.object_id;
                st.nest_level = m.nest_level;
                st.line_number = m.line_number;
                st.source_offset = m.offset_bytes;
                st.trace_id = m.trace_id;
                st.handle_sequence_id = m.handle_sequence_id;
                st.plan_handle_hex = m.plan_handle_hex;
                st.parent_statement_id = parents[i];
                const int match = match_trace_to_plan(
                    {m.text, m.object_id, m.offset_bytes, m.plan_handle_hex,
                     m.handle_sequence_id, m.nest_level}, candidates);
                if (match >= 0) {
                    const auto& candidate = candidates[match];
                    st.snapshot_idx = candidate.snapshot_idx;
                    st.plan_statement_index = candidate.plan_statement_index;
                    st.plan_id = plan_ids[st.snapshot_idx];
                }
                out.add_statement(st);
                ++rep.statements;

                osession::RuntimeSample runtime;
                runtime.item = meta.file_number;
                runtime.statement_id = st.statement_id;
                runtime.cpu_us = m.cpu_us;
                runtime.elapsed_us = m.duration_us;
                runtime.reads = m.reads;
                runtime.writes = m.writes;
                runtime.row_count = m.row_count;
                out.add_runtime(runtime);
                ++rep.runtime_rows;

                auto& event = event_batch.front();
                event.item = meta.file_number;
                event.statement_id = st.statement_id;
                event.trace_pos = static_cast<int32_t>(i);
                event.trace_id = m.trace_id;
                event.handle_sequence_id = m.handle_sequence_id;
                event.session_id = m.session_id;
                event.request_id = m.request_id;
                event.trace_server_id = m.trace_server_id;
                event.cpu_us = m.cpu_us;
                event.elapsed_us = m.duration_us;
                event.udf_cpu_us = m.udf_cpu_us;
                event.udf_elapsed_us = m.udf_duration_us;
                event.reads = m.reads;
                event.writes = m.writes;
                event.row_count = m.row_count;
                event.start_dt_raw = m.start_dt_raw;
                event.end_dt_raw = m.end_dt_raw;
                event.captured_start_dt_raw = m.captured_start_dt_raw;
                event.captured_end_dt_raw = m.captured_end_dt_raw;
                event.object_id = m.object_id;
                event.nest_level = m.nest_level;
                event.line_number = m.line_number;
                event.offset_bytes = m.offset_bytes;
                event.offset_end_bytes = m.offset_end_bytes;
                out.add_trace_events(meta.file_number, st.statement_id, event_batch);
                ++rep.trace_events;
                if (m.object_id != 0 && !m.object_name.empty())
                    out.add_object_name(m.object_id, m.object_name);
                if (!m.plan_handle_hex.empty()) {
                    auto inserted = unique_handle_statement.emplace(
                        m.plan_handle_hex, st.statement_id);
                    if (!inserted.second) inserted.first->second = -1;
                }
            }

            if (td.traces.empty()) {
                // Estimated captures still retain the complete XML hierarchy.
                // Liveexecution offsets can only identify a statement when
                // unique across the entire item; no offset-sorted zip join.
                std::unordered_map<int64_t, int> unique_offsets;
                int next_statement_id = 0;
                for (size_t b = 0; b < parsed.size(); ++b) {
                    const int base = next_statement_id;
                    for (size_t s = 0; s < parsed[b].statements.size(); ++s) {
                        const auto& statement = parsed[b].statements[s];
                        osession::Statement st;
                        st.item = meta.file_number;
                        st.statement_id = next_statement_id++;
                        st.text = statement.text;
                        st.plan_id = plan_ids[b];
                        st.snapshot_idx = static_cast<int>(b);
                        st.plan_statement_index = static_cast<int>(s);
                        st.parent_object_id = statement.parent_object_id;
                        st.source_offset = statement.statement_start_offset;
                        if (statement.parent_statement_index >= 0)
                            st.parent_statement_id = base + statement.parent_statement_index;
                        if (b < td.plans.size()) {
                            st.handle_sequence_id = td.plans[b].handle_sequence_id;
                            st.plan_handle_hex = td.plans[b].plan_handle_hex;
                            st.nest_level = td.plans[b].nest_level;
                        }
                        out.add_statement(st);
                        ++rep.statements;
                        if (st.source_offset >= 0 && !statement.structural) {
                            auto inserted = unique_offsets.emplace(st.source_offset, st.statement_id);
                            if (!inserted.second) inserted.first->second = -1;
                        }
                    }
                }
                for (const auto& aggregate : read_pesession_runtime(in_path, meta.file_number)) {
                    const auto found = unique_offsets.find(aggregate.statement_start_offset);
                    if (found == unique_offsets.end() || found->second < 0) continue;
                    osession::RuntimeSample runtime;
                    runtime.item = meta.file_number;
                    runtime.statement_id = found->second;
                    runtime.cpu_us = aggregate.cpu_ms * 1000;
                    runtime.elapsed_us = aggregate.elapsed_ms * 1000;
                    runtime.reads = aggregate.logical_reads + aggregate.physical_reads;
                    runtime.writes = aggregate.write_pages;
                    runtime.row_count = aggregate.row_count;
                    out.add_runtime(runtime);
                    ++rep.runtime_rows;
                }
            }
            for (const auto& wait : td.waits) {
                osession::WaitAggregate ow;
                ow.item = meta.file_number;
                ow.statement_id = -1;
                const auto match = unique_handle_statement.find(wait.parent_plan_handle_hex);
                if (match != unique_handle_statement.end()) ow.statement_id = match->second;
                ow.wait_type = wait.wait_type;
                ow.duration_ms = wait.total_duration_ms;
                ow.signal_ms = wait.total_signal_ms;
                out.add_wait(ow);
                ++rep.waits;
            }
        }
        out.commit();
        // Bracket-close the File so the WAL is checkpointed back into
        // the main file before we measure on-disk size below.
    } catch (const std::exception& e) {
        rep.error = e.what();
        return rep;
    }

    rep.in_size  = static_cast<int64_t>(fs::file_size(in_path, ec));
    rep.out_size = static_cast<int64_t>(fs::file_size(out_path, ec));
    rep.elapsed_s = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - t0).count();
    return rep;
}

}  // namespace pesession
