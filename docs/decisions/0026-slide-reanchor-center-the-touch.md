# ADR 0026 — Slide re-anchor policy: center the touch

- **Status:** Accepted — calibrated (implemented in the fast book, `slide()`)
- **Date:** 2026-09-01
- **Component:** order book / fast book — `RingSide<Side>::slide` in
  `core/include/trading_sim/book.hpp`; calibrated by `examples/calibrate_slide.cpp`.

## Context

The fast book's window is **N = 128** contiguous ticks per side (ADR 0025), addressed
base-free (`slot = tick & (N-1)`, ADR 0010). When the touch moves far enough that an
order falls outside `[base_, base_+N)`, the window must **re-anchor** — pick a new
`base_` and clear the ticks that scroll off (O(vacated); ADR 0010).

`base_` fixes where the live touch sits *inside* the window. That leaves a free
parameter: **how much headroom to leave on each side of the touch.** Anchor the touch
near the top of the window and there's room below it but little above; near the bottom,
the reverse. The choice directly sets how often the *next* touch move spills out of the
window and forces another slide. Slides aren't free (they clear vacated slots and,
rarely, trigger a full reset), so minimizing slide frequency is the goal — and it is a
*measurable* question, not a matter of taste.

## Decision

**On a re-anchor, center the touch in the window — the same rule on both sides:**

```
new_base = touch − (N/2 − 1)      // = touch − 63 for N = 128
```

The touch lands at offset `N/2 − 1` (63), leaving 63 ticks of headroom below and 64
above — symmetric to within the one-tick parity of an even N.

### Why centered, from data

`calibrate_slide.cpp` drives the gated `MapOrderBook` oracle over the MSFT XNAS-ITCH
2026-05-11 session (3,520,518 events; ADR 0016) and, for a swept re-anchor headroom
`H` (the offset the touch is placed at), counts how many slides the resulting policy
would incur. The slide count as a function of `H` is a **clean U-curve, minimized at
the center**:

| anchor headroom `H` | slides / session (per side, approx.) |
|---|---|
| 8 / 120 (near an edge) | 604–679 |
| 32 / 96 | ~300 |
| **64 (center)** | **~204** |

Centering roughly **thirds** the slide rate versus anchoring near an edge.

### Why one symmetric rule, not bid/ask-specific

The intuitive guess is that a bid book should leave more room *below* the touch (price
tends to fall away from it) and an ask more room above — a directional headroom bet. The
data kills that: at the $1.28 window scale the touch series is **oscillatory, not
trending**, so there is no persistent direction to lean into. The bid and ask U-curves
both bottom at the center, and the asymmetric policies measured *worse*. So the policy
collapses to a single symmetric `touch − 63` for both sides — simpler and better.

### Supporting facts from the same run

- **Slides are rare — ~1 per 17,000 events.** This is the empirical justification for
  the windowed design itself: the O(vacated) slide is off the hot path the overwhelming
  majority of the time.
- **The full-reset branch is real.** Gap-≥-N re-anchors (the ~688-tick outlier jumps,
  cf. the 700-tick max in ADR 0025) fire **3–6× per session**, so `slide()`'s disjoint
  `level_ = {}; occ_ = {}` branch is exercised by real data, not defensive theatre.
- **Headroom vs depth.** Center headroom (63) is ≥ 2× the ~32-tick near-touch depth
  (ADR 0025), so a centered window comfortably holds the near band around the touch.

## Consequences

**Positive**
- Minimizes slide frequency (~204 vs 604–679/session) — the re-anchor cost is paid as
  rarely as the data allows.
- One rule for both sides: less code, one thing to defend, no fragile directional bet.
- `slide()` stays a pure mechanism — it takes a target `base_`; this policy (the
  `touch − 63` computation) lives at the *caller* (the add that detects the out-of-window
  order), keeping mechanism and policy separable and independently testable.

**Negative / cost**
- Calibrated to **one symbol, one session** (same caveat as ADR 0025). A trending
  instrument, or one at a different scale, could reward asymmetric headroom; `H` must be
  re-swept per asset. `calibrate_slide` is the tool.
- Centering wastes ~half the window "behind" the touch on the rare directional run. That
  is the deliberate price of not betting on a direction the data doesn't support.

## Alternatives considered

- **Anchor the touch near an edge (leave one big headroom).** Rejected by measurement:
  604–679 slides/session vs ~204 centered — 3× worse. Only makes sense under a strong,
  persistent trend, which this data does not show.
- **Bid/ask-asymmetric headroom (directional bet).** Rejected: the touch is oscillatory
  at this scale; asymmetric policies measured worse and both curves bottom at center.
- **Slide by a fixed nudge (e.g. just enough to admit the new tick).** Rejected: it
  re-anchors with almost no headroom in the direction of travel, so the very next move
  spills out again — it maximizes slide frequency, the opposite of the goal.

## Related

- ADR 0010 — base-free windowed ring buffer; the O(vacated) slide this policy anchors.
- ADR 0025 — window size N = 128 and the near-touch depth / jump curves this builds on.
- ADR 0011 — one ring per side (why the policy is applied per side).
- ADR 0016 — the MSFT XNAS-ITCH session these numbers come from.
