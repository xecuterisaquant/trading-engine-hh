// diff_book <file.dbn> [max_reported]
//
// Feeds the same events to the reference book and the experimental fast book and compares the best bid and
// ask after every one (ADR 0013). Exits non-zero on any difference. The fast book currently fails an
// assertion early in a real session; see the known gap in book.hpp.
#include <cstdint>
#include <cstdio>
#include <cstdlib>   // std::_Exit
#include <csignal>   // SIGABRT handler — catch the fast book's assert() abort
#include <exception>
#include <optional>

#include "trading_sim/dbn_reader.hpp"       // MmapDbnReader
#include "trading_sim/map_order_book.hpp"   // the oracle (golden-validated, ADR 0027)
#include "trading_sim/book.hpp"             // the fast book under test  <-- ts::Book

namespace ts = trading_sim;

// While the fast book still aborts, remember the event being applied so the abort handler can print it.
// Remove this once the comparison runs to the end.
namespace {
struct Culprit {
    bool          have    = false;
    std::uint64_t index   = 0;
    char          action  = '?';
    char          side    = '?';
    ts::Price     price   = 0;
    ts::Qty       size    = 0;
    ts::Tick      tick    = 0;
    bool          ob_have = false; ts::Price ob_px = 0; ts::Qty ob_sz = 0;
    bool          oa_have = false; ts::Price oa_px = 0; ts::Qty oa_sz = 0;
};
Culprit g_culprit;

extern "C" void on_abort(int) {
    const Culprit& c = g_culprit;
    if (!c.have) std::_Exit(134);
    std::fprintf(stderr,
        "\n=== ABORT on event #%llu ===\n"
        "  event : %c side=%c px=%.4f sz=%u  -> tick=%lld\n"
        "  oracle: bid ", static_cast<unsigned long long>(c.index),
        c.action, c.side, static_cast<double>(c.price) / 1e9, c.size,
        static_cast<long long>(c.tick));
    if (c.ob_have) std::fprintf(stderr, "%.4f x %u", static_cast<double>(c.ob_px)/1e9, c.ob_sz);
    else           std::fprintf(stderr, "  --  ");
    std::fprintf(stderr, " | ask ");
    if (c.oa_have) std::fprintf(stderr, "%.4f x %u", static_cast<double>(c.oa_px)/1e9, c.oa_sz);
    else           std::fprintf(stderr, "  --  ");
    std::fprintf(stderr,
        "\n  => the fast book asserted applying this event. If the oracle still\n"
        "     shows a book at/near tick %lld, the fast book had dropped an add\n"
        "     there (deep-drop or slide scroll-off) and this Cancel underflowed.\n",
        static_cast<long long>(c.tick));
    std::fflush(stderr);
    std::_Exit(134);
}
}  // namespace

static bool same(const std::optional<ts::TopOfBook>& a,
                 const std::optional<ts::TopOfBook>& b) {
    if (a.has_value() != b.has_value()) return false;
    if (!a.has_value())                 return true;   // both empty
    return a->price == b->price && a->qty == b->qty;
}

static void put_side(const std::optional<ts::TopOfBook>& t) {
    if (t) std::printf("%.4f x %u", static_cast<double>(t->price) / 1e9, t->qty);
    else   std::printf("  --  ");
}

