// fulcrum_bench: per-message latency and throughput for fulcrum's book,
// matching engine and venue. See bench/results/README.md for how the
// published numbers were produced.

#include "fulcrum_git_info.hpp"
#include "latency_histogram.hpp"
#include "stopwatch.hpp"
#include "workloads.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <sys/utsname.h>
#endif

#ifndef FULCRUM_BUILD_CONFIG
#define FULCRUM_BUILD_CONFIG "unknown"
#endif
#ifndef FULCRUM_CXX_FLAGS
#define FULCRUM_CXX_FLAGS "unknown"
#endif
#ifndef FULCRUM_SANITIZERS
#define FULCRUM_SANITIZERS 0
#endif

using namespace fulcrum::bench;

namespace {

// --- Options --------------------------------------------------------------

struct Options {
    std::vector<WorkloadKind> workloads{WorkloadKind::Book, WorkloadKind::Engine, WorkloadKind::EngineFok,
                                        WorkloadKind::Venue, WorkloadKind::VenueStrict};
    std::size_t events = 1'000'000;
    std::size_t warmup = 100'000;
    int repeats = 5;
    std::uint64_t seed = 42;
    std::optional<TimerKind> timer;
    std::optional<unsigned> core = 1u;
    std::string json_path;
    std::uint64_t self_test_samples = 1'000'000;
    int profile_passes = 0; // > 0: only run the throughput loop this many times
    bool smoke = false;
};

[[noreturn]] void usage(const std::string& error) {
    std::cerr << "fulcrum_bench: " << error << "\n\n"
              << "Usage: fulcrum_bench [options]\n"
                 "  --workload book|engine|engine-fok|venue|venue-strict|all   (default all)\n"
                 "  --events N      measured messages per workload (default 1000000)\n"
                 "  --warmup N      untimed messages replayed first (default 100000)\n"
                 "  --repeats R     latency and throughput passes each (default 5)\n"
                 "  --seed S        generator seed (default 42)\n"
                 "  --timer tsc|steady   (default: tsc on Windows, steady elsewhere)\n"
                 "  --core N        pin to this logical core (default 1); --no-pin to skip\n"
                 "  --json PATH     also write the results as JSON\n"
                 "  --profile N     run only the throughput loop N times, for a profiler\n"
                 "  --smoke         20000 events, 2000 warmup, 1 repeat: a quick check that it runs\n";
    std::exit(1);
}

std::uint64_t parse_number(const std::string& flag, const char* text) {
    if (text == nullptr) usage(flag + " needs a value");
    char* end = nullptr;
    const unsigned long long v = std::strtoull(text, &end, 10);
    if (end == text || *end != '\0') usage(flag + ": not a number: " + text);
    return v;
}

Options parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const char* next = (i + 1 < argc) ? argv[i + 1] : nullptr;
        if (a == "--workload") {
            if (!next) usage("--workload needs a value");
            const std::string w = argv[++i];
            if (w == "all") continue;
            if (w == "book") o.workloads = {WorkloadKind::Book};
            else if (w == "engine") o.workloads = {WorkloadKind::Engine};
            else if (w == "engine-fok") o.workloads = {WorkloadKind::EngineFok};
            else if (w == "venue") o.workloads = {WorkloadKind::Venue};
            else if (w == "venue-strict") o.workloads = {WorkloadKind::VenueStrict};
            else usage("unknown workload: " + w);
        } else if (a == "--events") {
            o.events = parse_number(a, next); ++i;
        } else if (a == "--warmup") {
            o.warmup = parse_number(a, next); ++i;
        } else if (a == "--repeats") {
            o.repeats = static_cast<int>(parse_number(a, next)); ++i;
        } else if (a == "--seed") {
            o.seed = parse_number(a, next); ++i;
        } else if (a == "--timer") {
            if (!next) usage("--timer needs a value");
            const std::string t = argv[++i];
            if (t == "tsc") o.timer = TimerKind::Tsc;
            else if (t == "steady") o.timer = TimerKind::SteadyClock;
            else usage("unknown timer: " + t);
        } else if (a == "--core") {
            o.core = static_cast<unsigned>(parse_number(a, next)); ++i;
        } else if (a == "--no-pin") {
            o.core.reset();
        } else if (a == "--json") {
            if (!next) usage("--json needs a path");
            o.json_path = argv[++i];
        } else if (a == "--profile") {
            o.profile_passes = static_cast<int>(parse_number(a, next)); ++i;
        } else if (a == "--smoke") {
            o.smoke = true;
        } else {
            usage("unknown option: " + a);
        }
    }
    if (o.smoke) {
        o.events = 20'000;
        o.warmup = 2'000;
        o.repeats = 1;
        o.self_test_samples = 10'000;
    }
    if (o.events == 0) usage("--events must be positive");
    if (o.repeats < 1) usage("--repeats must be at least 1");
    return o;
}

