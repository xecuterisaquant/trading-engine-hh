# ADR 0027 — Golden-validate the map-book oracle against Databento mbp-10

- **Status:** Accepted — **validated** (100.0000% at settled book states; see Result)
- **Date:** 2026-09-01
- **Component:** order book — `core/include/trading_sim/map_order_book.hpp` (the oracle);
  tooling `tools/dump_bbo.cpp` + `tools/golden_diff.py`.

## Context

The map book reconstructs the order book from the raw MBO event stream. It is the
**oracle** the fast book will be differentially tested against (ADR 0013) — so its
correctness is load-bearing for everything downstream. Until now it was only
*self*-checked: `crossed = 0` / `locked = 0` and per-order conservation over a full
session (ADR 0024). Those are **weak** — they prove the book isn't internally
contradictory, not that it equals *the actual book the venue published*. A book that
is uniformly too thin, or off by a level, can still satisfy `crossed = 0`.

"Trust the ruler before you measure with it": before the oracle certifies the fast
book, an **independent authority** must certify the oracle. Databento publishes the
**same session** under the `mbp-10` schema — the top-10 book computed independently
from the same feed. That is the golden reference.

## Decision

Validate the oracle by comparing its **post-event top-of-book against Databento's
`mbp-10`** for the same `XNAS.ITCH` MSFT 2026-05-11 session, using their own decoder
for the golden side (no hand-rolled MBP wire struct — pure plumbing, ADR-0005-style
byte-layout risk avoided):

1. `dump_bbo` (C++) replays the MBO through the oracle and emits, per event,
   `ts_recv, sequence, side, price, size` + the oracle's post-event best bid/ask.
2. `golden_diff.py` decodes the `mbp-10` file via the `databento` package
   (`bid_px_00/ask_px_00/*_sz_00` are the reference BBO in raw nanodollars), aligns
   it to our dump, and compares.

### The three things the real data forced

- **No unique join key.** `sequence`, `ts_recv`, and `(ts_event, sequence)` all
  repeat. We align on **`(ts_recv, sequence)`**, de-duplicating each side to its
  **last** row per key (the state after the whole same-key batch — exactly what an
  mbp-10 snapshot reflects). This aligned **100%** of golden rows (0 unmatched), so
  the key is sufficient.
- **Do not match on `action`.** mbp-10's action alphabet is **A/C/T only** — it folds
  MBO Modifies and drops Fills — while ours is A/C/M/T/F/R. Matching on action would
  compare events the two feeds label differently. The other fields pin the event
  without depending on the relabeling.
- **Empty side = `INT64_MAX` price / 0 size.** Databento's UNDEF_PRICE encoding for a
  missing bid/ask; `dump_bbo` emits the identical sentinel for the oracle's `nullopt`
  so the two compare directly.

### The correctness criterion: settled (batch-final) book state

Agreement is measured at the **end of each `ts_recv` batch** (keep-last per `ts_recv`),
because that is the only well-defined shared boundary: within a single receive
timestamp the two feeds emit their intermediate BBO snapshots on **different
sub-event boundaries** (matching-engine order, and the F/C fill-removal timing of
ADR 0024, differ from raw sequence order). The question "does our book equal the
venue's book" is a question about *settled* states, not about transient orderings
inside a coalesced timestamp.

## Result

| alignment | aligned rows | exact BBO agreement |
|---|---|---|
| per `(ts_recv, sequence)` | 1,388,633 | 1,355,510 — **97.61%** |
| **per `ts_recv` (settled)** | **1,345,030** | **1,345,030 — 100.0000%** |

**Every settled book state over the full trading day matches the authoritative feed
exactly** — to the share, on both price and size, both sides. The 2.4% per-sequence
gap is **entirely intra-batch**: all mismatches fall inside multi-event same-`ts_recv`
groups (18,530 of 23,837 such groups carry a transient) and reconcile by batch end.
That is the fingerprint of a snapshot-boundary difference, **not** a reconstruction
error — a real desync (dropped/duplicated order, wrong aggregation) would persist and
show at batch-final too, and none does.

**Conclusion: the oracle is validated end-to-end (ingest + book) against an
independent authority.** It is now a trusted ruler for the differential test (0013).

## Consequences

**Positive**
- The oracle's correctness now rests on an external authority, not just internal
  invariants. `crossed = 0` was blind to a uniformly-thin book; this is not.
- Validates the **ingest path too** (framing, decode, F/C model) — a parser bug would
  surface as book disagreement.
- The tooling is reusable: any future symbol/session re-validates by re-running the
  two steps.

**Negative / cost**
- Validated on **one symbol, one session** (same caveat as ADR 0016/0025).
- The batch-final criterion cannot certify intra-batch event *ordering*. That is
  acceptable: settled state is what correctness means for a book, and the fast book
  will be diffed against this same oracle under the same criterion.
- Adds a Python-side dependency (`databento`) for the *validation* path only — not the
  core, not CI's C++ build. It decodes a local file; no network/API call.

## Alternatives considered

- **Trust the internal invariants (`crossed=0`, conservation).** Rejected as the sole
  check: structurally blind to a book that is wrong-but-consistent (ADR 0024's lesson).
- **Hand-roll an MBP-10 wire struct + C++ decoder.** Rejected: pure plumbing with real
  byte-layout risk (ADR 0005/0009), when Databento ships a correct decoder. Effort for
  nothing.
- **Match every event 1:1 / on a single key.** Rejected: no unique key exists, mbp-10
  is a strict subset of MBO events, and per-event comparison drowns in benign
  intra-batch snapshot noise. Settled-state comparison is the correct boundary.
- **Compare depth (all 10 levels), not just BBO.** Deferred: BBO is what the fast book
  exposes today and what price formation turns on; the mbp-10 depth columns are on disk
  and this harness extends to them when the book grows depth queries.

## Related

- ADR 0013 — the differential test the now-trusted oracle enables.
- ADR 0024 — F-tape / C-removal model; its fill-removal timing is why intra-batch
  snapshots differ.
- ADR 0016 — the MSFT XNAS-ITCH session validated here.
- ADR 0010 / 0025 / 0026 — the fast book this oracle will certify.

## Update 2026-12-24

`tools/golden_diff.py` now judges only rows carrying Databento's `F_LAST` flag, which marks the end of an
exchange event, instead of the last row per `ts_recv`. Mid-event rows are counted but do not affect the result.
Two sessions pass with no disagreement: MSFT 2026-05-11 (1,344,890 settled rows) and AAL 2026-05-11 (173,944).