struct Divergence {
    std::uint64_t index;      // 1-based event ordinal in the stream
    char          action;
    char          side;
    ts::Price     price;      // the event's price (nanodollars)
    ts::Qty       size;       // the event's size
    std::optional<ts::TopOfBook> o_bid, o_ask;   // oracle BBO after the event
    std::optional<ts::TopOfBook> f_bid, f_ask;   // fast-book BBO after the event
};

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <file.dbn> [max_reported]\n", argv[0]);
        return 2;
    }
    const std::uint64_t max_reported =
        (argc >= 3) ? std::strtoull(argv[2], nullptr, 10) : 10ULL;

    std::signal(SIGABRT, on_abort);   // TEMPORARY: catch the fast book's assert()

    try {
        ts::MmapDbnReader reader(argv[1]);
        ts::MapOrderBook  oracle;   // slow, obviously correct, golden-validated
        ts::Book          fast;     // <-- the fast book under test (name to match book.hpp)

        std::uint64_t applied   = 0;   // events pushed through both books
        std::uint64_t bid_diffs = 0;   // events whose bid disagreed
        std::uint64_t ask_diffs = 0;   // events whose ask disagreed
        std::uint64_t any_diffs = 0;   // events where EITHER side disagreed
        std::uint64_t captured  = 0;   // divergences stored in `first` (<= max_reported)

        Divergence first[64];
        const std::uint64_t cap = (max_reported < 64) ? max_reported : 64;

        for (auto e = reader.next(); e.has_value(); e = reader.next()) {
            oracle.apply(*e);

            {
                const auto ob0 = oracle.best(ts::Side::Bid);
                const auto oa0 = oracle.best(ts::Side::Ask);
                g_culprit.have   = true;
                g_culprit.index  = applied + 1;
                g_culprit.action = static_cast<char>(e->action);
                g_culprit.side   = static_cast<char>(e->side);
                g_culprit.price  = e->price;
                g_culprit.size   = e->size;
                g_culprit.tick   = ts::RingSide<ts::Side::Bid>::to_tick(e->price);
                g_culprit.ob_have = ob0.has_value();
                if (ob0) { g_culprit.ob_px = ob0->price; g_culprit.ob_sz = ob0->qty; }
                g_culprit.oa_have = oa0.has_value();
                if (oa0) { g_culprit.oa_px = oa0->price; g_culprit.oa_sz = oa0->qty; }
            }

            fast.apply(*e);           // <-- same event, both books (may abort here)
            ++applied;

            const auto ob = oracle.best(ts::Side::Bid);
            const auto oa = oracle.best(ts::Side::Ask);
            const auto fb = fast.best(ts::Side::Bid);
            const auto fa = fast.best(ts::Side::Ask);

            const bool bid_ok = same(ob, fb);
            const bool ask_ok = same(oa, fa);
            if (!bid_ok) ++bid_diffs;
            if (!ask_ok) ++ask_diffs;
            if (bid_ok && ask_ok) continue;

            ++any_diffs;
            if (captured < cap) {
                first[captured++] = Divergence{
                    applied,
                    static_cast<char>(e->action),
                    static_cast<char>(e->side),
                    e->price, e->size,
                    ob, oa, fb, fa,
                };
            }
        }

        // ---- report -----------------------------------------------------------
        std::printf("--- differential test: fast book vs oracle (ADR 0013) ---\n");
        std::printf("events applied : %llu\n", static_cast<unsigned long long>(applied));
        std::printf("divergences    : bid=%llu ask=%llu  (events with any=%llu)\n",
                    static_cast<unsigned long long>(bid_diffs),
                    static_cast<unsigned long long>(ask_diffs),
                    static_cast<unsigned long long>(any_diffs));
        const double agree =
            applied ? 100.0 * static_cast<double>(applied - any_diffs) / static_cast<double>(applied)
                    : 100.0;
        std::printf("agreement      : %.4f%% of events (both sides match)\n", agree);

        std::printf("fast skips     : dropped_deep=%llu  cancel_gone=%llu\n",
                    static_cast<unsigned long long>(fast.dropped_deep()),
                    static_cast<unsigned long long>(fast.cancel_gone()));
        std::printf("oracle skips   : cancel_gone=%llu\n",
                    static_cast<unsigned long long>(oracle.skipped_cancel_gone()));

        if (captured) {
            std::printf("\nfirst %llu divergence(s):\n",
                        static_cast<unsigned long long>(captured));
            for (std::uint64_t i = 0; i < captured; ++i) {
                const Divergence& d = first[i];
                std::printf("  @%-10llu %c side=%c px=%.4f sz=%u\n",
                            static_cast<unsigned long long>(d.index),
                            d.action, d.side,
                            static_cast<double>(d.price) / 1e9, d.size);
                std::printf("      oracle  bid ");  put_side(d.o_bid);
                std::printf("  | ask ");            put_side(d.o_ask);  std::printf("\n");
                std::printf("      fast    bid ");  put_side(d.f_bid);
                std::printf("  | ask ");            put_side(d.f_ask);  std::printf("\n");
            }
        }

        std::printf("\n%s\n", any_diffs ? "RESULT: DIVERGED (see above)"
                                        : "RESULT: books agree at every event");
        return any_diffs ? 1 : 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "diff_book error: %s\n", ex.what());
        return 1;
    }
}
