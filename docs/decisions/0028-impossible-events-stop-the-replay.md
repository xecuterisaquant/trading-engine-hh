# ADR 0028: Impossible events stop the replay

- **Status:** Accepted
- **Date:** 2026-12-25
- **Component:** `core/include/trading_sim/map_order_book.hpp`

## Context

The reference book checked its input with `assert`, which Release builds remove. In a Release build:

- cancelling 80 shares of a 50-share order wrapped the unsigned size round to 4,294,967,266 shares
- adding the same order twice left shares that no order owned
- modifying an unknown order was undefined behaviour

A backtest would carry on and report a wrong result with no warning.

## Decision

- An event that contradicts the book throws `std::runtime_error`, naming the order. These are: cancelling more
  than rests, adding a live order again, adding without a side or without shares, and modifying to no shares.
- Each check runs before anything changes, so a rejected event leaves the book as it was.
- A cancel or modify for an order the book never saw is skipped and counted (`skipped_unknown()`).
- `assert` stays only for mistakes in our own code.

The two cases differ in what they tell us. An unknown order can be innocent: a file that starts mid-session does
not contain the orders already resting. A cancel for more shares than an order has can only mean that the data or
the book is wrong, and then nothing after it can be trusted.

## Alternatives

- **Return an error value**, as the file reader does (ADR 0002). The reader can skip one bad record safely. The
  book cannot, so every caller would have to stop anyway, and one that forgot to check would fail silently.
- **Skip and count every bad event.** The run would finish on a book already known to be wrong.
- **Treat an unknown modify as an add.** It keeps more of the book when starting mid-session, but orders that are
  never modified would still be missing. Nasdaq files contain no modify events, so there is nothing to test it on.

## Consequences

- One bad event ends the run.
- On four full sessions (MSFT, AAL, CMCSA and SOFI, 2026-05-11) the best bid and ask after every event are
  identical to before.
- Replaying the MSFT session took a median of 0.71 s, against 0.67 s before (12 runs each, warm file cache).
- Added 2026-12-28: an event that would push the total at one price level past 32 bits is rejected the same way.
  This made the MSFT replay about 12% slower (median 1.20 s against 1.07 s, 5 runs each, output included).
