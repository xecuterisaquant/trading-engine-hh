// calibrate_slide — measure how often the per-side window must SLIDE over a real
// session, as a function of the re-anchor policy, so that policy is set from data
// instead of guessed. Companion to calibrate_window (ADR 0025, which sized N); this
// sizes the *slide behaviour* of ADR 0010.
//
//   calibrate_slide <path/to/file.dbn> [tick_nanodollars]
//
// THE MODEL (what a slide policy is). A per-side ring covers ticks [base, base+N).
// The window is ONE-SIDED: for a bid, best_bid is the HIGH end and resting depth
// trails DOWNWARD (deeper bids are lower); asks mirror it. So the touch does not
// sit centred — it sits near the leading edge with depth behind it. The policy's
// free parameter is H = how many ticks of headroom to leave between the touch and
// the LEADING edge after a (re)anchor:
//
//   bid:  leading edge = top.     touch = base + (N-1-H)   => base = touch-(N-1-H)
//   ask:  leading edge = bottom.  touch = base + H         => base = touch - H
//
// A slide fires when the touch leaves [base, base+N). Then base re-anchors per H.
//   * Large H  -> lots of room for the touch to run toward the lead before the next
//                 slide, but only (N-1-H) depth room on the trailing side -> deeper
//                 resting orders spill outside the window (overflow, ADR 0025).
//   * Small H  -> plenty of depth room, but the touch bumps the leading edge and
//                 re-slides on almost every step toward the lead (thrash).
// The sweep exposes that trade-off on the REAL touch path, so we pick H (and thus
// the depth-vs-headroom split of N) from measured slide counts, not intuition.
//
// This is a MEASUREMENT instrument, not a test: it drives the already-validated
// MapOrderBook only for an honest best() (the touch); it never mutates the oracle.
// Correctness of the *slide policy* is a perf property (slide frequency + overflow),
// not a right/wrong one — any H keeps the book correct as long as base moves enough.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <optional>

#include "trading_sim/dbn_reader.hpp"       // MmapDbnReader
#include "trading_sim/map_order_book.hpp"   // the oracle, for a correct best()

namespace ts = trading_sim;

// The fast book's per-side window width (ADR 0025). Fixed here; H is what we sweep.
constexpr std::int64_t N = 128;

// Where base lands so the touch sits H ticks inside the leading edge (see header).
static std::int64_t anchor_base(ts::Side side, std::int64_t touch, std::int64_t H) {
    return (side == ts::Side::Bid) ? touch - (N - 1 - H) : touch - H;
}

struct SideSim {
    std::int64_t  base     = 0;
    bool          anchored = false;
    std::uint64_t slides   = 0;   // times the touch left the window
    std::uint64_t resets   = 0;   // slides where old/new windows don't overlap (gap >= N)
    std::uint64_t ovf_adds = 0;   // adds landing on the DEEP side, outside the window
    std::int64_t  max_jump = 0;   // largest single-step touch excursion past the edge
};

// One full pass over the file for a given H; fills bid/ask sims.
static void run_pass(const char* path, std::int64_t tickn, std::int64_t H,
                     SideSim& bid, SideSim& ask) {
    ts::MmapDbnReader reader(path);
    ts::MapOrderBook  book;

    for (auto e = reader.next(); e.has_value(); e = reader.next()) {
        // --- overflow-on-add: classify BEFORE applying, against the window as it
        //     stood when the add arrived. A deep-side add (below base for a bid,
        //     above the top for an ask) can't go in the ring -> overflow map. An
        //     add on the LEADING side that overshoots the window is a new touch and
        //     is handled by the slide below, so it is not counted here.
        if (e->action == ts::Action::Add &&
            (e->side == ts::Side::Bid || e->side == ts::Side::Ask)) {
            SideSim& sim = (e->side == ts::Side::Bid) ? bid : ask;
            if (sim.anchored) {
                const std::int64_t t = e->price / tickn;
                const bool deep = (e->side == ts::Side::Bid) ? (t < sim.base)
                                                             : (t >= sim.base + N);
                if (deep) ++sim.ovf_adds;
            }
        }

        book.apply(*e);   // keep the oracle correct so best() is honest

        // --- slide detection: the touch is best() after applying ------------------
        for (const ts::Side side : {ts::Side::Bid, ts::Side::Ask}) {
            const auto top = book.best(side);
            if (!top) continue;                       // empty side: no window to place
            const std::int64_t touch = top->price / tickn;
            SideSim& sim = (side == ts::Side::Bid) ? bid : ask;

            if (!sim.anchored) {                       // first sight: place the window
                sim.base = anchor_base(side, touch, H);
                sim.anchored = true;
                continue;
            }
            if (touch >= sim.base && touch < sim.base + N) continue;  // still in-window

            // Slide. Measure how far outside the touch was, and whether the old and
            // new windows are disjoint (gap >= N => a full reset, ADR 0010 inv. 3).
            const std::int64_t jump = (touch >= sim.base + N) ? (touch - (sim.base + N - 1))
                                                              : (sim.base - touch);
            if (jump > sim.max_jump) sim.max_jump = jump;
            const std::int64_t new_base = anchor_base(side, touch, H);
            if (new_base - sim.base >= N || sim.base - new_base >= N) ++sim.resets;
            sim.base = new_base;
            ++sim.slides;
        }
    }
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <file.dbn> [tick_nanodollars]\n", argv[0]);
        return 2;
    }
    const std::int64_t tickn =
        (argc >= 3) ? std::strtoll(argv[2], nullptr, 10) : 10'000'000LL;

    // Sweep H across the window: touch near the trailing edge (H small, max depth
    // room, min headroom) through touch near the leading edge (H large).
    const std::int64_t Hs[] = {8, 16, 24, 32, 48, 64, 80, 96, 104, 112, 120};

    try {
        std::printf("--- slide calibration (N = %lld, tick = $%.4f) ---\n",
                    static_cast<long long>(N), static_cast<double>(tickn) / 1e9);
        std::printf("H = headroom (ticks) between touch and leading edge after anchor;\n");
        std::printf("depth room on the trailing side = N-1-H.\n\n");
        std::printf("     H  depthRoom |   bidSlides   askSlides   totSlides   resets |"
                    "   ovfAdds  maxJump\n");
        for (const std::int64_t H : Hs) {
            SideSim bid, ask;
            run_pass(argv[1], tickn, H, bid, ask);
            const std::uint64_t tot = bid.slides + ask.slides;
            const std::uint64_t rst = bid.resets + ask.resets;
            const std::uint64_t ovf = bid.ovf_adds + ask.ovf_adds;
            const std::int64_t  mxj = bid.max_jump > ask.max_jump ? bid.max_jump : ask.max_jump;
            std::printf("  %5lld   %7lld | %11llu %11llu %11llu %8llu | %9llu %8lld\n",
                        static_cast<long long>(H), static_cast<long long>(N - 1 - H),
                        static_cast<unsigned long long>(bid.slides),
                        static_cast<unsigned long long>(ask.slides),
                        static_cast<unsigned long long>(tot),
                        static_cast<unsigned long long>(rst),
                        static_cast<unsigned long long>(ovf),
                        static_cast<long long>(mxj));
        }
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "calibrate_slide error: %s\n", ex.what());
        return 1;
    }
}
