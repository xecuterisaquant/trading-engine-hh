// replay_book — drive the MapOrderBook oracle over a real DBN feed and watch the
// book move. Point it at a decompressed .dbn MBO file; it streams every event
// through book.apply(), prints a top-of-book snapshot every N events, and reports
// a running crossed/locked-book count as a correctness smoke check.
//
//   replay_book <path/to/file.dbn> [snapshot_interval]
//
// This is the first time the book is *seen*: the unit tests prove hand-built
// sequences, this proves the whole thing reconstructs a real venue's book from a
// real feed. It is NOT the differential test (that pits this oracle against the
// fast book, later) — it's the "does it even hold together on real data" gate.
//
// ASSUMPTION: the file is a single instrument (this repo's data is symbol-filtered
// to MSFT). One book, one symbol. If that assumption is wrong — multiple
// instruments interleaved into one book — bids and asks from different symbols
// collide and the crossed-book counter lights up. So the smoke check doubles as a
// check on this assumption.
//
// Prices are integer nanodollars (1e-9 USD) exactly as on the wire; we print them
// divided by 1e9 so a reader sees dollars, not a twelve-digit integer.
#include <cstdint>
#include <cstdio>
#include <exception>
#include <optional>

#include "trading_sim/dbn_reader.hpp"       // MmapDbnReader (the fast reader)
#include "trading_sim/map_order_book.hpp"   // the oracle we're driving

namespace ts = trading_sim;

// One side of the top of book, formatted "price x qty" in dollars — or a dash when
// that side is empty (early in the session one side may have no resting orders).
static void print_side(const char* label, const std::optional<ts::TopOfBook>& top) {
    if (top) {
        std::printf("%s %.4f x %u", label,
                    static_cast<double>(top->price) / 1e9, top->qty);
    } else {
        std::printf("%s   --   ", label);
    }
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <file.dbn> [snapshot_interval]\n", argv[0]);
        return 2;
    }
    // How often to print a top-of-book snapshot. Default keeps the output readable
    // over a multi-million-event day; override on the command line to zoom in.
    const std::uint64_t interval =
        (argc >= 3) ? std::strtoull(argv[2], nullptr, 10) : 500'000ULL;

    try {
        ts::MmapDbnReader reader(argv[1]);
        ts::MapOrderBook  book;
        std::printf("DBN version : %u\n", reader.version());

        std::uint64_t applied = 0;   // events pushed through apply()
        std::uint64_t crossed = 0;   // best bid strictly ABOVE best ask (should be ~never)
        std::uint64_t locked  = 0;   // best bid EQUAL to best ask (brief, legitimate)

        for (auto e = reader.next(); e.has_value(); e = reader.next()) {
            book.apply(*e);
            ++applied;

            // Correctness smoke check: after every event, is the book sane? A
            // crossed book on clean single-instrument MBO means we desynced (or the
            // file isn't single-instrument). Cheap: two O(1) top-of-book reads.
            const auto bid = book.best(ts::Side::Bid);
            const auto ask = book.best(ts::Side::Ask);
            if (bid && ask) {
                if (bid->price > ask->price)       ++crossed;
                else if (bid->price == ask->price) ++locked;
            }

            if (applied % interval == 0) {
                std::printf("@%10llu  ", static_cast<unsigned long long>(applied));
                print_side("bid", bid);
                std::printf("   |   ");
                print_side("ask", ask);
                if (bid && ask) {
                    std::printf("   spread %.4f",
                                static_cast<double>(ask->price - bid->price) / 1e9);
                }
                std::printf("\n");
            }
        }

        // Final tape: the event breakdown, the smoke-check totals, and how it ended.
        std::printf("\n--- done ---\n");
        std::printf("events applied : %llu\n",
                    static_cast<unsigned long long>(applied));
        std::printf("crossed / locked: %llu / %llu   (crossed should be ~0)\n",
                    static_cast<unsigned long long>(crossed),
                    static_cast<unsigned long long>(locked));

        // Book-level observability (ADR 0024): Cancels the book tolerated rather than
        // aborted on — an order already gone when a Cancel named it. Over a full
        // session this is 0 (every order we cancel we first saw added); it ticks only
        // on a mid-session slice where a cancelled order predates our capture window.
        // Distinct from the ingest skips below, which are about malformed *frames*,
        // not the book's order lifecycle.
        std::printf("book skips     : cancel_gone=%llu   "
                    "(pre-window cancels; tolerated, see ADR 0024)\n",
                    static_cast<unsigned long long>(book.skipped_cancel_gone()));

        const ts::IngestStats& st = reader.stats();
        std::printf("ingest stats   : records=%llu events=%llu "
                    "skip_non_mbo=%llu skip_malformed=%llu\n",
                    static_cast<unsigned long long>(st.records),
                    static_cast<unsigned long long>(st.events),
                    static_cast<unsigned long long>(st.skipped_non_mbo),
                    static_cast<unsigned long long>(st.skipped_malformed));

        std::printf("ended          : %s\n",
                    reader.failed() ? "CORRUPT (stopped on bad frame)" : "clean EOF");
        return reader.failed() ? 1 : 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "replay_book error: %s\n", ex.what());
        return 1;
    }
}
