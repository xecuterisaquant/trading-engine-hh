// replay_dbn <file.dbn>
//
// Reads a decompressed .dbn file and prints its version, first event, counts, and how it ended.
#include <cstdint>
#include <cstdio>
#include <exception>

#include "trading_sim/dbn_reader.hpp"

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <file.dbn>\n", argv[0]);
        return 2;
    }

    try {
        trading_sim::DbnReader reader(argv[1]);
        std::printf("DBN version : %u\n", reader.version());

        std::size_t count = 0;
        for (auto e = reader.next(); e.has_value(); e = reader.next()) {
            if (count == 0) {  // report the first decoded event verbatim
                std::printf(
                    "first event : action=%c side=%c order_id=%llu price=%lld "
                    "size=%u seq=%u ts_event=%llu\n",
                    static_cast<char>(e->action), static_cast<char>(e->side),
                    static_cast<unsigned long long>(e->order_id),
                    static_cast<long long>(e->price), e->size, e->sequence,
                    static_cast<unsigned long long>(e->ts_event));
            }
            ++count;
        }

        std::printf("total events: %zu\n", count);

        const trading_sim::IngestStats& st = reader.stats();
        std::printf("stats        : records=%llu events=%llu "
                    "skip_non_mbo=%llu skip_malformed=%llu\n",
                    static_cast<unsigned long long>(st.records),
                    static_cast<unsigned long long>(st.events),
                    static_cast<unsigned long long>(st.skipped_non_mbo),
                    static_cast<unsigned long long>(st.skipped_malformed));
        std::printf("ended        : %s\n",
                    reader.failed() ? "CORRUPT (stopped on bad frame)"
                                    : "clean EOF");
        return reader.failed() ? 1 : 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "replay_dbn error: %s\n", ex.what());
        return 1;
    }
}
