// diff_book — THE DIFFERENTIAL TEST (ADR 0013). Pit the fast, cache-conscious
// book (book.hpp) against the MapOrderBook oracle (map_order_book.hpp), feeding
// BOTH the same real MBO stream and asserting their top-of-book agrees at every
// event. The oracle is now itself golden-validated against Databento mbp-10
// (ADR 0027), so an agreement here is agreement with the venue's real book — this
// is how the fast book earns the word "correct".
//
//   diff_book <path/to/file.dbn> [max_reported]
//
// WHAT IT COMPARES. After each event it reads best() on BOTH sides from BOTH books
// and compares (price, qty). A side that is empty in one book but present in the
// other is a divergence, as is any price or size difference. It does NOT stop at
// the first divergence — it runs the whole session and REPORTS: the agreement rate,
// the first `max_reported` divergences in full detail (the event that caused each,
// plus both books' BBO), and each book's own tolerated-skip counters.
//
// READING THE RESULT AT THE CURRENT STAGE. The fast book has no overflow map yet
// (Unit 5): a deep-side add that can't fit the window is DROPPED (book.hpp STATUS
// block). So today expect a SMALL, NON-ZERO residual — and it should appear only
// when a dropped deep order should have resurfaced as the touch. That residual is
// exactly `dropped_deep` made visible; Unit 5 drives it to zero and turns this into
// a clean green gate. A LARGE or near-touch divergence, by contrast, is a real bug
// in the slide/add/cancel logic — that's what the first-divergence detail is for.
//
// Exit code is nonzero on ANY divergence, so once Unit 5 lands this is a pass/fail
// test; until then a nonzero exit with a small, deep-order-only residual is expected
// and the printed numbers tell you which kind you have.
//
// ASSUMED FAST-BOOK INTERFACE. This harness expects book.hpp to grow a `Book` type:
//     void                     apply(const Event&);
//     std::optional<TopOfBook> best(Side) const;
//     std::uint64_t            dropped_deep()  const;   // deep adds dropped (no Unit 5)
//     std::uint64_t            cancel_gone()   const;   // cancels of absent orders
// Adjust the marked lines below if you name them differently. (Not a test target in
// CTest — it takes a data-file argument, like replay_book / dump_bbo.)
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

// ---------------------------------------------------------------------------
// Culprit capture (TEMPORARY diagnostic). While the fast book still asserts on
// an undercounted level (a Cancel of an order it dropped — the missing Unit-5
// overflow, see book.hpp STATUS), fast.apply() calls abort() and the normal
// first-divergence report below never runs. So we snapshot each event JUST
// BEFORE handing it to the fast book, and a SIGABRT handler prints that snapshot
// — the last one printed is the event that tripped the assert. The oracle's BBO
// in the snapshot is its state AFTER this event, i.e. what the book really is;
// if the oracle still holds liquidity at the cancelled tick, the fast book lost
// an add there. Delete this block once apply_cancel tolerates the lost-order
// case and the test runs to completion.
// ---------------------------------------------------------------------------
namespace {
struct Culprit {
    bool          have    = false;
    std::uint64_t index   = 0;
    char          action  = '?';
    char          side    = '?';
    ts::Price     price   = 0;
    ts::Qty       size    = 0;
    ts::Tick      tick    = 0;
    // oracle BBO after the event (the true book at the moment of the abort)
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

// Two tops-of-book agree iff both are empty, or both are present with identical
// price AND size. "One empty, one not" is a divergence, not a match — that is the
// case a too-thin fast book would show.
static bool same(const std::optional<ts::TopOfBook>& a,
                 const std::optional<ts::TopOfBook>& b) {
    if (a.has_value() != b.has_value()) return false;
    if (!a.has_value())                 return true;   // both empty
    return a->price == b->price && a->qty == b->qty;
}

// Format one side "price x qty" in dollars, or a dash when empty — matches the
// house rendering in replay_book so a reader compares the two tools at a glance.
static void put_side(const std::optional<ts::TopOfBook>& t) {
    if (t) std::printf("%.4f x %u", static_cast<double>(t->price) / 1e9, t->qty);
    else   std::printf("  --  ");
}

// One captured divergence: enough to reproduce and reason about it without re-running.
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
    // How many divergences to print in full before we stop capturing detail (we keep
    // COUNTING all of them either way). Default is small so a red run stays readable.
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

        // Small fixed buffer of the earliest divergences, in full detail.
        Divergence first[64];
        const std::uint64_t cap = (max_reported < 64) ? max_reported : 64;

        for (auto e = reader.next(); e.has_value(); e = reader.next()) {
            oracle.apply(*e);

            // TEMPORARY: snapshot this event + the oracle's (true) BBO BEFORE the
            // fast book touches it, so on_abort() can name the culprit event.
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

        // The residual, attributable: what each book tolerated/dropped. On a full
        // session cancel_gone is 0 on both; dropped_deep is the missing-overflow
        // residual (Unit 5) and should equal the shape of the divergences above.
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
