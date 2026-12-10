// Fails if any figure in site/data differs from the repository: the README, bench/results, the test that pins
// the replay hashes, the CI workflow and the release tag. It also fails if any value in site/data is never
// checked, so a figure can't be added to the page without a check. The page takes its figures only from these
// files. Run: npm run check-figures
import { execFileSync } from "node:child_process";
import { readFileSync, readdirSync } from "node:fs";
import { fileURLToPath } from "node:url";
import path from "node:path";

const site = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const root = path.resolve(site, "..");
const read = (p) => readFileSync(path.join(root, p), "utf8");
const readme = read("README.md");
const replayTest = read("tests/lobster_replay_test.cpp");
const ciYml = read(".github/workflows/ci.yml");

// Every leaf of every data file, and the ones a check has read. Keys named "source" (where a file's figures come
// from) and "name" (a company's or fixture's name, not a figure) are prose and exempt.
const EXEMPT = new Set(["source", "name"]);
const leaves = new Set();
const seen = new Set();
function track(value, where) {
  if (value === null || typeof value !== "object") {
    leaves.add(where);
    return value;
  }
  for (const [k, v] of Object.entries(value)) if (!EXEMPT.has(k)) track(v, `${where}.${k}`);
  return new Proxy(value, {
    get(target, key) {
      const v = target[key];
      if (typeof key !== "string") return v;
      const at = `${where}.${key}`;
      if (v === null || typeof v !== "object") {
        seen.add(at);
        return v;
      }
      if (Array.isArray(target) || !Array.isArray(v)) return wrapped(v, at);
      return wrapped(v, at);
    },
  });
}
const cache = new Map();
function wrapped(v, at) {
  if (!cache.has(at)) cache.set(at, track(v, at));
  return cache.get(at);
}
const files = readdirSync(path.join(site, "data")).filter((f) => f.endsWith(".json"));
const data = Object.fromEntries(files.map((f) => [f, wrapped(JSON.parse(readFileSync(path.join(site, "data", f), "utf8")), f)]));

const failures = [];
let checked = 0;
function expect(haystack, needle, what, where = "README.md") {
  checked++;
  if (!haystack.includes(needle)) failures.push(`${what}: ${where} has no "${needle}"`);
}
function equal(a, b, what) {
  checked++;
  if (a !== b) failures.push(`${what}: ${JSON.stringify(a)} in site/data, ${JSON.stringify(b)} in the repository`);
}
const n = (x) => x.toLocaleString("en-US");
const ns = (x) => (x < 1000 ? `${x} ns` : `${(x / 1000).toFixed(1)} µs`);

/* LOBSTER samples (README, Market data replay) */
const smp = data["samples.json"];
expect(readme, `cover ${smp.date}: five stocks`, "sample date");
for (const s of smp.samples) {
  const name = `${s.id.split("·")[0]}, ${s.levels} levels${s.hour ? ", first hour" : ""}`;
  const row = `| ${name} | ${n(s.messages)} | ${s.strictRows} | ${s.strictTop} | ${s.strictFills} | ${n(s.repairRowsDisagreeing)} | ${s.repairFills} | ${n(s.notJudged)} |`;
  expect(readme, row, `sample ${s.id}`);
}
const tickers = [...smp.open.tickers];
expect(readme, `For ${tickers.slice(0, -1).join(", ")} and ${tickers.at(-1)} the first problem comes within ${smp.open.seconds} seconds of 9:30`, "the open");

