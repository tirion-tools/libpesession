# libpesession

Reader for SentryOne / SolarWinds Plan Explorer `.pesession` archives. Includes a converter to `.osession` preserving every captured XML snapshot and supported trace fields.

Maintained by [Tirion](https://tirion.tools). Used by [Calliper](https://github.com/tirion-tools/calliper). MIT.

Built clean-room from public Microsoft NRBF and ShowPlanXML specifications. No SolarWinds binary is referenced.

## Status

1.0. Stable API.

## What it reads

A `.pesession` is a ZIP with per-item entries:

| Entry | Contents |
|---|---|
| `<n>.queryanalysis` | NRBF blob: TraceRowEx, QueryStats, WaitAggregate, PlanData, ConnectionParameters, batch text, Index Analyzer JSON |
| `<n>.liveexecution` | Per-statement aggregates (cpu_ms, elapsed_ms, reads, writes, row_count) keyed by source offset |
| `<n>.queryplan` | Backup merged showplan XML (optional) |
| `meta.json` | Per-item metadata |

## Surface

Three CMake targets:

| Target | Header | Purpose |
|---|---|---|
| `pesession::pesession` | `pesession/pesession.hpp` | The `.pesession` reader; no osession dependency |
| `pesession::correlation` | `pesession/correlation.hpp` | Statement correlation policy for any capture source |
| `pesession::convert` | `pesession/pesession_to_osession.hpp` | `.pesession` → `.osession` row mapping and converter |

| Function | Purpose |
|---|---|
| `read_pesession_index(path)` | List every item |
| `read_pesession_item_payload(path, file_number)` | One extract + NRBF parse: XML blocks, traces, connection, batch text, Index Analyzer gz |
| `read_pesession_queryanalysis_blob` / `scan_showplan_blocks` / `parse_pesession_queryanalysis` | The same, split for staged loading |
| `read_pesession_runtime(path, file_number)` | Per-statement liveexecution aggregates |
| `read_pesession_item(path, file_number, blocks)` | One item's merged parsed plan |
| `PlanMatchIndex(candidates).match(key)` | Unique evidence-constrained plan match, scoring only same-text candidates; `-1` if ambiguous |
| `trace_parent_indices(keys)` | Completion-order parents within captured server/session/request scope |
| `trim_statement_text(text)` | The whitespace rule for statement text comparison |
| `to_osession_rows(item, traces, profiles, plan, slots)` | One item's osession statements, runtime, events and waits |
| `convert_pesession_to_osession(in, out)` | Preserve snapshots and individual trace invocations |

### Errors

An entry the archive does not contain is absent data: no `.queryanalysis`
gives an empty payload (`read_pesession_queryanalysis_blob` returns
`nullopt`), no `.liveexecution` gives no aggregates. An entry that is not an
NRBF stream (MessagePack from newer Plan Explorer builds, raw ShowPlanXML)
carries no NRBF data to decode; only its ShowPlanXML blocks are read.
Everything else throws `PeSessionError`: an unreadable archive, an entry
that fails to extract or inflate, and an NRBF stream that does not parse.
The converter reports those, and ShowPlanXML that does not parse, in
`ConvertReport::error` with the item (and snapshot) number, and leaves no
output file.

### Invocation identity and mapping

`TraceMetrics` retains `trace_id`, `handle_sequence_id`, start/end offsets,
module provenance, runtime counters and capture scope. Missing trace IDs,
handle sequences and scope IDs remain `-1`; missing end offsets remain `0`.
Correlation consumes only the narrow `TraceMatchKey`, `PlanMatchCandidate`
and `TraceOrderKey` evidence types, so live and `.osession` callers share it.
The trace vector is NRBF object-definition encounter order, **not** a positional
join to plan statements. Parent reconstruction orders by captured IDs within
`(trace_server_id, session_id, request_id)`, or unique canonical UTC completion
timestamps when IDs are unavailable. Ambiguous ordering stays root-level.

`start_dt_raw` / `end_dt_raw` retain `StartTimeUtc` / `EndTimeUtc` for
correlation and ordering. Independently, `captured_start_dt_raw` /
`captured_end_dt_raw` preserve the inherited TraceRow `StartTime` / `EndTime`
DateTime bits for source-clock display. All four use zero for unavailable.
Neither parser nor converter invents an offset or substitutes the viewer's
timezone; absent captured clocks require an explicitly labelled UTC fallback
in consumers. Conversion preserves both clocks in osession format 6, using
the unchanged OEV4 event layout. Per-item `Comments` metadata is retained in
`PeSessionMeta::comments` and written to the corresponding session item.

`SessionTraceData.plans` replaces `plan_handles`. Each `PlanMetadata` contains
`plan_handle_hex`, `handle_sequence_id` and `nest_level`, aligned to
`scan_showplan_blocks()` through the actual `PlanData._QueryPlan` string
reference. Missing, compressed-only or conflicting associations stay default;
array position is not evidence of ownership.

Conversion and a direct `.pesession` open share `to_osession_rows`: one
statement, trace event and runtime row per invocation, even for identical SQL
in repeated calls or different modules. It preserves
explicit `parent_statement_id` and records `snapshot_idx` plus
`plan_statement_index` only for a unique match constrained by available text,
module, source offset, plan handle and handle sequence. Nest level corroborates
but does not override conflicting identity. Ambiguous plans remain unmapped,
and plan-level waits shared by multiple invocations remain item-level.
Trace-free captures retain parsed XML parent links. Liveexecution enrichments
are attached only by unique captured offsets, including when trace rows exist.
Uniquely matched QueryStats supply UDF metrics. Extended runtime rows preserve
these displayed enrichments separately from the unchanged original trace
records; sorted vector position is never matching evidence.

TraceRow `Duration` / `Cpu` are milliseconds and are written as microseconds
(`× 1000`). Converters before osession format 5 wrote them unscaled; consumers
must normalize those older conversions. The finished `.osession` is checkpointed
out of WAL mode, so read-only opens do not create `-wal`/`-shm` sidecars.

Older TraceRow captures may not contain a handle sequence or end offset.
`Handle`, `BigintData1/2` and arbitrary metadata dictionary values are not
substituted for those fields. Other unsupported NRBF properties and compressed
query-plan-only payloads are not reconstructed by the converter.

The `pesession_smoke` regression uses synthetic NRBF/ZIP input to exercise
repeated calls, cross-module matching, forward references, out-of-order object
definitions, parent scoping, independent UTC/captured clocks (including absent
values), converter round-trip metrics and read-failure reporting without a
server.

## Layout

```
libpesession/
├── include/pesession/
│   ├── correlation.hpp
│   ├── pesession.hpp
│   └── pesession_to_osession.hpp
├── src/
│   ├── correlation.cpp
│   ├── pesession.cpp
│   └── pesession_to_osession.cpp
├── tests/
│   └── test_smoke.cpp
├── CMakeLists.txt
├── LICENSE
└── README.md
```

## Dependencies

- [`libshowplan`](https://github.com/tirion-tools/libshowplan)
- [`libnrbf`](https://github.com/tirion-tools/libnrbf)
- [`libosession`](https://github.com/tirion-tools/libosession) (correlation and converter targets)
- nlohmann/json (fetched via CMake `FetchContent`)
- miniz (vendored inside libosession)

Expected sibling layout:

```
<tree>/
├── libshowplan/
├── libnrbf/
├── libosession/
└── libpesession/
```

CMake resolves `../libshowplan` etc. by default. Override with `-DSHOWPLAN_DIR=…` / `-DNRBF_DIR=…` / `-DOSESSION_DIR=…`.

## Building

```bash
cd libpesession
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build
```

CMake integration:

```cmake
add_subdirectory(path/to/libpesession)
target_link_libraries(my_app PRIVATE pesession::pesession)   # reader only
target_link_libraries(my_app PRIVATE pesession::convert)     # + correlation, converter
```

## License

MIT. Issues at [github.com/tirion-tools/libpesession](https://github.com/tirion-tools/libpesession).
