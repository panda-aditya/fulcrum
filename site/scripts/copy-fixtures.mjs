// Copies the repository's LOBSTER-format test fixtures (generated, not LOBSTER data) into public/fixtures, so
// the page can replay them. The tests' copy in tests/data/lobster stays the only one in git.
import { copyFileSync, mkdirSync } from "node:fs";
import { fileURLToPath } from "node:url";
import path from "node:path";

const site = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const from = path.resolve(site, "../tests/data/lobster");
const to = path.join(site, "public/fixtures");
mkdirSync(to, { recursive: true });
for (const f of ["synthetic_message_5_windowed.csv", "synthetic_orderbook_5_windowed.csv", "synthetic_message_5.csv", "synthetic_orderbook_5.csv"]) {
  copyFileSync(path.join(from, f), path.join(to, f));
}
console.log(`fixtures copied to ${path.relative(site, to)}`);
