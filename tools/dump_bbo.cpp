// dump_bbo — emit the oracle's top-of-book after every MBO event, as CSV, so an
// external "golden" reference can be diffed against it (see tools/golden_diff.py
// and ADR 0027). This is the VALIDATION plumbing for the map book: replay_book
// proves the book merely holds together (crossed==0); this lets us prove its
// best bid/ask matches Databento's own authoritative mbp-10 depth feed for the
// same session, event for event. "Trust the ruler before you measure with it" —
// only once the oracle is proven can it serve as the reference the fast book is
// differentially tested against (ADR 0013).
//
//   dump_bbo <path/to/file.dbn>            (CSV to stdout; redirect to a file)
//
// One line per event (not per snapshot like replay_book): the diff aligns each
// golden mbp-10 row to our post-event state, and mbp-10 is a SUBSET of the MBO
// events (it only emits when the top-10 changes), so we must offer every event
// and let the diff pick the ones it can match.
//
// EMPTY-SIDE SENTINEL: when a side has no resting liquidity our oracle returns
// nullopt; we print INT64_MAX / 0 for it, which is exactly how Databento encodes
// "no bid/ask" in mbp-10 (UNDEF_PRICE). Emitting the same sentinel means the diff
// compares like with like instead of special-casing emptiness on one side only.
//
// The match key is deliberately (ts_recv, sequence, side, price, size) — NOT
// action: Databento's mbp-10 rewrites MBO Modifies and drops Fills, so its action
// alphabet (A/C/T only) does not match ours (A/C/M/T/F/R). Matching on action
// would compare events the two feeds label differently; the other five fields
// identify the same underlying event without depending on that relabeling.
#include <cstdint>
#include <cstdio>
#include <exception>
#include <optional>

#include "trading_sim/dbn_reader.hpp"       // MmapDbnReader
#include "trading_sim/map_order_book.hpp"   // the oracle we're validating

namespace ts = trading_sim;

// Print one side of top-of-book as "price,qty", or the empty-side sentinel
// (INT64_MAX,0) matching Databento's UNDEF_PRICE encoding. Trailing comma-free:
// caller places separators.
static void put_side(const std::optional<ts::TopOfBook>& top) {
    if (top) {
        std::printf("%lld,%u",
                    static_cast<long long>(top->price), top->qty);
    } else {
        std::printf("%lld,0", static_cast<long long>(INT64_MAX));
    }
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <file.dbn>   (CSV to stdout)\n", argv[0]);
        return 2;
    }
    try {
        ts::MmapDbnReader reader(argv[1]);
        ts::MapOrderBook  book;

        // Header: the five match-key columns, then our reconstructed BBO.
        std::printf("ts_recv,sequence,side,price,size,bid_px,bid_sz,ask_px,ask_sz\n");

        for (auto e = reader.next(); e.has_value(); e = reader.next()) {
            book.apply(*e);

            // Post-event top-of-book — the state a golden mbp-10 row for this same
            // event should agree with.
            const auto bid = book.best(ts::Side::Bid);
            const auto ask = book.best(ts::Side::Ask);

            std::printf("%llu,%u,%c,%lld,%u,",
                        static_cast<unsigned long long>(e->ts_recv),
                        e->sequence,
                        static_cast<char>(e->side),
                        static_cast<long long>(e->price),
                        e->size);
            put_side(bid);
            std::printf(",");
            put_side(ask);
            std::printf("\n");
        }

        if (reader.failed()) {
            std::fprintf(stderr, "dump_bbo: stopped on a corrupt frame\n");
            return 1;
        }
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "dump_bbo error: %s\n", ex.what());
        return 1;
    }
}
