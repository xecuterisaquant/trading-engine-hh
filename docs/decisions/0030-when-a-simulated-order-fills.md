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

Measured on 2026-05-11 with orders of 100 and 1,000 shares joining at or one cent behind the best price, each followed
for 50,000 events. Rule 3 supplied 25% of the filled shares on AAL, 35% on CMCSA, 37% on SOFI and 54% on MSFT. Without
it, almost the same orders still filled completely in that time: AAL 429 against 431, CMCSA 635 against 641, SOFI 1,263
against 1,272, MSFT 5,750 against 5,968. So over this window it mostly decides when an order fills, not whether.

## Limits

- Trades against hidden orders are not used. They have no side in the feed, and most happen between the best bid and ask.
- A real order that moves to our price with a modify event does not trigger rule 3. The Nasdaq files checked have none.
- No latency yet: the order joins the line as soon as it is created.
- After a Clear event the order closes with its remaining shares unfilled.
