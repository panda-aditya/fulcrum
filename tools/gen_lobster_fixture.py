#!/usr/bin/env python3
"""Generate a synthetic LOBSTER message/orderbook file pair.

The generator keeps its own price-time order book, independent of the C++
code, and writes the orderbook row after every message from it. Replaying
the messages through fulcrum must reproduce every row, so the pair tests
the replay against a second implementation, not against itself.

The data follows the LOBSTER conventions the replay relies on:
  * orders resting before the file starts are never named in a submit;
  * a visible execution (type 4) names the front order of the best level and
    never takes more than that order holds;
  * a delete removes the whole remaining order, a partial cancel less;
  * submits never cross the book (a marketable order would appear as
    executions instead).

With --windowed it then drops what LOBSTER drops: a submit, cancel,
delete or visible execution is kept only if its side had fewer than N
levels just before it, or its price was at or better than the N-th level.
That rule turns LOBSTER's own 50-level AAPL sample into its 10-level one
line for line. Rows are not touched, so the replay has to rebuild what the
dropped messages did from the rows alone.

Usage: gen_lobster_fixture.py OUT_DIR [--messages N] [--levels N] [--seed N] [--windowed]
Writes synthetic_message_<levels>[_windowed].csv and the matching orderbook file.
"""

import argparse
import os
import random

DUMMY_ASK = 9999999999
DUMMY_BID = -9999999999
TICK = 100          # $0.01 in LOBSTER units (dollars x 10000)
MID = 1_000_000     # $100.00


class Book:
    def __init__(self):
        # side -> price -> list of [order_id, size], front first
        self.levels = {1: {}, -1: {}}
        self.orders = {}  # order_id -> (side, price)

    def add(self, oid, side, price, size):
        self.levels[side].setdefault(price, []).append([oid, size])
        self.orders[oid] = (side, price)

    def _queue(self, oid):
        side, price = self.orders[oid]
        queue = self.levels[side][price]
        for entry in queue:
            if entry[0] == oid:
                return side, price, queue, entry
        raise KeyError(oid)

    def reduce(self, oid, size):
        side, price, queue, entry = self._queue(oid)
        entry[1] -= size
        assert entry[1] >= 0
        if entry[1] == 0:
            queue.remove(entry)
            del self.orders[oid]
            if not queue:
                del self.levels[side][price]

    def size_of(self, oid):
        return self._queue(oid)[3][1]

    def best(self, side):
        prices = self.levels[side]
        if not prices:
            return None
        return max(prices) if side == 1 else min(prices)

    def row(self, depth):
        cols = []
        asks = sorted(self.levels[-1])[:depth]
        bids = sorted(self.levels[1], reverse=True)[:depth]
        for i in range(depth):
            if i < len(asks):
                cols += [asks[i], sum(s for _, s in self.levels[-1][asks[i]])]
            else:
                cols += [DUMMY_ASK, 0]
            if i < len(bids):
                cols += [bids[i], sum(s for _, s in self.levels[1][bids[i]])]
            else:
                cols += [DUMMY_BID, 0]
        return ",".join(map(str, cols))


def fmt_time(ns):
    return f"{ns // 1_000_000_000}.{ns % 1_000_000_000:09d}"


