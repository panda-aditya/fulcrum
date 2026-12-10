// The browser check before publishing: serves the static export under /fulcrum as Pages will, opens it in a
// headless Chromium and checks that the engine loads as WebAssembly, the live book trades, an order goes
// through, a risk scenario rejects, and the replay ends on the hash the native tests pin.
//   npm run build && npm run smoke
import { chromium } from "playwright";
import { start } from "./serve.mjs";
import repo from "../data/repo.json" with { type: "json" };

const port = 4321;
const server = await start(port);
const browser = await chromium.launch();
const fail = (m) => {
  throw new Error(m);
};
try {
  const page = await browser.newPage({ viewport: { width: 1440, height: 900 } });
  const errors = [];
  page.on("pageerror", (e) => errors.push(e.message));
  page.on("console", (m) => m.type() === "error" && errors.push(m.text()));
  const wasm = page.waitForResponse((r) => r.url().endsWith("/fulcrum/wasm/fulcrum.wasm"));
  await page.goto(`http://127.0.0.1:${port}/fulcrum/`);
  const w = await wasm;
  if (w.status() !== 200) fail(`fulcrum.wasm: HTTP ${w.status()}`);
  if (!(w.headers()["content-type"] ?? "").startsWith("application/wasm")) fail(`fulcrum.wasm served as ${w.headers()["content-type"]}`);

  // the live book has traded
  await page.waitForFunction(() => /Trades\s*[\d,]*[1-9]/.test(document.querySelector("aside")?.innerText ?? ""), null, { timeout: 15000 });

  // an order through the ticket
  await page.getByRole("button", { name: "Send order" }).click();
  await page.waitForFunction(() => /Filled|rests|Nothing crossed|Rejected/.test(document.querySelector("#book [aria-live]")?.textContent ?? ""));

  // a risk scenario
  await page.locator("#risk button", { hasText: "order size" }).click();
  await page.waitForFunction(() => (document.querySelector("#risk [aria-live]")?.textContent ?? "").includes("Rejected: OrderQuantity"));

  // the replay ends on the pinned hash
  await page.locator("#replay button", { hasText: "Run the replay" }).click();
  await page.waitForFunction(() => /the same|different|Error/.test(document.querySelector("#replay")?.textContent ?? ""), null, { timeout: 30000 });
  const text = await page.locator("#replay").innerText();
  if (!text.includes(`Result hash ${repo.windowedHash}`) || !text.includes("✓ the same")) fail(`replay did not end on ${repo.windowedHash}`);

  if (errors.length) fail(`errors on the page:\n${errors.join("\n")}`);
  console.log(`smoke: wasm served as application/wasm, live book trading, ticket and risk answering, replay ended on ${repo.windowedHash}`);
} finally {
  await browser.close();
  server.close();
}