/* Latency (README, Performance; bench/results) */
const lat = data["latency.json"];
const m = lat.method;
expect(readme, `over ${n(m.messages)} seeded messages after ${n(m.warmup)} of warmup. Each figure below is the median of ${m.repeats} repeats`, "bench method");
expect(readme, `about ${m.timerNs} ns of timer overhead`, "timer overhead");
expect(readme, `MSVC, ${m.cpu} laptop`, "machine");
expect(readme, `| Workload | What it drives | Throughput | ${[...lat.percentiles].join(" | ")} |`, "percentile columns");
const pkey = (p) => p.toLowerCase();
for (const [cc, c] of Object.entries(lat.compilers)) {
  const results = JSON.parse(read(`bench/results/${c.results}`));
  equal(results.valid, true, `${c.results} valid`);
  equal(results.config.events, m.messages, `${c.results} messages`);
  equal(results.config.warmup, m.warmup, `${c.results} warmup`);
  equal(results.config.repeats, m.repeats, `${c.results} repeats`);
  equal(results.machine.cpu.includes(m.cpu), true, `${c.results} machine`);
  expect(c.label.startsWith("MSVC") ? results.build.compiler : `GCC ${results.build.compiler.replace(/^gcc /, "")}`, c.label.split(",")[0].replace(/^GCC (\d+\.\d+).*/, "GCC $1"), `${cc} compiler`, c.results);
  expect(results.machine.os, c.label.includes("WSL") ? "WSL2" : "Windows", `${cc} OS`, c.results);
  for (const r of c.rows) {
    const w = results.workloads.find((x) => x.name === r.workload);
    if (!w) {
      failures.push(`${cc} ${r.workload}: not in ${c.results}`);
      continue;
    }
    equal(r.throughput, `${(w.throughput_calls_per_s.median / 1e6).toFixed(1)}M`, `${cc} ${r.workload} throughput`);
    r.ns.forEach((x, k) => equal(ns(x), ns(w.latency_ns.all[pkey(lat.percentiles[k])].median), `${cc} ${r.workload} ${lat.percentiles[k]}`));
    if (cc === "msvc") {
      const drives = r.drives.replace("MatchingEngine", "`MatchingEngine`").replace("OrderBook", "`OrderBook`").replace("as engine", "as `engine`");
      expect(readme, `| \`${r.workload}\` | ${drives} | ${r.throughput} calls/s | ${r.ns.map(ns).join(" | ")} |`, `MSVC ${r.workload}`);
    } else {
      void r.drives;
      expect(readme, `| \`${r.workload}\` | ${r.throughput} calls/s | ${r.ns.map(ns).join(" | ")} |`, `GCC ${r.workload}`);
    }
  }
}
expect(readme, "Ubuntu under WSL2, built with GCC 15.2", "GCC label");
expect(readme, `from ${lat.fok.before.throughput} to ${lat.fok.after.throughput} calls/s, and that P50 from ${lat.fok.before.p50} to ${lat.fok.after.p50}`, "fill-or-kill optimization");
expect(readme, `takes ${lat.venueSplit.tradesP50} at P50 and ${lat.venueSplit.tradesP99} at P99`, "venue trade split");
expect(readme, `takes ${lat.venueSplit.restsP50} at P50`, "venue rest split");

/* Generated streams (README, Market data replay) */
const g = data["generated.json"];
for (const f of g.fixtures) expect(readme, `| ${n(f.messages)} | ${f.rows} | ${f.executions} | ${f.unverifiable} |`, `fixture ${f.messages}`);
const w40 = g.windowed40;
expect(readme, `Over ${w40.streams} more windowed streams`, "40 windowed streams");
expect(readme, `${n(w40.messagesEach)} messages each), every row and every judged fill agrees in all ${w40.streams}, and ${w40.fullyAgreed} agree in full`, "40 windowed streams result");
const sh = g.short480;
expect(readme, `Over ${sh.streams} shorter ones`, "480 streams");
expect(readme, `${n(sh.messagesEach)} messages each), ${n(sh.rowsAgreed)} of ${n(sh.rows)} rows agree and ${sh.fillsWrong} fills don't, in ${sh.inStreams} streams`, "480 streams result");

/* Paper run (README, Paper-trading smoke run) */
const b = data["broker.json"];
expect(readme, `${b.symbol} on ${b.date}, before the open: with the quote at ${b.bid} bid and ${b.ask} ask, it sent a 1-share buy limit at ${b.limit}`, "paper run quote");
expect(readme, `replaced the order at ${b.replacedAt}`, "paper run replace");
expect(readme, `The journal has ${b.journalEntries} entries`, "paper run journal");

/* The repository */
const repo = data["repo.json"];
expect(readme, `**${repo.tests} GoogleTest cases.**`, "test count");
expect(readme, `A ${n(repo.stressEvents)}-event, 8-account stress test`, "stress test");
expect(readme, `All ${repo.phases} phases are complete`, "phases");
expect(replayTest, `EXPECT_EQ(r.hash, ${repo.windowedHash}ULL)`, "windowed hash", "tests/lobster_replay_test.cpp");
expect(replayTest, `EXPECT_EQ(r.hash, ${repo.completeHash}ULL)`, "complete hash", "tests/lobster_replay_test.cpp");
// three CI builds: GCC with and without sanitizers, and MSVC on Windows
equal([...repo.ciBuilds].join(" / "), "GCC / GCC with ASan + UBSan / MSVC", "CI builds");
expect(ciYml, "sanitizers: [OFF, ON]", "CI sanitizer matrix", ".github/workflows/ci.yml");
expect(ciYml, "runs-on: windows-latest", "CI MSVC job", ".github/workflows/ci.yml");
let tag = "";
try {
  tag = execFileSync("git", ["tag", "--list", repo.version], { cwd: root, encoding: "utf8" }).trim();
} catch {
  tag = "";
}
equal(tag, repo.version, "release tag (git tag --list)");

/* every value checked */
for (const leaf of leaves) if (!seen.has(leaf)) failures.push(`${leaf}: in site/data but never checked`);

if (failures.length) {
  console.error(failures.join("\n"));
  console.error(`\n${failures.length} problems in ${checked} checks`);
  process.exit(1);
}
console.log(`all ${checked} checks pass; every one of the ${leaves.size} values in site/data is checked`);
