# ADR 0024 — F is tape, C is the book-removal event (correcting ADR 0023)

- **Status:** Accepted — implemented (`MapOrderBook`, author-written core)
- **Date:** 2026-08-07
- **Component:** order book / oracle — `core/include/trading_sim/map_order_book.hpp`
- **Supersedes:** ADR 0023 (the F+C-pair "tolerate-and-count" model). Corrects the
  F/C rows of ADR 0014.

## Context

ADR 0023 got the F+C pair *half* right and the mechanism backwards. It assumed **F
reduces the book** and the paired **C is redundant** — so on a full-fill F+C, `fill()`
emptied and erased the order, the paired `C` one message later found nothing, and we
softened that "order-gone" case to *tolerate-and-count*. It reconstructed a session
without crashing (crossed/locked = 0/0), so it looked correct.

It wasn't. Two things were wrong, and a comprehensive diagnostic (`model_probe`,
`over_probe`, `zero_probe` over the full MSFT session, 3,520,518 events) proved it:

1. **The tolerate-and-count "orphans" were the real removal events.** The 64,865
   `cancel_gone` skips weren't feed-legitimate references to vanished orders — they
   were the `C`s that *should have done the book removal*, skipped because `F` had
   already (wrongly) done it.
2. **On a *partial* fill the old model was wrong in amount, not just timing.** `F`
   reduced the order, then the old size-agnostic `cancel` removed the *whole
   remainder* — deleting resting depth that should have stayed on the book.

The measurements that pin the correct model:

| Probe | Result | Meaning |
|---|---|---|
| `model_probe` | **lone_F = 0** of 71,322 F's | every fill is paired with a same-seq C — F never carries book info the C doesn't |
| `model_probe` | **over = 0**, treating C as reduce-by-size | cancel-by-size never underflows a resting order |
| `model_probe` | **gone = 0** | with F as tape, no C ever references a missing order (over a full session) |
| `model_probe` | residual **4,101 orders / 84,529 shares** at EOF | a sane end-of-day resting book; conservation holds |
| `zero_probe`  | **0** of 1,677,584 C's carry `size == 0` | every C is a real reduction quantity; no remove-all sentinel |

## Decision

**F is a tape print with no book effect (exactly like T). C is THE book-removal
event: it reduces the named order by the event's `size`, erasing the record at zero.**
A full cancel and a partial reduction are the same operation, distinguished only by
whether `size` equals the resting qty; an execution's removal is just the `C` half of
its F+C pair. The aggregate book is therefore driven by **A / C / R only**.

```cpp
case Action::Fill:   break;                      // tape only, like Trade
case Action::Cancel: cancel(e.order_id, e.size); // reduce by size, erase at zero
```

`cancel(id, size)` keeps the assert-vs-count taxonomy from ADR 0023, now applied to
the *correct* model:

- **`size > resting` (over-remove) → loud assert.** One aggressor sweeping N orders
  arrives as N separate events, each bounded by its own order, so this is only ever
  desync. Measured 0 times.
- **order not found (gone) → tolerate-and-count** (`skipped_cancel_gone_`). On a
  *full* session this is 0 — every order we cancel we first saw added. It survives
  only for the genuinely different case a *mid-session* capture creates: a cancel of
  an order that was already resting before our window opened. That is the one thing
  the ADR 0023 axis was really for; it just never actually arose in the full-file
  data, because the "orphans" it was catching were the mis-modelled removals above.

`skipped_fill_gone_` is deleted — with `F` a no-op, nothing looks an order up on a
fill, so it can never tick.

## Consequences

**Positive**
- Correct per-order conservation, not just a non-crossing book: partial fills now
  leave their remainder resting, as the venue did.
- Simpler: F joins T as a no-op; there is no pair-detection, no redundant-C special
  case. The book needs only A/C/R.
- `cancel_gone` drops from 64,865 to **0** over the full session, and the count now
  means what it says — a pre-window reference, not a mis-booked execution.

**Negative / cost**
- This overturns a previously-accepted, gated ADR. The lesson is worth more than the
  churn (see below), but it is a reminder that "it reconstructs without crashing" is
  not a correctness proof.

**The lesson — why `crossed = 0` hid a broken book.** The old model *over-removed*
liquidity (it dumped a partial order's remainder early). Over-removal makes the book
too **thin**; a thin book can never **cross** (removing from the bid can only push the
best bid down, never up into the ask). So the crossed/locked smoke check is
*structurally* blind to dropped depth — it only ever catches liquidity wrongly
*retained* or mispriced. Only per-order conservation (and, later, the differential
test against this oracle, ADR 0013) can catch liquidity wrongly *removed*. This is the
whole reason the oracle and the differential test exist.

## Alternatives considered

- **Keep ADR 0023's F-reduces model, fix only the partial-fill case** (detect the
  paired C and skip it after a full fill, but let it remove the remainder after a
  partial). Rejected: this is pair-detection coupling the book to the venue's exact
  framing (seq pairing, the F_LAST flag), *and* it's strictly more complex than the
  correct model, which needs no pairing at all. `lone_F = 0` says F carries no
  information the C doesn't, so the simplest correct choice is to let C do all the
  work and F none.
- **Keep a `size == 0 → remove-all` branch in `cancel`, defensively.** Rejected on the
  measurement: `zero_probe` found 0 such events. We don't carry a branch for a case
  this feed never produces; the differential test will flag it if another feed does.

## Related

- ADR 0023 — the superseded model; kept as the historical record of the misdiagnosis.
- ADR 0014 — its F/C action→book rows are corrected here (F = tape; C = reduce by size).
- ADR 0013 — the differential test that this correctness ultimately answers to.
- ADR 0017 — the queue-position fill model, which depends on getting removal right.
