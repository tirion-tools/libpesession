#include "pesession/correlation.hpp"
#include "pesession/pesession.hpp"
#include "pesession/pesession_to_osession.hpp"

#include <miniz.h>
#include <osession/osession.hpp>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#define CHECK(cond) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); \
    std::exit(1); } } while (0)

namespace {
constexpr uint64_t utc_start = (uint64_t(1) << 62) | 637000000000000000ULL;
constexpr uint64_t utc_end = (uint64_t(1) << 62) | 637000000139470000ULL;
constexpr uint64_t captured_start = (uint64_t(2) << 62) | 637000198000000000ULL;
constexpr uint64_t captured_end = (uint64_t(3) << 62) | 637000198139470000ULL;
void le(std::string& out, uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out.push_back(static_cast<char>(value >> (8 * i)));
}
void text(std::string& out, const std::string& value) {
    size_t size = value.size();
    while (size >= 128) { out.push_back(static_cast<char>((size & 127) | 128)); size >>= 7; }
    out.push_back(static_cast<char>(size));
    out += value;
}
struct Field { std::string name; int type; int64_t value; };
void object(std::string& out, int id, const std::string& name,
            const std::vector<Field>& fields) {
    out.push_back(5); // ClassWithMembersAndTypes
    le(out, id, 4);
    text(out, name);
    le(out, fields.size(), 4);
    for (const auto& field : fields) text(out, field.name);
    for (const auto& field : fields) out.push_back(field.type == -1 ? 2 : 0);
    for (const auto& field : fields) if (field.type != -1) out.push_back(field.type);
    le(out, 1, 4); // library
    for (const auto& field : fields) {
        if (field.type == -1) { out.push_back(9); le(out, field.value, 4); }
        else le(out, field.value, 8); // Int64 or DateTime
    }
}
Field integer(const char* name, int64_t value) {
    return {"<" + std::string(name) + ">k__BackingField", 9, value};
}
Field reference(const char* name, int id) {
    return {"<" + std::string(name) + ">k__BackingField", -1, id};
}
Field datetime(const char* name, uint64_t bits, bool inherited = false) {
    return {(inherited ? "TraceRow+<" : "<") + std::string(name) + ">k__BackingField",
            13, static_cast<int64_t>(bits)};
}
void string_object(std::string& out, int id, const std::string& value) {
    out.push_back(6); le(out, id, 4); text(out, value);
}
void handle(std::string& out, int id, unsigned char value) {
    out.push_back(15); le(out, id, 4); le(out, 64, 4); out.push_back(2);
    out.append(64, static_cast<char>(value));
}
std::string plan_xml(int module) {
    return "<ShowPlanXML xmlns=\"http://schemas.microsoft.com/sqlserver/2004/07/showplan\">"
        "<BatchSequence><Batch><Statements><StmtSimple StatementId=\"1\" "
        "StatementText=\"SELECT 1\" StatementType=\"SELECT\" ParentObjectId=\"" +
        std::to_string(module) + "\" StatementStartOffset=\"20\">"
        "<QueryPlan><RelOp NodeId=\"0\" PhysicalOp=\"Constant Scan\" "
        "LogicalOp=\"Constant Scan\" EstimateRows=\"1\"><ConstantScan/>"
        "</RelOp></QueryPlan></StmtSimple></Statements></Batch></BatchSequence></ShowPlanXML>";
}
struct Invocation { int64_t id; int module; int nest; int request; int64_t cpu; };
const std::vector<Invocation> invocations{
    {30, 202, 2, 1, 300}, {40, 0, 1, 1, 400},
    {10, 101, 2, 1, 100}, {20, 0, 1, 1, 200},
    {15, 101, 2, 2, 150}, {25, 0, 1, 2, 250},
    {50, 101, 2, 1, 500}, {60, 0, 1, 1, 600}};
std::string fixture(bool unreadable_first_plan = false) {
    std::string out(1, '\0'); // SerializedStreamHeader
    le(out, 1, 4); le(out, uint32_t(-1), 4); le(out, 1, 4); le(out, 0, 4);
    out.push_back(12); le(out, 1, 4); text(out, "Fixture");
    for (int p : {1, 2}) {
        object(out, p, "Intercerve.SqlServer.Plans.PlanData", {
            integer("HandleSequenceID", p * 11), integer("NestLevel", 2),
            reference("PlanHandle", 500 + p), {"_QueryPlan", -1, 600 + p}});
    }
    int object_id = 10;
    for (const auto& invocation : invocations) {
        const int module_slot = invocation.module == 202 ? 2 : 1;
        object(out, object_id++, "Intercerve.SqlServer.Trace.TraceRowEx", {
            integer("ID", invocation.id), integer("ObjectID", invocation.module),
            integer("NestLevel", invocation.nest), integer("Spid", 7),
            integer("TraceServerID", 3), integer("RequestID", invocation.request),
            integer("Cpu", invocation.cpu), integer("Duration", invocation.cpu * 2),
            integer("Reads", invocation.cpu / 10), integer("Writes", 2),
            integer("RowCounts", invocation.cpu / 100), integer("Offset", 20),
            integer("OffsetEnd", 80), integer("LineNumber", 4),
            integer("HandleSequenceID", invocation.module ? module_slot * 11 : -1),
            datetime("StartTimeUtc", invocation.id == 30 ? utc_start : 0),
            datetime("EndTimeUtc", invocation.id == 30 ? utc_end : 0),
            datetime("StartTime", invocation.module ? captured_start + invocation.id : 0, true),
            datetime("EndTime", invocation.module ? captured_end + invocation.id : 0, true),
            reference("PlanHandle", 500 + module_slot),
            reference("TextData", invocation.module ? 700 : 701),
            reference("ObjectName", invocation.module == 202 ? 703 : 702)});
    }
    // Definitions intentionally do not follow PlanData or completion order.
    string_object(out, 602, unreadable_first_plan ? "<ShowPlanXML><BatchSequence></ShowPlanXML>"
                                                  : plan_xml(202));
    string_object(out, 601, plan_xml(101));
    string_object(out, 700, "SELECT 1");
    string_object(out, 701, "EXEC p");
    string_object(out, 702, "dbo.one");
    string_object(out, 703, "dbo.two");
    handle(out, 501, 0x11); handle(out, 502, 0x22);
    out.push_back(11); // MessageEnd
    return out;
}
void check_trace_metric_units() {
    std::string out(1, '\0');
    le(out, 1, 4); le(out, uint32_t(-1), 4); le(out, 1, 4); le(out, 0, 4);
    out.push_back(12); le(out, 1, 4); text(out, "Fixture");
    // Native trace milliseconds must become canonical microseconds, without
    // scaling page/row counts or replacing actuals with timestamp differences.
    object(out, 1, "Intercerve.SqlServer.Trace.TraceRowEx", {
        integer("Duration", 13945), integer("Cpu", 77795),
        integer("Reads", 853073), integer("Writes", 3), integer("RowCounts", 12),
        datetime("StartTimeUtc", utc_start),
        datetime("EndTimeUtc", utc_end),
        datetime("StartTime", captured_start, true),
        datetime("EndTime", captured_end, true)});
    object(out, 2, "Intercerve.SqlServer.Trace.TraceRow", {
        integer("Duration", 1), integer("Cpu", 0)});
    object(out, 3, "Intercerve.SqlServer.Trace.TraceRowEx", {
        datetime("StartTimeUtc", utc_start), datetime("EndTimeUtc", utc_end)});
    out.push_back(11);
    const auto payload = pesession::parse_pesession_queryanalysis(out);
    CHECK(payload.traces.traces.size() == 3);
    const auto& trace = payload.traces.traces[0];
    CHECK(trace.duration_us == 13945000);
    CHECK(trace.cpu_us == 77795000);
    CHECK(trace.reads == 853073);
    CHECK(trace.writes == 3);
    CHECK(trace.row_count == 12);
    CHECK(trace.start_dt_raw == utc_start);
    CHECK(trace.end_dt_raw == utc_end);
    CHECK(trace.captured_start_dt_raw == captured_start);
    CHECK(trace.captured_end_dt_raw == captured_end);
    CHECK(payload.traces.traces[1].duration_us == 1000);
    CHECK(payload.traces.traces[1].cpu_us == 0);
    CHECK(payload.traces.traces[1].start_dt_raw == 0);
    CHECK(payload.traces.traces[1].end_dt_raw == 0);
    CHECK(payload.traces.traces[1].captured_start_dt_raw == 0);
    CHECK(payload.traces.traces[1].captured_end_dt_raw == 0);
    CHECK(payload.traces.traces[2].start_dt_raw == utc_start);
    CHECK(payload.traces.traces[2].end_dt_raw == utc_end);
    CHECK(payload.traces.traces[2].captured_start_dt_raw == 0);
    CHECK(payload.traces.traces[2].captured_end_dt_raw == 0);
}
void write_archive(const std::filesystem::path& path, const std::string& blob) {
    mz_zip_archive zip{};
    CHECK(mz_zip_writer_init_file(&zip, path.string().c_str(), 0));
    const std::string meta = "{\"PlanExplorerSessionItemMetadataItems\":[{\"FileNumber\":1,\"PlanType\":\"Actual\"}]}";
    CHECK(mz_zip_writer_add_mem(&zip, "meta.json", meta.data(), meta.size(), MZ_DEFAULT_COMPRESSION));
    CHECK(mz_zip_writer_add_mem(&zip, "1.queryanalysis", blob.data(), blob.size(), MZ_DEFAULT_COMPRESSION));
    CHECK(mz_zip_writer_finalize_archive(&zip));
    CHECK(mz_zip_writer_end(&zip));
}
std::vector<pesession::TraceOrderKey> order_keys(const std::vector<pesession::TraceMetrics>& traces) {
    std::vector<pesession::TraceOrderKey> keys;
    for (const auto& t : traces)
        keys.push_back({t.trace_id, t.nest_level, t.start_dt_raw, t.end_dt_raw,
                        t.session_id, t.request_id, t.trace_server_id});
    return keys;
}
// Corrupt, truncated or unparseable content is an error, never an empty item.
// Only an entry the archive does not contain is absent data.
void check_read_failures() {
    const auto dir = std::filesystem::temp_directory_path();
    const auto input = dir / "pesession_read_failure.pesession";
    const auto output = dir / "pesession_read_failure.osession";
    const auto convert_error = [&] {
        const auto report = pesession::convert_pesession_to_osession(input.string(), output.string());
        return report.error;
    };
    const auto payload_throws = [&] {
        try { (void)pesession::read_pesession_item_payload(input.string(), 1); }
        catch (const pesession::PeSessionError&) { return true; }
        return false;
    };

    auto truncated = fixture();
    truncated.resize(truncated.size() / 2);
    write_archive(input, truncated);
    CHECK(payload_throws());
    CHECK(convert_error().find("item 1") != std::string::npos);
    CHECK(!std::filesystem::exists(output));

    // An unreadable plan snapshot is skipped with a warning: the other
    // plans convert and its statements stay as text-only rows.
    write_archive(input, fixture(true));
    CHECK(!payload_throws());
    {
        const auto report = pesession::convert_pesession_to_osession(input.string(), output.string());
        CHECK(report.error.empty() && report.blocks == 2);
        CHECK(report.statements == static_cast<int>(invocations.size()));
        CHECK(report.warnings.size() == 1);
        CHECK(report.warnings[0].rfind("Item 1: 1 plan snapshot could not be read and was skipped (", 0) == 0);
        const auto file = osession::File::open_read(output.string());
        const auto statements = file.statements(1);
        CHECK(statements.size() == invocations.size());
        for (size_t i = 0; i < invocations.size(); ++i) {
            CHECK(statements[i].text == (invocations[i].module ? "SELECT 1" : "EXEC p"));
            CHECK(statements[i].snapshot_idx == (invocations[i].module == 101 ? 1 : -1));
            CHECK((statements[i].plan_id != 0) == (invocations[i].module == 101));
        }
    }

    {
        // Deflate stream that cannot inflate to the declared size.
        mz_zip_archive zip{};
        CHECK(mz_zip_writer_init_file(&zip, input.string().c_str(), 0));
        const std::string meta = "{\"PlanExplorerSessionItemMetadataItems\":[{\"FileNumber\":1}]}";
        CHECK(mz_zip_writer_add_mem(&zip, "meta.json", meta.data(), meta.size(), MZ_DEFAULT_COMPRESSION));
        const std::string garbage(64, '\xff');
        CHECK(mz_zip_writer_add_mem_ex(&zip, "1.queryanalysis", garbage.data(), garbage.size(), nullptr, 0,
                                       MZ_ZIP_FLAG_COMPRESSED_DATA, 4096, 0));
        CHECK(mz_zip_writer_finalize_archive(&zip));
        CHECK(mz_zip_writer_end(&zip));
    }
    CHECK(payload_throws());
    CHECK(!convert_error().empty());

    {
        // Non-NRBF entries (raw ShowPlanXML; MessagePack from newer Plan
        // Explorer) hold no NRBF data to decode; their plans still convert.
        mz_zip_archive zip{};
        CHECK(mz_zip_writer_init_file(&zip, input.string().c_str(), 0));
        const std::string meta = "{\"PlanExplorerSessionItemMetadataItems\":[{\"FileNumber\":1}]}";
        const std::string xml = plan_xml(101);
        const std::string msgpack = "\x82\xafSampleFrequency\x01";
        CHECK(mz_zip_writer_add_mem(&zip, "meta.json", meta.data(), meta.size(), MZ_DEFAULT_COMPRESSION));
        CHECK(mz_zip_writer_add_mem(&zip, "1.queryanalysis", xml.data(), xml.size(), MZ_DEFAULT_COMPRESSION));
        CHECK(mz_zip_writer_add_mem(&zip, "1.liveexecution", msgpack.data(), msgpack.size(), MZ_DEFAULT_COMPRESSION));
        CHECK(mz_zip_writer_finalize_archive(&zip));
        CHECK(mz_zip_writer_end(&zip));
    }
    CHECK(pesession::read_pesession_item_payload(input.string(), 1).showplan_xml_blocks.size() == 1);
    CHECK(pesession::read_pesession_runtime(input.string(), 1).empty());
    {
        const auto report = pesession::convert_pesession_to_osession(input.string(), output.string());
        CHECK(report.error.empty() && report.blocks == 1 && report.statements == 1);
    }

    {
        // An index item without .queryanalysis or .liveexecution entries.
        mz_zip_archive zip{};
        CHECK(mz_zip_writer_init_file(&zip, input.string().c_str(), 0));
        const std::string meta = "{\"PlanExplorerSessionItemMetadataItems\":[{\"FileNumber\":1}]}";
        CHECK(mz_zip_writer_add_mem(&zip, "meta.json", meta.data(), meta.size(), MZ_DEFAULT_COMPRESSION));
        CHECK(mz_zip_writer_finalize_archive(&zip));
        CHECK(mz_zip_writer_end(&zip));
    }
    CHECK(!payload_throws());
    CHECK(pesession::read_pesession_runtime(input.string(), 1).empty());
    const auto report = pesession::convert_pesession_to_osession(input.string(), output.string());
    CHECK(report.error.empty() && report.items == 1 && report.blocks == 0 && report.statements == 0);

    std::filesystem::remove(input);
    std::filesystem::remove(output);
}
} // namespace

