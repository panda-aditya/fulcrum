// Gate for the WebAssembly build. Runs in Node against site/public/wasm:
//   node site/wasm/check.mjs
// The replay checks repeat the native suite's pinned values
// (tests/lobster_replay_test.cpp), so the browser build is held to the
// same results as the native one. The generator check pins this build's
// own stream: its distributions come from the standard library, which
// differs between libc++ and the native toolchains, so it is not compared
// with native.
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import path from 'node:path';
import assert from 'node:assert/strict';

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, '../..');
const { default: createFulcrum } = await import(path.join(root, 'site/public/wasm/fulcrum.mjs').replace(/\\/g, '/').replace(/^([A-Za-z]):/, 'file:///$1:'));
const F = await createFulcrum();
const fixture = (name) => readFileSync(path.join(root, 'tests/data/lobster', name), 'utf8');

// This build's seed-42 stream: trade count and FNV-1a over every trade.
const GENERATOR_PIN = '8256:0x067b59b28c153be8';

let passed = 0;
function check(name, fn) {
  fn();
  passed++;
  console.log(`ok  ${name}`);
}

const wm = fixture('synthetic_message_5_windowed.csv');
const wb = fixture('synthetic_orderbook_5_windowed.csv');

function expectWindowed(r) {
  assert.equal(r.ok, true, r.message);
  const s = r.stats;
  assert.equal(r.hash, 0x226924e5571d68c1n);
  assert.equal(r.hashHex, '0x226924e5571d68c1');
  assert.equal(s.messages, 2191);
  assert.equal(s.rowsAgreed, s.rowsScored);
  assert.equal(s.executionsAgreed, 639);
  assert.equal(s.executionsWrong, 0);
  assert.equal(s.executionsAfterResync, 0);
  assert.equal(s.levelsResynced, 8);
  assert.equal(s.resyncAdded, 996);
  assert.equal(s.resyncTrimmed, 60);
  assert.equal(s.resyncSwapped, 288);
  assert.equal(s.resyncRestored, 93);
  assert.equal(s.fullyAgreed, true);
}

check('windowed fixture, one call: pinned hash and stats', () => expectWindowed(F.replay(wm, wb, {})));

check('windowed fixture, stepped: the same hash and stats', () => {
  const run = new F.ReplayRun();
  let p = run.init(wm, wb, {});
  assert.equal(p.ok, true, p.message);
  let steps = 0;
  while (!p.done) {
    p = run.step(97);
    assert.equal(p.ok, true, p.message);
    steps++;
  }
  assert.ok(steps > 10);
  expectWindowed(p);
  run.delete();
});

check('complete fixture: pinned hash', () => {
  const r = F.replay(fixture('synthetic_message_5.csv'), fixture('synthetic_orderbook_5.csv'), { complete: true });
  assert.equal(r.ok, true, r.message);
  assert.equal(r.hash, 0x59665b4750cc5f43n);
  assert.equal(r.stats.messages, 3000);
  assert.equal(r.stats.rowsAgreed, 2999);
  assert.equal(r.stats.executionsAgreed, 639);
  assert.equal(r.stats.executionsUnverifiable, 30);
  assert.equal(r.stats.fullyAgreed, true);
});

check('a malformed row is an error, not an abort', () => {
  const lines = wm.split('\n');
  lines[5] = '34200.1,1,not-a-number,100,1000000,1';
  const r = F.replay(lines.join('\n'), wb, {});
  assert.equal(r.ok, false);
  assert.match(r.message, /line 6/);
  // The module still works afterwards.
  expectWindowed(F.replay(wm, wb, {}));
});

check('venue: bad input is an error; limits, matching and FOK behave', () => {
  const e = new F.Engine();
  assert.equal(e.init({ referenceSeed: 10000, maxAbsPrice: 1_000_000 }).ok, true);
  const limits = { maxOrderQuantity: 1000, maxOrderNotional: 50_000_000, maxLong: 3000, maxShort: 3000,
    priceBandTicks: 50, maxOrdersPerWindow: 100, rateWindow: 1_000_000_000, maxLoss: 10_000_000 };
  assert.equal(e.registerAccount(1, limits).ok, true);
  assert.equal(e.registerAccount(2, limits).ok, true);
  assert.equal(e.registerAccount(1, limits).ok, false);
  assert.equal(e.submit({ id: 1, account: 1, side: 'buy', type: 'limit', price: 10000, quantity: 0 }, 0).ok, false);
  assert.equal(e.submit({ id: 1.5, account: 1, side: 'buy', type: 'limit', price: 10000, quantity: 10 }, 0).ok, false);
  assert.equal(e.submit({ id: 2 ** 60, account: 1, side: 'buy', type: 'limit', price: 10000, quantity: 10 }, 0).ok, false);

  let r = e.submit({ id: 1, account: 1, side: 'sell', type: 'limit', price: 10002, quantity: 400 }, 1);
  assert.equal(r.status, 'Accepted');
  assert.equal(r.resting, 400);
  r = e.submit({ id: 2, account: 1, side: 'sell', type: 'limit', price: 10003, quantity: 300 }, 2);
  r = e.submit({ id: 3, account: 2, side: 'buy', type: 'limit', price: 10003, quantity: 500 }, 3);
  assert.equal(r.status, 'Accepted');
  assert.deepEqual(r.trades.map((t) => [t.price, t.quantity]), [[10002, 400], [10003, 100]]);

  const before = e.state(10);
  r = e.submit({ id: 4, account: 2, side: 'buy', type: 'limit', price: 10003, quantity: 900, tif: 'FOK' }, 4);
  assert.equal(r.status, 'FokUnfilled');
  assert.deepEqual(e.state(10), before);

  r = e.submit({ id: 5, account: 2, side: 'buy', type: 'limit', price: 10003, quantity: 4000 }, 5);
  assert.equal(r.status, 'Rejected');
  assert.equal(r.reason, 'OrderQuantity');
  r = e.submit({ id: 6, account: 2, side: 'buy', type: 'limit', price: 9000, quantity: 10 }, 6);
  assert.equal(r.reason, 'PriceBand');

  assert.equal(e.account(2).position, 500);
  assert.equal(e.account(1).position, -500);
  assert.equal(e.kill(2, true).ok, true);
  r = e.submit({ id: 7, account: 2, side: 'buy', type: 'limit', price: 10001, quantity: 10 }, 7);
  assert.equal(r.reason, 'KillSwitch');
  assert.equal(e.cancel(2, 1, 8).status, 'Accepted');
  e.delete();
});

