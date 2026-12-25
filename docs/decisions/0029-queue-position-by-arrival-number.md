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
  order. `tools/check_queue` uses this as its independent second method.

## Limits

- Displayed shares only. Hidden orders are not in the feed.
- If a file starts mid-session, orders that were already resting are missing from the count.
- After a Clear event the line no longer exists, so the position must be discarded. This is not enforced yet.
- This counts the shares ahead. It does not decide when the simulated order fills.
