// SPDX-License-Identifier: MIT
// Single-item bench. Mirrors calliper's click-to-plan timing path:
// extract, then phase-1 (showplan grep + parse), then phase-2 (NRBF
// parse + runtime read). Prints per-phase median across N runs.
//
// Usage: bench_single_item <in.pesession> <file_number> [<runs>]

#include <pesession/pesession.hpp>
#include <showplan/showplan.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using clk = std::chrono::steady_clock;

static double ms_since(clk::time_point t0) {
    auto d = clk::now() - t0;
    return std::chrono::duration<double, std::milli>(d).count();
}

struct Sample {
    double extract_ms     = 0;
    double phase1_ms      = 0;
    double phase2_ms      = 0;
    double click_plan_ms  = 0;
    // Wall of extract followed by phase-1 || phase-2 in the GUI's
    // parallel orchestration.
    double click_det_ms   = 0;
};

static double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

// CLI ints from strtol with a fall-back. Bench inputs are operator-
// supplied so a non-numeric token is a usage error, not malicious.
static int parse_int(const char* s, int fallback) {
    if (!s || !*s) return fallback;
    char* end = nullptr;
    long  v   = std::strtol(s, &end, 10);
    if (end == s || *end != '\0') return fallback;
    return static_cast<int>(v);
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr,
            "usage: %s <in.pesession> <file_number> [<runs=5>]\n",
            argv[0]);
        return 2;
    }
    const std::string path = argv[1];
    const int         fn   = parse_int(argv[2], 0);
    const int         runs = argc >= 4 ? parse_int(argv[3], 5) : 5;

    std::vector<Sample> samples;
    samples.reserve(runs);

    for (int i = 0; i < runs; ++i) {
        Sample s;
        auto t0 = clk::now();
        const auto entry =
            pesession::read_pesession_queryanalysis_blob(path, fn);
        s.extract_ms = ms_since(t0);
        if (!entry) {
            std::fprintf(stderr, "item %d not found in %s\n",
                         fn, path.c_str());
            return 1;
        }
        const std::string& blob = *entry;

        auto t1 = clk::now();
        auto xmls = pesession::scan_showplan_blocks(blob);
        for (auto& xml : xmls) {
            // Malformed plans skipped silently; we're timing the
            // common path, not validating fixtures.
            try { (void)showplan::parse_xml(xml); }
            catch (...) {}  // NOLINT(bugprone-empty-catch)
        }
        s.phase1_ms = ms_since(t1);

        auto t2 = clk::now();
        (void)pesession::parse_pesession_queryanalysis(blob);
        (void)pesession::read_pesession_runtime(path, fn);
        s.phase2_ms = ms_since(t2);

        s.click_plan_ms = s.extract_ms + s.phase1_ms;
        s.click_det_ms  = s.extract_ms +
                          std::max(s.phase1_ms, s.phase2_ms);

        std::printf("run %d:  extract=%6.1f  ph1=%6.1f  ph2=%6.1f  "
                    "click-plan=%6.1f  click-det=%6.1f  (ms)\n",
                    i + 1, s.extract_ms, s.phase1_ms, s.phase2_ms,
                    s.click_plan_ms, s.click_det_ms);
        samples.push_back(s);
    }

    std::vector<double> ex;
    std::vector<double> p1;
    std::vector<double> p2;
    std::vector<double> cp;
    std::vector<double> cd;
    for (auto& s : samples) {
        ex.push_back(s.extract_ms);
        p1.push_back(s.phase1_ms);
        p2.push_back(s.phase2_ms);
        cp.push_back(s.click_plan_ms);
        cd.push_back(s.click_det_ms);
    }
    std::printf("\nmedian  extract=%6.1f  ph1=%6.1f  ph2=%6.1f  "
                "click-plan=%6.1f  click-det=%6.1f  (ms)\n",
                median(ex), median(p1), median(p2),
                median(cp), median(cd));
    return 0;
}
