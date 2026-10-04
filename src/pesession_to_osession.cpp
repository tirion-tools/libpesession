#include "pesession/pesession_to_osession.hpp"

#include "pesession/correlation.hpp"
#include "pesession/pesession.hpp"
#include <osession/osession.hpp>
#include <showplan/showplan.hpp>

#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace pesession {

namespace {

// Key -> row index, or -1 when more than one row carries the key.
template <typename Key>
void note_unique(std::unordered_map<Key, int>& index, const Key& key, int row) {
    auto entry = index.emplace(key, row);
    if (!entry.second) entry.first->second = -1;
}

template <typename Key>
int unique_row(const std::unordered_map<Key, int>& index, const Key& key) {
    const auto found = index.find(key);
    return found == index.end() ? -1 : found->second;
}

void apply_profile(osession::RuntimeSample& runtime, const StatementRuntimeAgg& sample) {
    runtime.has_details = true;
    runtime.cpu_us = sample.cpu_ms * 1000;
    runtime.elapsed_us = sample.elapsed_ms * 1000;
    runtime.reads = sample.logical_reads + sample.physical_reads;
    runtime.logical_reads = sample.logical_reads;
    runtime.physical_reads = sample.physical_reads;
    runtime.read_aheads = sample.read_aheads;
    runtime.writes = sample.write_pages;
    runtime.row_count = sample.row_count;
    runtime.end_of_scan_count = sample.end_of_scan_count;
    runtime.rebind_count = sample.rebind_count;
}

}  // namespace

