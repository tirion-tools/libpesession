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

| Function | Purpose |
|---|---|
| `read_pesession_index(path)` | List every item |
| `read_pesession_runtime(path, file_number)` | Per-statement aggregates |
| `read_pesession_traces(path, file_number)` | TraceRowEx + QueryStats + WaitAggregate + PlanData |
| `read_pesession_connection_params(path, file_number)` | ConnectionParameters (auth, server version, login) |
| `read_pesession_batch_text(path, file_number)` | Raw user-submitted batch SQL |
| `read_pesession_index_analyzer_gz(path, file_number)` | Gzipped JSON for the Index Analyzer panel |
| `extract_pesession_xml_blocks(path, file_number)` | All `<ShowPlanXML>` blobs in document order |
| `convert_pesession_to_osession(in, out)` | Preserve snapshots and individual trace invocations |
| `match_trace_to_plan(key, candidates)` | Unique evidence-constrained plan match; `-1` if ambiguous |
| `trace_parent_indices(traces)` | Completion-order parents within captured server/session/request scope |
| `read_pesession_item_payload(path, file_number)` | Fused extraction; preferred over the deprecated individual readers |

### Invocation identity and mapping

`TraceMetrics` retains `trace_id`, `handle_sequence_id`, start/end offsets,
module provenance, runtime counters and capture scope. Missing trace IDs,
handle sequences and scope IDs remain `-1`; missing end offsets remain `0`.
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
in consumers. Conversion preserves both clocks in osession format 5, using
the unchanged OEV4 event layout. Per-item `Comments` metadata is retained in
`PeSessionMeta::comments` and written to the corresponding session item.

`SessionTraceData.plans` replaces `plan_handles`. Each `PlanMetadata` contains
`plan_handle_hex`, `handle_sequence_id` and `nest_level`, aligned to
`scan_showplan_blocks()` through the actual `PlanData._QueryPlan` string
reference. Missing, compressed-only or conflicting associations stay default;
array position is not evidence of ownership.

Conversion writes one statement, trace event and runtime row per invocation,
even for identical SQL in repeated calls or different modules. It preserves
explicit `parent_statement_id` and records `snapshot_idx` plus
`plan_statement_index` only for a unique match constrained by available text,
module, source offset, plan handle and handle sequence. Nest level corroborates
but does not override conflicting identity. Ambiguous plans remain unmapped,
and plan-level waits shared by multiple invocations remain item-level.
Trace-free captures retain parsed XML parent links; liveexecution aggregates
are attached only by unique captured offsets, never by sorted vector position.

Older TraceRow captures may not contain a handle sequence or end offset.
`Handle`, `BigintData1/2` and arbitrary metadata dictionary values are not
substituted for those fields. Other unsupported NRBF properties and compressed
query-plan-only payloads are not reconstructed by the converter.

The `pesession_smoke` regression uses synthetic NRBF/ZIP input to exercise
repeated calls, cross-module matching, forward references, out-of-order object
definitions, parent scoping, independent UTC/captured clocks (including absent
values) and converter round-trip metrics without a server.

## Layout

```
libpesession/
├── include/pesession/
│   ├── pesession.hpp
│   └── pesession_to_osession.hpp
├── src/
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
- [`libosession`](https://github.com/tirion-tools/libosession) (converter target)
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
target_link_libraries(my_app PRIVATE pesession::pesession)
```

## License

MIT. Issues at [github.com/tirion-tools/libpesession](https://github.com/tirion-tools/libpesession).
