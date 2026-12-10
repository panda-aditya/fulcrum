// Fails if any figure in site/data differs from the README (or, for the
// pinned hashes, the test that pins them), so the report can't drift from
// the repository. Run: npm run check-figures
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import path from "node:path";

const site = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const root = path.resolve(site, "..");
const readme = readFileSync(path.join(root, "README.md"), "utf8");
const replayTest = readFileSync(path.join(root, "tests/lobster_replay_test.cpp"), "utf8");
const data = (name) => JSON.parse(readFileSync(path.join(site, "data", name), "utf8"));

const failures = [];
let checked = 0;
function expect(haystack, needle, what, where = "README.md") {
  checked++;
  if (!haystack.includes(needle)) failures.push(`${what}: ${where} has no "${needle}"`);
}
const n = (x) => x.toLocaleString("en-US");
const ns = (x) => (x < 1000 ? `${x} ns` : `${(x / 1000).toFixed(1)} µs`);

for (const s of data("samples.json").samples) {
  const name = `${s.id.split("·")[0]}, ${s.levels} levels${s.hour ? ", first hour" : ""}`;
  const row = `| ${name} | ${n(s.messages)} | ${s.strictRows} | ${s.strictTop} | ${s.strictFills} | ${n(s.repairRowsDisagreeing)} | ${s.repairFills} | ${n(s.notJudged)} |`;
  expect(readme, row, `sample ${s.id}`);
}

const lat = data("latency.json");
for (const r of lat.compilers.msvc.rows) {
  expect(readme, `| \`${r.workload}\` | ${r.drives.replace("MatchingEngine", "`MatchingEngine`").replace("OrderBook", "`OrderBook`").replace("as engine", "as `engine`")} | ${r.throughput} calls/s | ${r.ns.map(ns).join(" | ")} |`, `MSVC ${r.workload}`);
}
for (const r of lat.compilers.gcc.rows) {
  expect(readme, `| \`${r.workload}\` | ${r.throughput} calls/s | ${r.ns.map(ns).join(" | ")} |`, `GCC ${r.workload}`);
}
expect(readme, `from ${lat.fok.before.throughput} to ${lat.fok.after.throughput} calls/s, and that P50 from ${lat.fok.before.p50} to ${lat.fok.after.p50}`, "fill-or-kill optimization");
expect(readme, `takes ${lat.venueSplit.tradesP50} at P50 and ${lat.venueSplit.tradesP99} at P99`, "venue trade split");
expect(readme, `takes ${lat.venueSplit.restsP50} at P50`, "venue rest split");
expect(readme, "about 20 ns of timer overhead", "timer overhead");

const g = data("generated.json");
for (const f of g.fixtures) expect(readme, `| ${n(f.messages)} | ${f.rows} | ${f.executions} | ${f.unverifiable} |`, `fixture ${f.messages}`);
expect(readme, `${g.windowed40.messagesEach.toLocaleString("en-US")} messages each), every row and every judged fill agrees in all ${g.windowed40.streams}, and ${g.windowed40.fullyAgreed} agree in full`, "40 windowed streams");
const sh = g.short480;
expect(readme, `Over ${sh.streams} shorter ones`, "480 streams");
expect(readme, `${n(sh.rowsAgreed)} of ${n(sh.rows)} rows agree and ${sh.fillsWrong} fills don't, in ${sh.inStreams} streams`, "480 streams result");

const b = data("broker.json");
expect(readme, `SPY on ${b.date}, before the open: with the quote at ${b.bid} bid and ${b.ask} ask, it sent a 1-share buy limit at ${b.limit}`, "paper run quote");
expect(readme, `replaced the order at ${b.replacedAt}`, "paper run replace");
expect(readme, `The journal has ${b.journalEntries} entries`, "paper run journal");

const repo = data("repo.json");
expect(readme, `**${repo.tests} GoogleTest cases.**`, "test count");
expect(replayTest, `EXPECT_EQ(r.hash, ${repo.windowedHash}ULL)`, "windowed hash", "tests/lobster_replay_test.cpp");
expect(replayTest, `EXPECT_EQ(r.hash, ${repo.completeHash}ULL)`, "complete hash", "tests/lobster_replay_test.cpp");

if (failures.length) {
  console.error(failures.join("\n"));
  console.error(`\n${failures.length} of ${checked} figures differ from the repository`);
  process.exit(1);
}
console.log(`all ${checked} figures match the repository`);