check('generator: this build\'s seeded stream is pinned', () => {
  const g = new F.Generator();
  assert.equal(g.init({ mid: 10000, band: 50, minQuantity: 1, maxQuantity: 100, meanInterarrival: 0.001,
    cancelProbability: 0.3, seed: 42, accounts: 3 }).ok, true);
  const e = new F.Engine();
  e.init({ referenceSeed: 10000, maxAbsPrice: 1_000_000 });
  const wide = { maxOrderQuantity: 1_000_000, maxOrderNotional: 1e12, maxLong: 1e9, maxShort: 1e9,
    priceBandTicks: 1000, maxOrdersPerWindow: 1_000_000, rateWindow: 1, maxLoss: 1e12 };
  for (const a of [1, 2, 3]) e.registerAccount(a, wide);
  let h = 0xcbf29ce484222325n;
  const fold = (v) => { h ^= BigInt(v) & 0xffffffffffffffffn; h = (h * 0x100000001b3n) & 0xffffffffffffffffn; };
  let trades = 0;
  for (let i = 0; i < 20000; i++) {
    const ev = g.next();
    assert.equal(ev.ok, true, ev.message);
    const r = ev.type === 'add'
      ? e.submit({ id: ev.id, account: ev.account, side: ev.side, type: 'limit', price: ev.price, quantity: ev.quantity }, ev.time)
      : e.cancel(ev.id, ev.account, ev.time);
    assert.equal(r.ok, true, r.message);
    for (const t of r.trades) { trades++; fold(t.seq); fold(t.buyOrder); fold(t.sellOrder); fold(t.price); fold(t.quantity); }
  }
  const s = e.state(5);
  console.log(`    seed 42, 20000 events: ${trades} trades, hash 0x${h.toString(16).padStart(16, '0')}, best ${s.bestBid}/${s.bestAsk}`);
  assert.equal(`${trades}:0x${h.toString(16).padStart(16, '0')}`, GENERATOR_PIN);
  g.delete(); e.delete();
});

check('wrong types are errors, never JavaScript exceptions', () => {
  const e = new F.Engine();
  const bad = [
    () => e.init({ referenceSeed: 10000, maxAbsPrice: 1e6, selfTradePolicy: 7 }),
    () => e.init('not an object'),
  ];
  for (const call of bad) {
    const r = call();
    assert.equal(r.ok, false);
    assert.equal(typeof r.message, 'string');
  }
  assert.equal(e.init({ referenceSeed: 10000, maxAbsPrice: 1e6 }).ok, true);
  const wide = { maxOrderQuantity: 1e6, maxOrderNotional: 1e12, maxLong: 1e6, maxShort: 1e6, priceBandTicks: 1000, maxOrdersPerWindow: 1e6, rateWindow: 1, maxLoss: 1e12 };
  assert.equal(e.registerAccount(1, wide).ok, true);
  const more = [
    () => e.submit({ id: 1, account: 1, side: 1, type: 'limit', price: 10000, quantity: 1 }, 0),
    () => e.submit({ id: 1, account: 1, side: 'buy', type: null, price: 10000, quantity: 1 }, 0),
    () => e.submit({ id: 1, account: 1, side: 'buy', type: 'limit', price: 10000, quantity: 1, tif: 3 }, 0),
    () => e.queue(1, 10000),
    () => e.kill(1, 'yes'),
    () => e.killAll(1),
    () => F.replay(1, 2, {}),
    () => new F.ReplayRun().init(null, '', {}),
  ];
  for (const call of more) {
    const r = call();
    assert.equal(r.ok, false);
  }
  const g = new F.Generator();
  assert.equal(g.init({ mid: 10000, band: 20, minQuantity: 1, maxQuantity: 400, meanInterarrival: '0.001', cancelProbability: 0.3, seed: 1, accounts: 3 }).ok, false);
  // still usable afterwards
  assert.equal(e.submit({ id: 1, account: 1, side: 'buy', type: 'limit', price: 10000, quantity: 1 }, 0).status, 'Accepted');
  g.delete(); e.delete();
});

console.log(`\n${passed} checks passed`);
