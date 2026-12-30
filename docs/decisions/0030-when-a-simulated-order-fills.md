# ADR 0030: When a simulated order fills

- **Status:** Accepted
- **Date:** 2026-12-30
- **Component:** `core/include/trading_sim/simulated_order.hpp`

## Context

ADR 0017 says a simulated order fills only after the shares ahead of it are gone. It left the exact rules open.

## Decision

A simulated order fills only when nobody is ahead of it, at its own price, for at most the shares in the event. It can
fill in parts. For a bid (an ask is the mirror image), three real events fill it:

1. **A bid behind us at our price trades.** Those shares would have reached us first.
2. **A bid at a lower price trades.** A seller has to take the best bid first.
3. **A new ask comes to rest at our price or lower.** It could rest only because our bid was not really there.

Every fill says which rule caused it, because the third is less certain than the others. A post-only seller would
have moved or cancelled instead of trading with us, and the feed does not say which orders are post-only.

The real events are not changed. The shares we take also trade in the real data, and nobody reacts to us.

## Why fill only when nobody is ahead

Real trades sometimes skip older orders at the same price (ADR 0029), so a trade behind us does not prove that we
would have traded.

## Alternatives

- **Fill only when the price trades through ours.** This is hard to fool, but price-level data is enough for it, so it
  throws away the queue position.
- **Remove the shares we take from the real book.** Every later event would then describe a market that no longer
  matches our book, and we would be guessing at how others react.

## Consequences

- The larger our order is next to real volume, the less the result can be trusted. Reports must show that ratio.
- ADR 0017 calls its result a floor. That is no longer true: rule 3 and unlimited order size can overstate fills.

## What rule 3 changes

Measured on 2026-05-11. Every 2,000 events, 1,000 shares joined the best bid and ask, and 100 shares joined one cent
behind each. The table counts orders that filled completely, with rule 3 and without it.

| Stock | Within 2,000 events | Of | Within 50,000 events | Of |
|---|---|---|---|---|
| AAL | 272 / 254 | 584 | 431 / 429 | 488 |
| CMCSA | 469 / 432 | 808 | 641 / 635 | 712 |
| SOFI | 800 / 742 | 1,496 | 1,272 / 1,263 | 1,400 |
| MSFT | 2,919 / 1,868 | 7,036 | 5,968 / 5,750 | 6,940 |

With enough time, almost the same orders fill either way. Over a short time rule 3 matters, and on MSFT it matters a
lot: 56% more orders filled. Results that depend on fast fills must be shown with and without it.

## Limits

- **Trades against hidden orders are not used.** The feed gives them no side. One at a worse price than ours would
  still have reached us first, so leaving them out misses some fills, mostly on MSFT.
- **Orders do not know about each other.** Two simulated orders can each take the same real shares.
- **A seller who cancels and adds the same order again fills us again** under rule 3.
- **Auctions are not modelled.** Their fills carry one price for every order, so the reason given can be wrong.
- **A real order that moves to our price with a modify event does not trigger rule 3.** The Nasdaq files checked have
  no modify events.
- **No latency yet.** The order joins the line as soon as it is created.
- **After a Clear event** the order closes with its remaining shares unfilled.
