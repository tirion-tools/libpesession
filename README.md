# libpesession

Clean-room reader for SentryOne / SolarWinds Plan Explorer `.pesession` archives with a converter to `.osession`. Built from public Microsoft NRBF and ShowPlanXML specifications by [Tirion](https://tirion.tools) for [Calliper](https://github.com/tirion-tools/calliper).

## CMake targets

| Target | Header | Purpose |
|---|---|---|
| `pesession::pesession` | `pesession/pesession.hpp` | `.pesession` ZIP + NRBF reader (no `libosession` dependency) |
| `pesession::correlation` | `pesession/correlation.hpp` | Statement/plan/parent correlation policy |
| `pesession::convert` | `pesession/pesession_to_osession.hpp` | `.pesession` → `.osession` converter |

## Usage

```cmake
add_subdirectory(path/to/libpesession)
target_link_libraries(my_app PRIVATE pesession::pesession) # reader only
target_link_libraries(my_app PRIVATE pesession::convert)   # reader + correlation + converter
```

Depends on sibling checkouts of [`libshowplan`](https://github.com/tirion-tools/libshowplan), [`libnrbf`](https://github.com/tirion-tools/libnrbf), and [`libosession`](https://github.com/tirion-tools/libosession) (override via `-DSHOWPLAN_DIR`, `-DNRBF_DIR`, `-DOSESSION_DIR`), plus `nlohmann/json` via `FetchContent`.

## Build

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build
```

## Reference

See [`docs/reference.md`](docs/reference.md) for the archive entry layout, full function table, error handling, UTC vs captured-clock rules, and statement-correlation invariants.

## License

MIT ([`LICENSE`](LICENSE)).