// --- Build and machine facts ----------------------------------------------

std::string compiler() {
#if defined(__clang__)
    return std::string("clang ") + __clang_version__;
#elif defined(__GNUC__)
    return std::string("gcc ") + __VERSION__;
#elif defined(_MSC_VER)
    return "MSVC " + std::to_string(_MSC_FULL_VER);
#else
    return "unknown";
#endif
}

std::string standard_library() {
#if defined(_MSVC_STL_VERSION)
    return "MSVC STL " + std::to_string(_MSVC_STL_VERSION);
#elif defined(__GLIBCXX__)
    return "libstdc++ " + std::to_string(__GLIBCXX__);
#elif defined(_LIBCPP_VERSION)
    return "libc++ " + std::to_string(_LIBCPP_VERSION);
#else
    return "unknown";
#endif
}

std::string operating_system() {
#if defined(_WIN32)
    return "Windows";
#elif defined(__linux__)
    utsname u{};
    if (uname(&u) == 0) return std::string("Linux ") + u.release;
    return "Linux";
#else
    return "unknown";
#endif
}

// Why these numbers can't be published, if they can't.
std::vector<std::string> invalid_reasons() {
    std::vector<std::string> reasons;
#if !defined(NDEBUG)
    reasons.push_back("NDEBUG is not defined (assertions on, likely an unoptimized build)");
#endif
#if defined(_DEBUG)
    reasons.push_back("MSVC debug runtime (_DEBUG): checked iterators and debug heap");
#endif
#if FULCRUM_SANITIZERS
    reasons.push_back("built with AddressSanitizer and UndefinedBehaviorSanitizer");
#endif
    return reasons;
}

// --- Statistics across repeats --------------------------------------------

struct Spread {
    double median = 0, min = 0, max = 0;
    bool beyond_range = false;
};

Spread spread_of(std::vector<double> v, bool beyond_range = false) {
    Spread s;
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    const std::size_t n = v.size();
    s.median = (n % 2 == 1) ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
    s.min = v.front();
    s.max = v.back();
    s.beyond_range = beyond_range;
    return s;
}

struct Column {
    const char* label;
    double percentile; // < 0: mean; > 100: max
};
constexpr Column kColumns[] = {{"mean", -1}, {"p50", 50},      {"p90", 90},    {"p99", 99},
                               {"p99.9", 99.9}, {"p99.99", 99.99}, {"max", 101}};

struct OpStats {
    std::string op;
    std::uint64_t count = 0;
    std::vector<Spread> columns; // one per kColumns entry
};

OpStats stats_for(const std::string& op, const std::vector<const LatencyHistogram*>& per_repeat) {
    OpStats s{op, per_repeat.front()->count(), {}};
    for (const Column& c : kColumns) {
        std::vector<double> values;
        bool beyond = false;
        for (const LatencyHistogram* h : per_repeat) {
            if (c.percentile < 0) {
                values.push_back(h->mean());
            } else if (c.percentile > 100) {
                values.push_back(static_cast<double>(h->max()));
            } else {
                const auto p = h->percentile(c.percentile);
                values.push_back(static_cast<double>(p.ns));
                beyond = beyond || p.beyond_range;
            }
        }
        s.columns.push_back(spread_of(values, beyond));
    }
    return s;
}

struct WorkloadReport {
    WorkloadKind kind;
    std::size_t messages = 0;
    std::size_t warmup = 0;
    PassOutcome outcome;
    std::vector<std::uint64_t> migrated;
    std::vector<OpStats> ops;
    Spread throughput; // calls per second
};