def window(messages, rows, levels):
    """Keeps what a LOBSTER file of `levels` levels would hold."""
    kept_messages, kept_rows = [messages[0]], [rows[0]]
    for i in range(1, len(messages)):
        fields = messages[i].split(",")
        kind, price, side = int(fields[1]), int(fields[4]), int(fields[5])
        if kind in (1, 2, 3, 4):
            before = [int(x) for x in rows[i - 1].split(",")]
            column = 0 if side == -1 else 2  # ask or bid price within each level
            occupied = [before[4 * k + column] for k in range(levels) if before[4 * k + column + 1] > 0]
            if len(occupied) == levels:
                worst = occupied[-1]
                if (side == -1 and price > worst) or (side == 1 and price < worst):
                    continue
        kept_messages.append(messages[i])
        kept_rows.append(rows[i])
    return kept_messages, kept_rows


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("out_dir")
    parser.add_argument("--messages", type=int, default=3000)
    parser.add_argument("--levels", type=int, default=5)
    parser.add_argument("--seed", type=int, default=20121210)
    parser.add_argument("--windowed", action="store_true")
    args = parser.parse_args()

    rng = random.Random(args.seed)
    book = Book()
    next_id = 1_000_000

    # Orders from before the file: within the visible depth only, several
    # per level so that deletes and executions of them hit the middle of a
    # queue as well as the front.
    for side in (1, -1):
        for level in range(args.levels):
            price = MID - side * TICK * (level + 1)
            for _ in range(rng.randint(1, 4)):
                book.add(next_id, side, price, rng.randint(1, 20) * 10)
                next_id += 1
    pre_existing = set(book.orders)

    time_ns = 34_200 * 1_000_000_000
    messages, rows = [], []

    def emit(kind, oid, size, price, side):
        messages.append(f"{fmt_time(time_ns)},{kind},{oid},{size},{price},{side}")
        rows.append(book.row(args.levels))

    def submit():
        nonlocal next_id
        side = rng.choice((1, -1))
        best_bid, best_ask = book.best(1), book.best(-1)
        if side == 1:
            top = (best_ask - TICK) if best_ask is not None else MID
            price = top - TICK * rng.randint(0, args.levels + 2)
        else:
            bottom = (best_bid + TICK) if best_bid is not None else MID
            price = bottom + TICK * rng.randint(0, args.levels + 2)
        size = rng.randint(1, 20) * 10
        book.add(next_id, side, price, size)
        emit(1, next_id, size, price, side)
        next_id += 1

    # Message 1 is a submit, so the replay must keep its identity.
    submit()
    while len(messages) < args.messages:
        time_ns += rng.choice((0, 1, 7, 250, 1_000, 40_000))
        roll = rng.random()
        resting = sorted(book.orders)
        if roll < 0.40 or len(resting) < 4:
            submit()
        elif roll < 0.55:
            oid = rng.choice(resting)
            side, price = book.orders[oid]
            remaining = book.size_of(oid)
            if remaining > 1:
                size = rng.randint(1, remaining - 1)
                book.reduce(oid, size)
                emit(2, oid, size, price, side)
        elif roll < 0.72:
            oid = rng.choice(resting)
            side, price = book.orders[oid]
            size = book.size_of(oid)
            book.reduce(oid, size)
            emit(3, oid, size, price, side)
        elif roll < 0.95:
            side = rng.choice((1, -1))
            price = book.best(side)
            if price is None:
                continue
            oid, available = book.levels[side][price][0]
            size = rng.randint(1, available)
            book.reduce(oid, size)
            emit(4, oid, size, price, side)
        elif roll < 0.98:
            emit(5, 0, rng.randint(1, 10) * 10, MID, rng.choice((1, -1)))
        else:
            emit(7, 0, 0, rng.choice((-1, 0, 1)), -1)

    if args.windowed:
        messages, rows = window(messages, rows, args.levels)

    os.makedirs(args.out_dir, exist_ok=True)
    suffix = f"_{args.levels}" + ("_windowed" if args.windowed else "") + ".csv"
    with open(os.path.join(args.out_dir, "synthetic_message" + suffix), "w", newline="\n") as f:
        f.write("\n".join(messages) + "\n")
    with open(os.path.join(args.out_dir, "synthetic_orderbook" + suffix), "w", newline="\n") as f:
        f.write("\n".join(rows) + "\n")

    kinds = [m.split(",")[1] for m in messages]
    named_pre = sum(1 for m in messages if m.split(",")[1] in "234" and int(m.split(",")[2]) in pre_existing)
    print(f"{len(messages)} messages, {args.levels} levels; by type: "
          + ", ".join(f"{k}={kinds.count(k)}" for k in "1234567")
          + f"; events on pre-existing orders: {named_pre}")


if __name__ == "__main__":
    main()
