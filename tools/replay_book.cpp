// replay_book <file.dbn> [snapshot_interval]
//
// Rebuilds the order book from a decompressed market-by-order file, printing the best bid and ask now and
// then and a summary at the end. The file must hold a single stock; mixing stocks shows up as a crossed book.
#include <cstdint>
#include <cstdio>
#include <exception>
#include <optional>

#include "trading_sim/dbn_reader.hpp"       // MmapDbnReader (the fast reader)
#include "trading_sim/map_order_book.hpp"   // the oracle we're driving

namespace ts = trading_sim;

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

        std::printf("\n--- done ---\n");
        std::printf("events applied : %llu\n",
                    static_cast<unsigned long long>(applied));
        std::printf("crossed / locked: %llu / %llu   (crossed should be ~0)\n",
                    static_cast<unsigned long long>(crossed),
                    static_cast<unsigned long long>(locked));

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
