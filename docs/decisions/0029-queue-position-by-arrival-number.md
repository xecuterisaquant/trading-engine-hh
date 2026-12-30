# ADR 0029: Queue position by arrival number

- **Status:** Accepted
- **Date:** 2026-12-26
- **Component:** `core/include/trading_sim/queue_position.hpp`, `core/include/trading_sim/map_order_book.hpp`

## Context

ADR 0017 says a simulated order joins the back of the line and tracks the shares ahead of it. It left open how.

## Decision

The book gives every order an arrival number. A simulated order remembers the number the next order would get and
starts with all the shares resting at its price ahead of it. When shares leave that price, they come off the count
if their order arrived earlier. Nothing else changes it.

`MapOrderBook::apply` returns the shares that left and whose they were, and `QueuePosition::update` takes that. The
alternative was to show each event to the position before the book saw it. Doing those two steps in the wrong order
would give a wrong count with no error.

A new position already reflects every event the book has applied. Events are numbered, and a position ignores any
from before it joined, so the event just applied cannot be counted twice.

A modify follows ADR 0014: a smaller size keeps the order's place, a larger size or a new price loses it.

## Assumption: this is how Databento's feed works

A trade against a resting order arrives as an F (fill) record and a C (cancel) record. Only C lowers the count,
because in Databento's `XNAS.ITCH` data only C takes shares off the book (ADR 0024). Counting both would subtract
the same shares twice.

This was checked on Databento's Nasdaq data only. Another provider, or another exchange, may remove shares on the
fill itself. Check this before supporting one.

## Alternatives

- **Keep each price's full line of orders and walk it.** It could also answer who is ahead, but it is more code and
  slower, and nothing needs that yet.
- **Keep a set of the orders ahead for each simulated order.** Same answer, with more memory and work per simulated
  order. `tools/check_fills` uses this as its independent second method.

## Limits

- Displayed shares only. Hidden orders are not in the feed.
- If a file starts mid-session, orders that were already resting are missing from the count.
- After a Clear event the line no longer exists, so the position must be discarded. `SimulatedOrder` closes itself.
- `tools/check_fills` keeps its own books but shares the reader and the assumption above, so it cannot catch a
  mistake in either. The four sessions it ran on contain no modify events, so only unit tests cover those.
- Being ahead does not always mean trading first. On 2026-05-11, 5.8% of SOFI fills, 5.0% of CMCSA, 4.7% of AAL and
  0.1% of MSFT went to an order while an older one at the same price did not trade at that moment. In most of
  these (all but 2 of 1,733 on SOFI) the order traded one cent away from the price it was displayed at, nearly always
  a better one. That would fit orders Nasdaq displays one cent worse than their real price, but this is not confirmed.
  The count is still right, but fill rules must not assume strict order.
- This counts the shares ahead. It does not decide when the simulated order fills.
