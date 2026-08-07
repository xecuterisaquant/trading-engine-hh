# ADR 0023 — The F+C pair, and tolerate-and-count for feed-legitimate references

- **Status:** **Superseded by ADR 0024.** Kept as the historical record.
- **Date:** 2026-08-04
- **Component:** order book / oracle — `core/include/trading_sim/map_order_book.hpp`

> **Superseded.** This ADR assumed **F reduces the book** and the paired **C** is a
> redundant reference to tolerate-and-count. A later full-session diagnostic proved
> the mechanism is the other way round: **F is a tape print with no book effect, and
> C is the removal event** (reduce by size). Under the correct model the ~65k "gone"
> cancels this ADR softens are the *real removals* it was skipping, and the count
> drops to 0. See **ADR 0024** for the corrected model and the measurements. The one
> durable idea here — the soften-vs-loud axis — survives in 0024, applied correctly.
> Everything below is preserved as written on 2026-08-04.

## Context

The `MapOrderBook` oracle passed every synthetic unit test, then **aborted on an
assertion** the first time it was driven over real MSFT MBO data
(`assert(it != orders_.end())` in `cancel`, ~event 124 in the Debug run). The
synthetic tests never reproduced the failing pattern because we hand-wrote each
event; the venue does something we didn't.

A throwaway lifecycle probe (mirroring the oracle's exact `orders_` bookkeeping)
found the cause. In NASDAQ ITCH via Databento MBO, **a full execution is delivered
as an atomic F+C pair sharing one sequence number**:

- **F** reports the trade for the tape (size / price of the print), and
- **C** removes the now-empty order, carrying `flags = 0x80` (F_LAST — the
  end-of-event-group marker).

The oracle's `fill()` already erases the order record the instant its remaining
size hits zero. So on a *full*-fill F+C, the paired `C` one message later looks up
an id that `fill()` has already erased — `find()` returns `end()`, and the old
`assert` fired. This is the same "two messages, one economic event, don't
double-count" hazard as T-vs-F (ADR 0014), now appearing as F-vs-C.

Measured over one MSFT session (3,520,518 events): **64,865 unknown-cancels and
13,306 unknown-fills**, of which ~94% of the unknown-cancels are exactly this
F+C-pair shape (previous event is `F`, same id + sequence). These are not bugs in
our book — they are how a correct feed narrates an execution.

## Decision

**Soften the two "order-gone" asserts in `cancel` and `fill` to *count-and-skip*;
leave every other assert loud.**

```cpp
auto it = orders_.find(id);
if (it == orders_.end()) { ++skipped_cancel_gone_; return; }   // and ++skipped_fill_gone_ in fill()
```

The skip is **correct, not lossy**, and only for a precise reason: when the F+C is
a *full* fill, `fill()` already did `level -= size`, reaped the empty level, and
erased the record — **the liquidity is already gone from the book.** The paired `C`
carries no new information; running its normal `level -= o.qty` path would subtract
the same shares a second time (a double-decrement / unsigned underflow → phantom
liquidity). Skipping it is the only way to book the execution exactly once.

The counter ticks **only** in the full-fill case. On a *partial* fill the order
still rests (`o.qty > 0`, not erased), so the paired `C` finds it and legitimately
removes the remainder — no skip, no crash.

### The axis that decides soften-vs-loud

> Soften what a **correct feed** legitimately produces; keep loud what only **our
> own bookkeeping drift** can cause.

| Condition | Can a correct venue feed produce it? | Verdict |
|---|---|---|
| `cancel`/`fill` on a gone order | **Yes** — paired-F already removed it, or the order predates our capture window | count + skip |
| `fill` size > resting size (over-fill) | No — one aggressor sweeping N orders arrives as N separate F's | loud assert |
| level total < amount being removed (underflow) | No — the two maps have drifted | loud assert |
| duplicate live id on `add` | No — we lost a remove | loud assert |

The graduation was **data-driven**: unknown-cancel / unknown-fill were proven real
by the probe (64,865 / 13,306 occurrences); over-fill, level underflow, and
dup-add occurred **0** times, consistent with them being our-bug-only invariants.

## Consequences

**Positive**
- The oracle reconstructs a full real session end-to-end: 3,520,518 events,
  **crossed / locked = 0 / 0**, clean EOF — the smoke check the crash was hiding.
- The error taxonomy is now explicit and defensible: each assert is classified as
  feed-legitimate (tolerate) or invariant-violation (abort), not left implicit.

**Negative / cost**
- The skip counts are currently **silent**: `skipped_cancel_gone_` /
  `skipped_fill_gone_` are private with no accessors yet, so the harness cannot
  surface the ~65k / 13k skips. *Follow-up: add const accessors and print them in
  `replay_book`'s final report — "counted" is only half of tolerate-and-count until
  the count is observable.*
- Softening an assert is a one-way ratchet toward permissiveness; the axis above is
  what stops it from sliding into "swallow every surprise." Any future softening
  must justify itself against the same "would a correct feed produce this?" test.

## Alternatives considered

- **Model the F+C pair precisely** — detect the paired `C` (same id + seq, `F_LAST`
  flag) after a full-fill `F` and treat it as a guaranteed no-op. Rejected: it
  couples the book to the venue's exact framing (sequence-number pairing, the
  `0x80` flag), which is ITCH/Databento-specific and would break on another feed.
  Count-and-skip achieves the same book state while staying feed-agnostic — the
  book simply tolerates a reference to an order it no longer holds, whatever the
  reason (paired-F **or** pre-window).
- **Keep the asserts, pre-filter the stream** — drop paired `C`s before they reach
  the book. Rejected: moves feed-specific knowledge upstream into the reader and
  still can't handle pre-window references, which are a genuinely different cause
  with the same symptom.
- **Silently ignore all missing-order references (no counter).** Rejected: loses
  the observability that turns a tolerated condition into a *measured* one —
  institutional-grade means we can say how often it happened, not just that we
  survived it.

## Related

- ADR 0013 — the oracle's role as differential test reference.
- ADR 0014 — the T-vs-F "one economic event, two messages" precedent this mirrors.
- ADR 0008 — distinct-exit-code test convention (why the crash surfaced as an
  assert abort under Debug, not a silent wrong answer).
