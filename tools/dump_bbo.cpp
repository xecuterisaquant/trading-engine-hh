// dump_bbo <file.dbn>
//
// Writes the reference book's best bid and ask after every event as CSV, for tools/golden_diff.py to
// compare with Databento's mbp-10 (ADR 0027). An empty side is INT64_MAX price and zero size, as in mbp-10.
#include <cstdint>
#include <cstdio>
#include <exception>
#include <optional>

#include "trading_sim/dbn_reader.hpp"       // MmapDbnReader
#include "trading_sim/map_order_book.hpp"   // the oracle we're validating

namespace ts = trading_sim;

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

        std::printf("ts_recv,sequence,side,price,size,bid_px,bid_sz,ask_px,ask_sz\n");

        for (auto e = reader.next(); e.has_value(); e = reader.next()) {
            book.apply(*e);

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
