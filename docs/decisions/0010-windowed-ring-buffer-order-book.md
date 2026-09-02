# ADR 0010 — Windowed ring-buffer order book (tick-indexed) + slide mechanics

- **Status:** Accepted — **implemented** (author-written core); **amended 2026-09-01**
  (the slot formula below is superseded — see *Amendment* under Decision).
- **Date:** 2026-06-27 · **amended:** 2026-09-01
- **Component:** order book — `core/include/trading_sim/book.hpp`, `RingSide<Side>`
  (`N = 128`; the design's `WIDTH` is the code's `N`)

## Context

The book maintains every resting order, organised so the hot operations are
fast: read **best bid/ask** (top of book), **insert** at a price level,
**cancel**, and **walk levels outward** for matching. The price representation
is integer ticks (see ADR 0005).

The structure choice turns on one observation about real single-name data:

- the price **level drifts** a lot over a session (MSFT can roam a \$15–20 band
  ≈ 1,500–2,000 penny-ticks), but
- the book **depth is bounded** — essentially all resting liquidity sits within a
  few hundred ticks of the touch at any instant.

So the thing that drifts (absolute level) and the thing that is bounded (depth)
are different numbers. The data structure should be sized to the bounded one.

## Decision

A **per-side windowed ring buffer**: a fixed-width array of price levels covering
`[base, base + WIDTH)` ticks around the current touch, indexed by

```
slot = (tick − base) & (WIDTH − 1)      // ← SUPERSEDED, see Amendment below
```

`WIDTH` is a power of two so the modulo is a single-cycle bitmask rather than a
~20-cycle division on the hot path. As the market moves and the touch nears an
edge, **slide** the window by advancing `base` and reusing the slots that scroll
off the far side — circular reuse is what makes it a ring rather than a `vector`
we shift.

### Amendment (2026-09-01) — base-free absolute addressing

The formula above ties a slot to the *relative* position `tick − base`. As built,
the slot depends on the **tick alone**:

```
slot = tick & (N − 1)      // N = WIDTH; base does NOT enter the address
```

`base_` is kept only as a **liveness range-check** — `in_window(t) ≡ base_ ≤ t <
base_ + N` — never as part of the address. Both formulas give O(1) masked indexing;
the difference is what a **slide** costs:

- **Relative (`(tick − base) & MASK`):** advancing `base` by `k` changes the slot of
  *every live order*, so a slide would have to **re-index (move) all of them** — an
  **O(N) memmove per slide**. That silently contradicts this ADR's own "O(levels
  vacated)" claim; the two are incompatible.
- **Base-free (`tick & MASK`):** advancing `base` changes **no** order's slot — each
  physical slot is permanently time-shared by ticks exactly `N` apart. A slide
  therefore **relocates nothing**: it only advances `base_` and clears the `k` slots
  that leave the window. Cost is genuinely **O(vacated)**, as invariant 2 assumes.

So base-free addressing is not a detail — it is *what makes the slide cheap*, and it
is why invariant 2 (clear-on-slide) is the ghost-order guard: because a slot is reused
by a tick `N` away, the next tick to occupy a vacated slot inherits stale qty unless
the slide zeroed it. **The one cost moved elsewhere:** because slot-order no longer
equals tick-order once `base_ ≠ 0`, `best()` must rotate the occupancy summary into
offset-space (`tick − base_`) before its bit-scan — a per-*read* O(1) rotate rather
than a per-*slide* O(N) move. Trading a cost on the frequent path (slide) for one on
the read is the right side of the deal. The re-anchor *policy* (where to place `base_`
on a slide) is calibrated separately in **ADR 0026** (center the touch).

**Invariants (each guards against *silent* corruption — no crash, just wrong
fills):**

1. **Range-check before the mask.** Verify `base ≤ tick < base + WIDTH` *before*
   computing `slot`. The mask alone is not a bounds check — it wraps. A tick
   `WIDTH + 5` above `base` masks to slot `5`, the physical home of `base + 5`, a
   different legitimate price → **aliasing**: one order's data stomps another
   level's slot.
2. **Clear-on-slide.** When `base` advances by `k`, the `k` slots that leave the
   window must be cleared. The ring **reuses** physical storage, so an uncleared
   slot is read later as a **ghost order** from a scrolled-off price.
3. **Gap > WIDTH → full reset.** A move (halt/gap) larger than `WIDTH` cannot be
   represented relative to any single `base` (old resting book and new price
   cannot coexist in one window) → clear everything and rebuild. Direction is
   irrelevant; only magnitude relative to `WIDTH` matters.

Slide cost is **O(levels vacated)**, not O(WIDTH): only the slots that actually
leave the window are touched.

**Tick mapping.** Prices are stored as integer nanodollars (ADR 0005) and
converted to a dense integer tick for indexing under a **constant-penny tick**
assumption (valid for large-cap equities; ADR 0016). Sub-tick trade prints (T/F)
never index the price array — they are handled outside it (ADR 0005).

## Consequences

**Positive**
- **O(1), cache-contiguous** level access; matching walks a contiguous array, not
  a pointer chase.
- **Bounded memory** — sized to depth, not to the full price range.
- **No per-operation heap allocation** on the hot path.

**Negative / cost**
- Windowing machinery (slide + the three invariants) is where the subtle bugs
  live; mitigated by the differential-test oracle (ADR 0013).
- Assumes liquidity never spreads wider than `WIDTH`; halts/large gaps pay a
  reset.
- Assumes a constant per-instrument tick (fine for the large-cap dev slice).

## Alternatives considered

- **`std::map<price, level>`.** Rejected for the hot path: pointer-chasing across
  scattered cache lines, O(log n) per op, a heap allocation per node. Its only
  win — free handling of drift and sparsity — is one this design does not need.
  (Kept, deliberately, as the *test oracle* — ADR 0013.)
- **One giant flat array over the full price range.** Rejected: O(1) but most
  slots are empty almost always (liquidity hugs the touch), wasting memory/cache,
  and a price outside the fixed range corrupts or crashes.
- **`memmove`-based sliding array.** Rejected: shifts every element on each move —
  O(WIDTH) per tick of drift vs the ring's O(levels vacated).

## Related

- ADR 0005 — integer nanodollars / where tick quantization happens.
- ADR 0006 — the cache-conscious layout philosophy.
- ADR 0011 — one ring per side (not a combined array).
- ADR 0012 — the intrusive FIFO list living inside each level.
- ADR 0013 — the map oracle that validates this structure.
- ADR 0025 — the measured window size (`N = 128`).
- ADR 0026 — the slide re-anchor policy (center the touch) that chooses `base_`.
