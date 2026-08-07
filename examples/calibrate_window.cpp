// calibrate_window — size the fast book's per-side window (N) from real data.
//
//   calibrate_window <path/to/file.dbn> [tick_nanodollars]
//
// The fast book (ADR 0010-0012) replaces the oracle's std::map with a flat array
// of N contiguous price levels per side (O(1), cache-friendly), plus a std::map
// "overflow" for the rare order that lands outside that window. Choosing N well is
// the whole game, and N is a MEASURED number, not a guess.
//
// A first cut asked "what N covers X% of ALL events?" and got a nonsense answer,
// because order traffic is BIMODAL: a near-touch population (the hot path) and a
// huge far-field population — real orders parked from $0.0001 to $199,999 (stubs,
// deep pegs, way-off limits). Those far orders arrive OUTSIDE any sane window,
// live in the overflow map, and are cancelled from it; they never touch the ring
// BY DESIGN. Counting them against N is the wrong question.
//
// So we measure the two forces that PHYSICALLY set N, separately:
//
//   1. NEAR-TOUCH DEPTH — the depth-from-touch histogram, printed fine near zero,
//      so the near-touch mode (where in-window activity actually lives) is visible
//      and distinct from the far-field floor. This is the depth the ring must hold.
//   2. TOUCH-JUMP SIZE — when best() moves, how many ticks does it jump between
//      consecutive events? This is slide headroom: how far the window must re-base
//      in one step (and how empty the levels it slides past must be).
//
// N ~= near-touch depth + slide headroom, each read off its own curve. We drive the
// already-validated MapOrderBook only for an honest best(); the oracle is unchanged.
// Prices are integer nanodollars (1e-9 USD).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <optional>
#include <vector>

#include "trading_sim/dbn_reader.hpp"       // MmapDbnReader
#include "trading_sim/map_order_book.hpp"   // the oracle, for a correct best()