// --- Output ---------------------------------------------------------------

std::string format_ns(double v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, v >= 100 ? "%.0f" : "%.1f", v);
    return buf;
}

std::string cell(const Spread& s) {
    std::string out = format_ns(s.median);
    if (s.max > s.min) out += " [" + format_ns(s.min) + "-" + format_ns(s.max) + "]";
    if (s.beyond_range) out += "+";
    return out;
}

std::string hex(std::uint64_t v) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "0x%016llx", static_cast<unsigned long long>(v));
    return buf;
}

void print_report(const WorkloadReport& r) {
    const PassOutcome& o = r.outcome;
    std::printf("\n== %s ==  %zu measured messages after %zu warmup\n", name(r.kind), r.messages, r.warmup);
    std::printf("   calls %llu, skipped %llu, trades %llu, resting orders %zu -> %zu, result hash %s\n",
                static_cast<unsigned long long>(o.calls), static_cast<unsigned long long>(o.skipped),
                static_cast<unsigned long long>(o.trades), o.book_orders_start, o.book_orders_end,
                hex(o.result_hash).c_str());
    for (const auto& [key, count] : o.outcomes) {
        std::printf("   %-34s %llu\n", key.c_str(), static_cast<unsigned long long>(count));
    }
    std::uint64_t migrated = 0;
    for (auto m : r.migrated) migrated += m;
    if (migrated > 0) std::printf("   samples discarded (thread changed core): %llu\n", static_cast<unsigned long long>(migrated));

    std::printf("   latency in ns, median across repeats [min-max]; + marks a value beyond 10 s\n");
    std::printf("   %-16s %9s", "operation", "count");
    for (const Column& c : kColumns) std::printf(" %20s", c.label);
    std::printf("\n");
    for (const OpStats& s : r.ops) {
        std::printf("   %-16s %9llu", s.op.c_str(), static_cast<unsigned long long>(s.count));
        for (const Spread& sp : s.columns) std::printf(" %20s", cell(sp).c_str());
        std::printf("\n");
    }
    std::printf("   throughput: %.0f calls/s [%.0f-%.0f]\n", r.throughput.median, r.throughput.min, r.throughput.max);
}