int main() {
    check_trace_metric_units();
    check_read_failures();
    const auto blob = fixture();
    const auto payload = pesession::parse_pesession_queryanalysis(blob);
    CHECK(payload.traces.traces.size() == invocations.size());
    CHECK(payload.traces.plans.size() == 2);
    CHECK(payload.traces.plans[0].handle_sequence_id == 22);
    CHECK(payload.traces.plans[1].handle_sequence_id == 11);
    CHECK(payload.traces.plans[0].plan_handle_hex == std::string(128, '2'));
    const std::vector<int> expected_parents{1, -1, 3, -1, 5, -1, 7, -1};
    CHECK(pesession::trace_parent_indices(order_keys(payload.traces.traces)) == expected_parents);

    auto one = showplan::parse_xml(plan_xml(101));
    auto two = showplan::parse_xml(plan_xml(202));
    std::vector<pesession::PlanMatchCandidate> candidates{
        {&one.statements[0], 0, 0}, {&two.statements[0], 1, 0}};
    const auto match = [&](const pesession::TraceMatchKey& trace) {
        return pesession::PlanMatchIndex(candidates).match(trace);
    };
    CHECK(match({" SELECT 1\n", 202, 20}) == 1);
    CHECK(match({"SELECT 1", 0, 20}) == -1);
    CHECK(match({"SELECT 1", 202, 22}) == -1);
    CHECK(match({"SELECT 2", 202, 20}) == -1); // another text never matches
    candidates.push_back(candidates[1]);
    CHECK(match({"SELECT 1", 202, 20}) == -1);
    candidates[0].handle_sequence_id = -4;
    candidates[1].handle_sequence_id = 22;
    candidates[2].handle_sequence_id = 22;
    CHECK(match({"SELECT 1", 0, 20, {}, -4}) == 0);

    auto unknown = order_keys(payload.traces.traces);
    for (auto& trace : unknown) trace.trace_id = -1;
    CHECK(pesession::trace_parent_indices(unknown) == std::vector<int>(invocations.size(), -1));
    auto clock_skew = order_keys(payload.traces.traces);
    for (auto& trace : clock_skew) {
        trace.start_dt_raw = 1000;
        trace.end_dt_raw = 2000;
    }
    // Captured completion IDs still identify the invocation when timestamps
    // put a child's start before, or its end after, the enclosing EXEC.
    clock_skew[0].start_dt_raw = 999;
    clock_skew[2].end_dt_raw = 2001;
    CHECK(pesession::trace_parent_indices(clock_skew) == expected_parents);
    for (size_t i = 0; i < unknown.size(); ++i) {
        unknown[i].start_dt_raw = 1;
        unknown[i].end_dt_raw = 100 + invocations[i].id;
    }
    // Without IDs, unique UTC completion times plus containment give ancestry.
    CHECK(pesession::trace_parent_indices(unknown) == expected_parents);
    unknown[1].start_dt_raw = 2;
    auto disjoint_parents = expected_parents;
    disjoint_parents[0] = -1;
    CHECK(pesession::trace_parent_indices(unknown) == disjoint_parents);
    auto other_server = order_keys(payload.traces.traces);
    other_server[0].server_scope = 4;
    CHECK(pesession::trace_parent_indices(other_server)[0] == -1);
    auto other_session = order_keys(payload.traces.traces);
    other_session[0].session_id = 8;
    CHECK(pesession::trace_parent_indices(other_session)[0] == -1);

    const auto input = std::filesystem::temp_directory_path() / "pesession_invocations_fixture.pesession";
    const auto output = std::filesystem::temp_directory_path() / "pesession_invocations_fixture.osession";
    write_archive(input, blob);
    const auto report = pesession::convert_pesession_to_osession(input.string(), output.string());
    CHECK(report.error.empty());
    CHECK(report.statements == static_cast<int>(invocations.size()));
    CHECK(report.trace_events == static_cast<int>(invocations.size()));
    CHECK(report.runtime_rows == static_cast<int>(invocations.size()));
    {
        const auto file = osession::File::open_read(output.string());
        const auto statements = file.statements(1);
        CHECK(statements.size() == invocations.size());
        for (size_t i = 0; i < invocations.size(); ++i) {
            const auto& invocation = invocations[i];
            const auto& statement = statements[i];
            CHECK(statement.trace_id == invocation.id);
            CHECK(statement.parent_object_id == invocation.module);
            CHECK(statement.parent_statement_id == expected_parents[i]);
            CHECK(statement.nest_level == invocation.nest);
            CHECK(statement.line_number == 4);
            CHECK(statement.source_offset == 20);
            CHECK(statement.snapshot_idx == (invocation.module == 202 ? 0 : invocation.module ? 1 : -1));
            CHECK(statement.plan_statement_index == (invocation.module ? 0 : -1));
            CHECK(statement.handle_sequence_id == (invocation.module == 202 ? 22 : invocation.module ? 11 : -1));
            const auto events = file.trace_events(1, static_cast<int>(i));
            CHECK(events.size() == 1);
            CHECK(events[0].trace_id == invocation.id);
            CHECK(events[0].request_id == invocation.request);
            CHECK(events[0].session_id == 7);
            CHECK(events[0].trace_server_id == 3);
            CHECK(events[0].cpu_us == invocation.cpu * 1000);
            CHECK(events[0].elapsed_us == invocation.cpu * 2000);
            CHECK(events[0].offset_end_bytes == 80);
            CHECK(events[0].handle_sequence_id == statement.handle_sequence_id);
            CHECK(events[0].start_dt_raw == (invocation.id == 30 ? utc_start : 0));
            CHECK(events[0].end_dt_raw == (invocation.id == 30 ? utc_end : 0));
            CHECK(events[0].captured_start_dt_raw ==
                  (invocation.module ? captured_start + invocation.id : 0));
            CHECK(events[0].captured_end_dt_raw ==
                  (invocation.module ? captured_end + invocation.id : 0));
            const auto runtime = file.runtime(1, static_cast<int>(i));
            CHECK(runtime.size() == 1);
            CHECK(runtime[0].cpu_us == invocation.cpu * 1000);
            CHECK(runtime[0].elapsed_us == invocation.cpu * 2000);
            CHECK(runtime[0].reads == invocation.cpu / 10);
            CHECK(runtime[0].row_count == invocation.cpu / 100);
        }
        const auto snapshots = file.plan_snapshots(1);
        CHECK(file.plan_snapshot_xml(snapshots[statements[0].snapshot_idx].snapshot_id) == plan_xml(202));
        CHECK(file.plan_snapshot_xml(snapshots[statements[2].snapshot_idx].snapshot_id) == plan_xml(101));
    }
    // The read-only open above must not leave sidecars: the published file is
    // standalone, so it can be shared or replaced without stale -wal/-shm files.
    for (const char* suffix : {"-wal", "-shm"})
        CHECK(!std::filesystem::exists(output.string() + suffix));
    std::filesystem::remove(input);
    std::filesystem::remove(output);
    std::puts("pesession invocation round-trip OK");
}