namespace ts = trading_sim;

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <file.dbn> [tick_nanodollars]\n", argv[0]);
        return 2;
    }
    // Tick = the smallest increment this instrument's price can move by. US equities
    // over $1 trade in 1-cent ticks; a cent is 1e7 nanodollars. A wrong tick corrupts
    // the depth math silently, so it's an explicit knob, defaulting to one cent.
    const std::int64_t tick =
        (argc >= 3) ? std::strtoll(argv[2], nullptr, 10) : 10'000'000LL;

    // Depth-from-touch histogram: buckets [0..DCAP-1] exact, [DCAP] = ">= DCAP" (the
    // far field collapsed into one bin so a $199,999 quote can't size the array).
    constexpr std::size_t DCAP = 1024;   // $10.24 band at a 1-cent tick
    std::vector<std::uint64_t> depth_hist(DCAP + 1, 0);
    std::uint64_t measured = 0, no_touch = 0;
    std::int64_t  max_depth = -1;

    // Touch-jump histogram: how far best() moves when it moves at all. Same shape;
    // touch moves are small so a tighter cap suffices.
    constexpr std::size_t JCAP = 256;    // $2.56 of one-step move at a 1-cent tick
    std::vector<std::uint64_t> jump_hist(JCAP + 1, 0);
    std::uint64_t touch_moves = 0;
    std::int64_t  max_jump = -1;
    std::optional<ts::Price> prev_bid, prev_ask;   // last best seen per side

    try {
        ts::MmapDbnReader reader(argv[1]);
        ts::MapOrderBook  book;

        for (auto e = reader.next(); e.has_value(); e = reader.next()) {
            // --- (1) near-touch depth: measure BEFORE applying -------------------
            // Only order-lifecycle events on a real side name a (side, price) the
            // window must contain (Trade/Clear name no specific resting level).
            const bool measurable =
                (e->action == ts::Action::Add    ||
                 e->action == ts::Action::Cancel ||
                 e->action == ts::Action::Fill   ||
                 e->action == ts::Action::Modify) &&
                (e->side == ts::Side::Bid || e->side == ts::Side::Ask);
            if (measurable) {
                const auto top = book.best(e->side);   // touch as of just before the event
                if (!top) {
                    ++no_touch;
                } else {
                    // Passive-side depth: bids rest at/below best bid, asks at/above
                    // best ask. Negative depth = the event improves the touch (a new
                    // best) => trivially in-window => bucket 0.
                    const std::int64_t raw =
                        (e->side == ts::Side::Bid) ? (top->price - e->price)
                                                   : (e->price - top->price);
                    const std::int64_t depth = (raw > 0) ? raw / tick : 0;
                    if (depth > max_depth) max_depth = depth;
                    ++depth_hist[depth >= static_cast<std::int64_t>(DCAP)
                                     ? DCAP : static_cast<std::size_t>(depth)];
                    ++measured;
                }
            }

            book.apply(*e);   // keep the book correct so best() stays honest

            // --- (2) touch-jump: measure AFTER applying, both sides -------------
            // How far did each side's best move on this event? Only record actual
            // moves (jump > 0); most events are deep and don't touch the top.
            for (const ts::Side s : {ts::Side::Bid, ts::Side::Ask}) {
                std::optional<ts::Price>& prev = (s == ts::Side::Bid) ? prev_bid : prev_ask;
                const auto b = book.best(s);
                if (b && prev) {
                    const std::int64_t jraw = b->price > *prev ? b->price - *prev
                                                               : *prev - b->price;
                    const std::int64_t jump = jraw / tick;
                    if (jump > 0) {
                        if (jump > max_jump) max_jump = jump;
                        ++jump_hist[jump >= static_cast<std::int64_t>(JCAP)
                                        ? JCAP : static_cast<std::size_t>(jump)];
                        ++touch_moves;
                    }
                }
                prev = b ? std::optional<ts::Price>(b->price) : std::nullopt;
            }
        }

        // suffix[d] = measured events with depth >= d (far tail inward). Then
        // miss_rate(N) = suffix[N]/measured; in-window% = 100 - miss.
        std::vector<std::uint64_t> dsuf(DCAP + 2, 0);
        for (std::size_t d = DCAP + 1; d-- > 0; ) dsuf[d] = dsuf[d + 1] + depth_hist[d];
        // jpre[j] = touch-moves of size <= j (cumulative from 0). jump_hist[0] is
        // always 0 (we only record jump > 0), so jpre[j] counts real moves 1..j.
        std::vector<std::uint64_t> jpre(JCAP + 1, 0);
        jpre[0] = jump_hist[0];
        for (std::size_t j = 1; j <= JCAP; ++j) jpre[j] = jpre[j - 1] + jump_hist[j];

        std::printf("--- window calibration ---\n");
        std::printf("tick           : %lld nanodollars ($%.4f)\n",
                    static_cast<long long>(tick), static_cast<double>(tick) / 1e9);
        std::printf("measured events: %llu   (no-touch / early: %llu)\n\n",
                    static_cast<unsigned long long>(measured),
                    static_cast<unsigned long long>(no_touch));

        // (1) Near-touch depth. Fine near zero so the near-touch mode is visible;
        //     in-window% saturates at (100 - far-field%), so watch how FAST it rises
        //     in the first few ticks, not just its ceiling.
        std::printf("[1] depth-from-touch  (how deep the ring must reach)\n");
        std::printf("      N   in-window%%     depth==N%%\n");
        const std::size_t drungs[] =
            {0,1,2,3,4,5,6,8,10,12,16,20,24,32,48,64,96,128,256,512,1024};
        for (std::size_t N : drungs) {
            const double inw = measured
                ? 100.0 * static_cast<double>(measured - dsuf[N]) / measured : 0.0;
            const double at = measured
                ? 100.0 * static_cast<double>(depth_hist[N]) / measured : 0.0;
            std::printf("   %6zu   %9.5f%%   %9.5f%%\n", N, inw, at);
        }
        const double farfield = measured
            ? 100.0 * static_cast<double>(dsuf[DCAP]) / measured : 0.0;
        std::printf("   far field (depth >= %zu = $%.2f): %.4f%%  <- overflow by design\n",
                    DCAP, static_cast<double>(DCAP) * static_cast<double>(tick) / 1e9,
                    farfield);
        std::printf("   max depth seen: %lld ticks ($%.2f)\n\n",
                    static_cast<long long>(max_depth),
                    static_cast<double>(max_depth) * static_cast<double>(tick) / 1e9);

        // (2) Touch-jump. How far the window must slide in one step, and how often
        //     a jump is bigger than one tick (a gap the ring must re-base across).
        std::printf("[2] touch-jump size  (slide headroom; %llu moves total)\n",
                    static_cast<unsigned long long>(touch_moves));
        std::printf("      J   moves <= J\n");
        const std::size_t jrungs[] = {1,2,3,4,5,8,16,32,64,128,256};
        for (std::size_t J : jrungs) {
            const double le = touch_moves
                ? 100.0 * static_cast<double>(jpre[J]) / touch_moves : 0.0;
            std::printf("   %6zu   %9.5f%%\n", J, le);
        }
        std::printf("   max jump seen: %lld ticks ($%.2f)\n",
                    static_cast<long long>(max_jump),
                    static_cast<double>(max_jump) * static_cast<double>(tick) / 1e9);
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "calibrate_window error: %s\n", ex.what());
        return 1;
    }
}