std::string json_escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (static_cast<unsigned char>(c) < 0x20) {
            out += ' ';
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string json_spread(const Spread& s) {
    std::ostringstream os;
    os.precision(10);
    os << "{\"median\": " << s.median << ", \"min\": " << s.min << ", \"max\": " << s.max;
    if (s.beyond_range) os << ", \"beyond_range\": true";
    os << "}";
    return os.str();
}

void write_json(const std::string& path, const Options& opt, const ClockReport& clock,
                const std::vector<std::string>& invalid, const std::vector<WorkloadReport>& reports) {
    std::ofstream f(path);
    if (!f) throw std::runtime_error("can't write " + path);
    auto q = [](const std::string& s) { return "\"" + json_escape(s) + "\""; };

    f << "{\n  \"valid\": " << (invalid.empty() ? "true" : "false") << ",\n  \"invalid_reasons\": [";
    for (std::size_t i = 0; i < invalid.size(); ++i) f << (i ? ", " : "") << q(invalid[i]);
    f << "],\n";
    f << "  \"build\": {\"git\": " << q(FULCRUM_GIT_DESC) << ", \"config\": " << q(FULCRUM_BUILD_CONFIG)
      << ", \"compiler\": " << q(compiler()) << ", \"stdlib\": " << q(standard_library())
      << ", \"flags\": " << q(FULCRUM_CXX_FLAGS) << ", \"ndebug\": "
#if defined(NDEBUG)
      << "true"
#else
      << "false"
#endif
      << ", \"sanitizers\": " << (FULCRUM_SANITIZERS ? "true" : "false") << "},\n";
    f << "  \"machine\": {\"os\": " << q(operating_system()) << ", \"cpu\": " << q(cpu_model())
      << ", \"logical_cores\": " << std::thread::hardware_concurrency() << ", \"pinned_core\": "
      << (opt.core ? std::to_string(*opt.core) : std::string("null")) << "},\n";
    f << "  \"timer\": {\"kind\": " << q(to_string(clock.kind)) << ", \"ns_per_tick\": " << clock.ns_per_tick
      << ", \"resolution_ns\": " << clock.resolution_ns
      << ", \"empty_region_median_ns\": " << clock.empty_region_median_ns << ", \"self_test_samples\": "
      << clock.samples << "},\n";
    f << "  \"config\": {\"events\": " << opt.events << ", \"warmup\": " << opt.warmup
      << ", \"repeats\": " << opt.repeats << ", \"seed\": " << opt.seed << "},\n";
    f << "  \"workloads\": [\n";
    for (std::size_t w = 0; w < reports.size(); ++w) {
        const WorkloadReport& r = reports[w];
        const PassOutcome& o = r.outcome;
        f << "    {\"name\": " << q(name(r.kind)) << ", \"messages\": " << r.messages << ", \"calls\": " << o.calls
          << ", \"skipped\": " << o.skipped << ", \"trades\": " << o.trades
          << ", \"resting_orders_start\": " << o.book_orders_start << ", \"resting_orders_end\": " << o.book_orders_end
          << ", \"result_hash\": " << q(hex(o.result_hash)) << ",\n     \"outcomes\": {";
        bool first = true;
        for (const auto& [key, count] : o.outcomes) {
            f << (first ? "" : ", ") << q(key) << ": " << count;
            first = false;
        }
        f << "},\n     \"migrated\": [";
        for (std::size_t i = 0; i < r.migrated.size(); ++i) f << (i ? ", " : "") << r.migrated[i];
        f << "],\n     \"throughput_calls_per_s\": " << json_spread(r.throughput) << ",\n     \"latency_ns\": {";
        for (std::size_t i = 0; i < r.ops.size(); ++i) {
            const OpStats& s = r.ops[i];
            f << (i ? ",\n       " : "\n       ") << q(s.op) << ": {\"count\": " << s.count;
            for (std::size_t c = 0; c < s.columns.size(); ++c) {
                f << ", " << q(kColumns[c].label) << ": " << json_spread(s.columns[c]);
            }
            f << "}";
        }
        f << "}}" << (w + 1 < reports.size() ? "," : "") << "\n";
    }
    f << "  ]\n}\n";
}

// --- Running --------------------------------------------------------------

Stopwatch make_stopwatch(const Options& opt) {
    const TimerKind kind = opt.timer.value_or(default_timer_kind());
    const auto calibration = std::chrono::milliseconds(opt.smoke ? 50 : 200);
    for (int attempt = 1;; ++attempt) {
        try {
            return Stopwatch::create(kind, calibration);
        } catch (const std::runtime_error& e) {
            if (attempt == 3) throw;
            std::fprintf(stderr, "warning: %s (attempt %d of 3)\n", e.what(), attempt);
        }
    }
}

[[noreturn]] void inconsistent(WorkloadKind kind, const std::string& what) {
    std::fprintf(stderr,
                 "\nerror: %s: %s. Two passes over the same input did different work, so their timings "
                 "aren't comparable.\n",
                 name(kind), what.c_str());
    std::exit(2);
}

WorkloadReport run_workload(WorkloadKind kind, const Options& opt, const Stopwatch& sw) {
    const Stream stream = make_stream(kind, opt.seed, opt.warmup, opt.events);

    std::vector<LatencyPass> passes;
    for (int r = 0; r < opt.repeats; ++r) {
        passes.push_back(run_latency_pass(stream, sw));
        if (!passes.back().outcome.same_work_as(passes.front().outcome)) {
            inconsistent(kind, "latency pass " + std::to_string(r + 1) + " differs from pass 1");
        }
    }

    std::vector<double> rates;
    for (int r = 0; r < opt.repeats; ++r) {
        const ThroughputPass t = run_throughput_pass(stream, passes.front().sent);
        const PassOutcome& ref = passes.front().outcome;
        if (t.calls != ref.calls || t.checksum != ref.checksum || t.state_hash != ref.state_hash) {
            inconsistent(kind, "throughput pass " + std::to_string(r + 1) + " differs from the latency passes");
        }
        rates.push_back(t.elapsed_ns > 0 ? static_cast<double>(t.calls) * 1e9 / t.elapsed_ns : 0.0);
    }

    WorkloadReport report;
    report.kind = kind;
    report.messages = opt.events;
    report.warmup = opt.warmup;
    report.outcome = passes.front().outcome;
    for (const auto& p : passes) report.migrated.push_back(p.migrated);
    for (std::size_t op = 0; op < kOpKinds; ++op) {
        if (passes.front().by_op[op].count() == 0) continue;
        std::vector<const LatencyHistogram*> hs;
        for (const auto& p : passes) hs.push_back(&p.by_op[op]);
        report.ops.push_back(stats_for(name(static_cast<OpKind>(op)), hs));
    }
    std::vector<const LatencyHistogram*> all;
    for (const auto& p : passes) all.push_back(&p.all);
    report.ops.push_back(stats_for("all", all));
    report.throughput = spread_of(rates);
    return report;
}

int profile(const Options& opt) {
    for (WorkloadKind kind : opt.workloads) {
        const Stream stream = make_stream(kind, opt.seed, opt.warmup, opt.events);
        const Stopwatch sw = Stopwatch::create(TimerKind::SteadyClock);
        const auto sent = run_latency_pass(stream, sw).sent; // which cancels are really sent
        double total_ns = 0;
        std::uint64_t calls = 0;
        for (int i = 0; i < opt.profile_passes; ++i) {
            const auto t = run_throughput_pass(stream, sent);
            total_ns += t.elapsed_ns;
            calls += t.calls;
        }
        std::printf("%s: %d throughput passes, %llu calls, %.1f ns per call\n", name(kind), opt.profile_passes,
                    static_cast<unsigned long long>(calls), calls ? total_ns / static_cast<double>(calls) : 0.0);
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    try {
        const Options opt = parse(argc, argv);
        const auto invalid = invalid_reasons();

        if (opt.core && !pin_current_thread(*opt.core)) {
            std::fprintf(stderr, "warning: couldn't pin to core %u; running unpinned\n", *opt.core);
        }
        if (opt.profile_passes > 0) return profile(opt);

        const Stopwatch sw = make_stopwatch(opt);
        const ClockReport clock = self_test(sw, opt.self_test_samples);

        std::printf("fulcrum_bench %s | %s | %s | %s\n", FULCRUM_GIT_DESC, FULCRUM_BUILD_CONFIG, compiler().c_str(),
                    standard_library().c_str());
        std::printf("%s | %s | %u logical cores | pinned to %s\n", operating_system().c_str(), cpu_model().c_str(),
                    std::thread::hardware_concurrency(),
                    opt.core ? ("core " + std::to_string(*opt.core)).c_str() : "no core");
        std::printf("timer: %s, %.4f ns/tick, resolution <= %llu ns, empty timed region %llu ns (median of %llu; "
                    "included in every latency below)\n",
                    to_string(clock.kind), clock.ns_per_tick, static_cast<unsigned long long>(clock.resolution_ns),
                    static_cast<unsigned long long>(clock.empty_region_median_ns),
                    static_cast<unsigned long long>(clock.samples));
        std::printf("seed %llu, %zu events after %zu warmup, %d repeats\n", static_cast<unsigned long long>(opt.seed),
                    opt.events, opt.warmup, opt.repeats);
        if (!invalid.empty()) {
            std::printf("\n*** NOT A VALID BENCHMARK BUILD: numbers below are for checking only ***\n");
            for (const auto& reason : invalid) std::printf("*** %s\n", reason.c_str());
        }

        std::vector<WorkloadReport> reports;
        for (WorkloadKind kind : opt.workloads) {
            reports.push_back(run_workload(kind, opt, sw));
            print_report(reports.back());
            std::fflush(stdout);
        }

        if (!opt.json_path.empty()) {
            write_json(opt.json_path, opt, clock, invalid, reports);
            std::printf("\nwrote %s\n", opt.json_path.c_str());
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "fulcrum_bench: %s\n", e.what());
        return 1;
    }
}
