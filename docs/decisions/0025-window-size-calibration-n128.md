# ADR 0025 — Sizing the ring-buffer window (N = 128) from measured data

- **Status:** Accepted — calibration (feeds the fast book, ADR 0010–0012, not yet built)
- **Date:** 2026-08-07
- **Component:** order book / fast book — `examples/calibrate_window.cpp` (the
  instrument); the windowed ring buffer it sizes (ADR 0010).

## Context

The fast book (ADR 0010–0012) is a flat array of **N** contiguous price levels per
side — O(1), cache-friendly, power-of-two N so indexing is a mask (`i & (N-1)`) — with
a `std::map` overflow for orders that land outside that window. **N is the whole
design decision**, and it is a *measured* number, not a guess. Too small and the ring
overflows into the map constantly (losing the O(1) win); too large and it wastes cache
on levels that are never touched.

We built `calibrate_window` — a measurement instrument that drives the already-gated
`MapOrderBook` oracle over a real session (MSFT, XNAS-ITCH, 2026-05-11, 3,520,518
events; ADR 0016) — to measure the two forces that physically set N, separately.

A first cut asked "what N covers X% of *all* order events?" and got nonsense, because
order traffic is **bimodal**: a near-touch population (the hot path) and a huge
far-field population — orders parked from $0.0001 to $199,588 (stubs, deep pegs,
way-off limits) that arrive, rest, and cancel entirely outside any sane window. Sizing
N to *all* events is the wrong question; those far orders belong in the overflow map
**by design**.

## Decision

**N = 128 price levels (ticks) per side** — a $1.28 window at MSFT's 1-cent tick.

The number is `near-touch depth + slide headroom`, each read off its own measured
curve, then rounded up to a power of two with margin.

### (1) Near-touch depth — how deep the ring must reach

Depth-from-touch of each order-lifecycle event, measured against the oracle's `best()`
just before the event (3,413,293 measurable events):

| depth ≤ N ticks | events within (cumulative) |
|---|---|
| 4   | 30.9% |
| 16  | 47.6% |
| 32  | 51.3% |
| 64  | 52.3% |
| 128 | 52.6% |
| 256 | 52.9% |
| far field (≥ 1024 = $10.24) | **35.3%** |

The near-touch mode **saturates by ~32 ticks**: from 32 → 256 the curve is nearly flat
(51.3% → 52.9%), a clean valley separating the near band from the far field. So ~32
ticks holds essentially the entire near-touch population; everything past it is
far-field churn headed for the overflow map. (That ~47% of *order events* land beyond
128 ticks is fine: they are deep-order adds/cancels that never touch the top of book,
so they never sit on the latency-critical path — the ring exists for the near band
where price formation and matching actually happen.)

### (2) Slide headroom — how far the window re-bases in one step

When `best()` moves, how many ticks does it jump between consecutive events (186,591
touch moves)?

| jump ≤ J ticks | moves within |
|---|---|
| 1  | 59.8% |
| 4  | 93.5% |
| 8  | 97.6% |
| 16 | 99.4% |
| 32 | 99.88% |
| 64 | 99.99% |
| max | 700 ($7.00) |

Touch moves are overwhelmingly tiny — 93.5% are ≤ 4 ticks, and **32 ticks covers
99.88%** of single-step moves. So ~32 ticks of headroom lets the window slide to follow
the touch on essentially every event without the vacated edge ever holding liquidity.

### Why 128 and not 64

`~32 (depth) + ~32 (headroom) ≈ 64` is the tight fit; both 64 and 128 are valid
power-of-two mask sizes. We take **128** for a full 2× margin over the measured near
band at negligible cost — 128 levels × 8 bytes × 2 sides is a few KB, still
cache-resident — and it lifts single-step jump coverage from 99.88% (at 32) to 99.998%
(at 128). Cheap insurance against a fatter day than this one sample.

### The tail that N deliberately does *not* cover

The max touch-jump seen was **700 ticks ($7.00)** — far past N. A jump that large
cannot be absorbed by sliding; it needs a **full re-anchor**: rebuild the window's
origin around the new touch, pulling any now-in-range orders back from the overflow
map. That branch is a required part of the fast book (to be built), not an edge case
to ignore. Likewise the far field (max depth $199,588) never enters the ring at all —
it lives in the overflow map for its whole life, by design.

## Consequences

**Positive**
- N is defensible from data, per force, with the bimodal structure made explicit — not
  a round number picked by feel.
- The near/far valley (flat from 32→256 ticks) is direct evidence that a *windowed*
  ring + overflow map is the right structure: there genuinely are two populations.

**Negative / cost**
- N = 128 is calibrated to **one symbol, one session**. Another instrument (different
  tick, different depth profile) must be re-calibrated; N is a per-asset constant, and
  `calibrate_window` is the tool to re-derive it. A tick error would corrupt the depth
  math silently (ADR 0005), so the instrument takes the tick as an explicit argument.
- The full re-anchor branch adds complexity the naive "always slide" design lacked —
  but the 700-tick jump proves it is not optional.

## Alternatives considered

- **Size N to cover X% of all order events.** Rejected: the bimodal traffic makes this
  meaningless — you'd chase the 35% far field and size N into the thousands, defeating
  the ring. The near-touch mode is the only population the ring should hold.
- **A single flat array spanning the whole observed range ($0.0001–$199,588).** ~20M
  levels per side; absurd cache footprint for levels touched a handful of times.
  Rejected — this is exactly what the overflow map is for.
- **Grow N until the overflow map is never used.** Rejected: the far field is
  unbounded in practice (a $199k stub); no finite ring eliminates overflow, and chasing
  it trades the common-case cache win for a rare-case branch we need anyway.

## Related

- ADR 0010 — the windowed ring buffer this sizes.
- ADR 0011 / 0012 — one ring per side; the intrusive FIFO + id map inside each level.
- ADR 0013 — the differential test that will validate the fast book against the oracle.
- ADR 0016 — the MSFT XNAS-ITCH data slice these numbers come from.
- ADR 0005 — integer-nanodollar prices and why the tick must be exact.