ItemRows to_osession_rows(int item, const SessionTraceData& td,
                          const std::vector<StatementRuntimeAgg>& profiles,
                          const showplan::Plan& plan,
                          const std::vector<PlanStatementSlot>& slots) {
    ItemRows rows;
    const auto& statements = plan.statements;
    if (slots.size() != statements.size())
        throw std::invalid_argument("to_osession_rows: one slot per plan statement required");
    const auto metadata = [&](int snapshot_idx) -> const PlanMetadata* {
        return snapshot_idx >= 0 && size_t(snapshot_idx) < td.plans.size()
                   ? &td.plans[snapshot_idx] : nullptr;
    };

    // Matching never chooses a same-text plan just because it appeared first
    // (or last) in the archive.
    std::vector<PlanMatchCandidate> candidates;
    candidates.reserve(statements.size());
    for (size_t i = 0; i < statements.size(); ++i) {
        PlanMatchCandidate candidate;
        candidate.statement = &statements[i];
        candidate.snapshot_idx = slots[i].snapshot_idx;
        candidate.plan_statement_index = slots[i].statement_index;
        if (const auto* m = metadata(slots[i].snapshot_idx)) {
            candidate.plan_handle_hex = m->plan_handle_hex;
            candidate.handle_sequence_id = m->handle_sequence_id;
            candidate.nest_level = m->nest_level;
        }
        candidates.push_back(candidate);
    }
    const PlanMatchIndex plan_matches(candidates);

    std::vector<TraceOrderKey> order(td.traces.size());
    std::unordered_map<std::string, int> unique_handles;
    std::unordered_map<int64_t, int> unique_offsets;
    for (size_t i = 0; i < td.traces.size(); ++i) {
        const auto& trace = td.traces[i];
        order[i] = {trace.trace_id, trace.nest_level, trace.start_dt_raw, trace.end_dt_raw,
                    trace.session_id, trace.request_id, trace.trace_server_id};
        if (!trace.plan_handle_hex.empty())
            note_unique(unique_handles, trace.plan_handle_hex, static_cast<int>(i));
        if (trace.offset_bytes >= 0)
            note_unique(unique_offsets, trace.offset_bytes, static_cast<int>(i));
    }
    const auto parents = trace_parent_indices(order);
    std::unordered_map<int, size_t> profiles_by_statement, stats_by_statement;
    for (size_t i = 0; i < profiles.size(); ++i) {
        const int row = unique_row(unique_offsets, profiles[i].statement_start_offset);
        if (row >= 0) profiles_by_statement[row] = i;
    }
    for (size_t i = 0; i < td.stats.size(); ++i) {
        const int row = unique_row(unique_handles, td.stats[i].plan_handle_hex);
        if (row >= 0) stats_by_statement[row] = i;
    }

    // Each TraceRowEx is one sp_statement_completed firing, including EXEC
    // dispatcher statements that have no ShowPlanXML of their own.
    rows.statements.reserve(td.traces.size());
    rows.runtime.reserve(td.traces.size());
    rows.events.reserve(td.traces.size());
    for (size_t i = 0; i < td.traces.size(); ++i) {
        const auto& m = td.traces[i];
        osession::Statement st;
        st.item = item;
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
        const int match = plan_matches.match(
            {m.text, m.object_id, m.offset_bytes, m.plan_handle_hex,
             m.handle_sequence_id, m.nest_level});
        if (match >= 0) {
            st.snapshot_idx = candidates[match].snapshot_idx;
            st.plan_statement_index = candidates[match].plan_statement_index;
        }
        rows.statements.push_back(std::move(st));

        osession::RuntimeSample runtime;
        runtime.item = item;
        runtime.statement_id = static_cast<int>(i);
        runtime.cpu_us = m.cpu_us;
        runtime.elapsed_us = m.duration_us;
        runtime.reads = m.reads;
        runtime.writes = m.writes;
        runtime.row_count = m.row_count;
        runtime.has_details = true;
        runtime.logical_reads = m.reads;
        runtime.udf_cpu_us = m.udf_cpu_us;
        runtime.udf_elapsed_us = m.udf_duration_us;
        runtime.start_dt_raw = m.start_dt_raw;
        runtime.end_dt_raw = m.end_dt_raw;
        runtime.captured_start_dt_raw = m.captured_start_dt_raw;
        runtime.captured_end_dt_raw = m.captured_end_dt_raw;
        const auto profile = profiles_by_statement.find(static_cast<int>(i));
        if (profile != profiles_by_statement.end()) apply_profile(runtime, profiles[profile->second]);
        const auto stats = stats_by_statement.find(static_cast<int>(i));
        if (stats != stats_by_statement.end()) {
            runtime.udf_cpu_us = td.stats[stats->second].udf_cpu_us;
            runtime.udf_elapsed_us = td.stats[stats->second].udf_duration_us;
        }
        rows.runtime.push_back(runtime);

        osession::TraceEvent event;
        event.item = item;
        event.statement_id = static_cast<int>(i);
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
        rows.events.push_back(std::move(event));
    }

    if (td.traces.empty()) {
        // Estimated captures still retain the complete XML hierarchy.
        // Liveexecution offsets can only identify a statement when unique
        // across the entire item; no offset-sorted zip join.
        unique_offsets.clear();
        rows.statements.reserve(statements.size());
        for (size_t i = 0; i < statements.size(); ++i) {
            const auto& statement = statements[i];
            osession::Statement st;
            st.item = item;
            st.statement_id = static_cast<int>(i);
            st.text = statement.text;
            st.snapshot_idx = slots[i].snapshot_idx;
            st.plan_statement_index = slots[i].statement_index;
            st.parent_object_id = statement.parent_object_id;
            st.source_offset = statement.statement_start_offset;
            st.parent_statement_id = statement.parent_statement_index;
            if (const auto* m = metadata(slots[i].snapshot_idx)) {
                st.handle_sequence_id = m->handle_sequence_id;
                st.plan_handle_hex = m->plan_handle_hex;
                st.nest_level = m->nest_level;
            }
            if (st.source_offset >= 0 && !statement.structural)
                note_unique(unique_offsets, st.source_offset, st.statement_id);
            rows.statements.push_back(std::move(st));
        }
        for (const auto& aggregate : profiles) {
            const int row = unique_row(unique_offsets, aggregate.statement_start_offset);
            if (row < 0) continue;
            osession::RuntimeSample runtime;
            runtime.item = item;
            runtime.statement_id = row;
            apply_profile(runtime, aggregate);
            rows.runtime.push_back(runtime);
        }
    }

    // Plan-level waits shared by several invocations stay item-level.
    rows.waits.reserve(td.waits.size());
    for (const auto& wait : td.waits) {
        osession::WaitAggregate ow;
        ow.item = item;
        ow.statement_id = unique_row(unique_handles, wait.parent_plan_handle_hex);
        ow.wait_type = wait.wait_type;
        ow.duration_ms = wait.total_duration_ms;
        ow.signal_ms = wait.total_signal_ms;
        rows.waits.push_back(std::move(ow));
    }
    return rows;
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
        auto out = osession::File::create(out_path);
        out.set_meta("source_pesession", in_path);
        out.begin_transaction();

        for (auto& meta : idx) {
            const std::string where = "item " + std::to_string(meta.file_number);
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
            // One pass over the blob for every artefact. A missing entry is
            // an empty item; an unreadable one fails the conversion.
            PeSessionItemPayload payload;
            std::vector<StatementRuntimeAgg> profiles;
            try {
                payload = read_pesession_item_payload(in_path, meta.file_number);
                profiles = read_pesession_runtime(in_path, meta.file_number);
            } catch (const PeSessionError& e) {
                throw PeSessionError(where + ": " + e.what());
            }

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

            // Preserve each XML verbatim, independently of shape
            // deduplication, and parse its statement slots.
            const auto& blocks = payload.showplan_xml_blocks;
            std::vector<int64_t> plan_ids(blocks.size());
            showplan::Plan plan;
            std::vector<PlanStatementSlot> slots;
            int skipped = 0;
            std::string first_skip_error;
            for (size_t b = 0; b < blocks.size(); ++b) {
                const auto& xml = blocks[b];
                plan_ids[b] = out.add_plan(xml);
                osession::PlanSnapshot snap;
                snap.item = meta.file_number;
                snap.snapshot_idx = static_cast<int>(b);
                snap.plan_id = plan_ids[b];
                out.add_plan_snapshot(snap, xml);
                ++rep.blocks;
                // An unparseable snapshot contributes no statement slots, so
                // its traces stay text-only rows, as in a direct open.
                showplan::Plan parsed;
                try {
                    parsed = showplan::parse_xml(xml);
                } catch (const showplan::ParseError& e) {
                    if (skipped++ == 0) first_skip_error = e.what();
                    continue;
                }
                for (size_t s = 0; s < parsed.statements.size(); ++s)
                    slots.push_back({static_cast<int>(b), static_cast<int>(s)});
                showplan::append(plan, std::move(parsed));
            }
            if (skipped > 0)
                rep.warnings.push_back(
                    "Item " + std::to_string(meta.file_number) + ": " + std::to_string(skipped) +
                    (skipped == 1 ? " plan snapshot could not be read and was skipped ("
                                  : " plan snapshots could not be read and were skipped (") +
                    first_skip_error + ")");

            auto rows = to_osession_rows(meta.file_number, payload.traces,
                                         profiles, plan, slots);
            for (auto& st : rows.statements) {
                if (st.snapshot_idx >= 0) st.plan_id = plan_ids[st.snapshot_idx];
                out.add_statement(st);
                ++rep.statements;
            }
            for (const auto& runtime : rows.runtime) {
                out.add_runtime(runtime);
                ++rep.runtime_rows;
            }
            std::vector<osession::TraceEvent> event_batch(1);
            for (auto& event : rows.events) {
                event_batch.front() = std::move(event);
                out.add_trace_events(meta.file_number, event_batch.front().statement_id,
                                     event_batch);
                ++rep.trace_events;
            }
            for (const auto& trace : payload.traces.traces)
                if (trace.object_id != 0 && !trace.object_name.empty())
                    out.add_object_name(trace.object_id, trace.object_name);
            for (const auto& wait : rows.waits) {
                out.add_wait(wait);
                ++rep.waits;
            }
        }
        out.commit();
        // Leave a standalone rollback-journal file: read-only opens of a WAL
        // database create persistent sidecars beside the user's file.
        out.checkpoint();
    } catch (const std::exception& e) {
        rep.error = e.what();
        // A partial file must not be mistaken for a complete conversion.
        for (const char* suffix : {"", "-wal", "-shm", "-journal"})
            fs::remove(out_path + suffix, ec);
        return rep;
    }

    rep.in_size  = static_cast<int64_t>(fs::file_size(in_path, ec));
    rep.out_size = static_cast<int64_t>(fs::file_size(out_path, ec));
    rep.elapsed_s = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - t0).count();
    return rep;
}

}  // namespace pesession
