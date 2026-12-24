// CTest for the fast book (book.hpp, class template RingSide<Side>). Same
// conventions as test_map_order_book.cpp: no framework, no assert() for the
// test's own checks (assert compiles out under NDEBUG), each failing check
// returns a distinct exit code so a red CTest names the broken line.
//
// SCOPE — Units 1-4:
//   Unit 1  coordinate layer: to_tick / in_window / slot_of (ADR 0010).
//   Unit 2  aggregate storage: add(tick, qty) deposits qty and marks occupancy;
//           best() returns the touch (highest bid / lowest ask) as a TopOfBook,
//           or std::nullopt when the side is empty.
//   Unit 3  cancel(tick, qty): subtracts from a level, and clears the occupancy
//           bit ONLY when the level's qty reaches 0 — a level with qty left is
//           still live, so its bit (and its visibility to best()) must survive.
//   Unit 4  slide(new_base): scrolls the window, clearing exactly the ticks that
//           leave (the ghost-order guard), with a gap >= N full reset; and the
//           best() rotation that keeps the touch correct once base_ != 0.
//
// Units 1-3 all run at base_ = 0, which bounds what they can see — deliberately,
// not a coverage hole. Two things only become observable once Unit 4 moves base_:
//   * slot_of is a bijection on [0, N) at base 0, so the RING WRAP (tick t and
//     t+N sharing a slot) can't be seen until a slide makes t+N reuse t's slot —
//     exactly the ghost-order test below.
//   * best()'s scan needs the base_-rotation only when slot != tick; the up/down
//     slide cases exercise it at base_ != 0 on both words.
#include <cstddef>

#include "trading_sim/book.hpp"

namespace ts = trading_sim;

// RingSide is templated on Side (option A: side is part of the type). The
// coordinate helpers are side-agnostic, so we exercise them through one
// instantiation; best()'s highest-vs-lowest asymmetry needs both.
using RS  = ts::RingSide<ts::Side::Bid>;
using RSA = ts::RingSide<ts::Side::Ask>;

int main() {
    // --- to_tick: price (nanodollars) -> integer tick, one tick = one cent -------
    // Exact multiples land on their tick; a price partway into a tick FLOORS down to
    // that tick's level (integer division truncates, and prices here are >= 0).
    if (RS::to_tick(0)             != 0)   return 1;
    if (RS::to_tick(10'000'000)    != 1)   return 2;   // one cent -> tick 1
    if (RS::to_tick(1'000'000'000) != 100) return 3;   // one dollar -> tick 100
    if (RS::to_tick(19'999'999)    != 1)   return 4;   // mid-tick floors to 1

    RS r;   // base_ = 0 -> live window is [0, 128)

    // --- in_window: the half-open interval [base_, base_ + N), edges pinned -------
    // Low edge included, high edge (base_ + N) excluded — the classic off-by-one.
    if (!r.in_window(0))     return 5;   // low edge: in
    if (!r.in_window(127))   return 6;   // N-1, top live tick: in
    if ( r.in_window(128))   return 7;   // base_ + N: OUT (half-open upper bound)
    if ( r.in_window(-1))    return 8;   // below base_: out

    // --- slot_of: physical slot of a live tick. At base 0 the mask is identity on
    // [0, 128), which is all we can assert here (see the SCOPE note on the wrap). ---
    if (r.slot_of(0)   != std::size_t{0})   return 9;
    if (r.slot_of(64)  != std::size_t{64})  return 10;
    if (r.slot_of(127) != std::size_t{127}) return 11;   // top of the window, no wrap yet

    // ================= Unit 2: aggregate storage — add() / best() =============
    // All at base_ = 0, so slot == tick and to_price(t) == t * TICK_SIZE.

    // --- Bid side: best() is the HIGHEST occupied tick -----------------------
    RS bid;                                       // fresh -> empty
    if (bid.best().has_value())              return 12;   // empty side -> nullopt

    bid.add(10, 100);                             // one level at tick 10
    {
        auto b = bid.best();
        if (!b)                              return 13;
        if (b->price != RS::to_price(10))    return 14;   // 10 * TICK_SIZE
        if (b->qty   != ts::Qty{100})        return 15;
    }

    bid.add(20, 50);                              // higher tick -> new best
    {
        auto b = bid.best();
        if (!b || b->price != RS::to_price(20)) return 16;
        if (b->qty != ts::Qty{50})              return 17;
    }

    bid.add(20, 30);                              // same tick -> aggregate to 80
    if (bid.best()->qty != ts::Qty{80})      return 18;

    bid.add(100, 7);                              // slot 100 lives in the HIGH word
    {
        auto b = bid.best();                      // 100 > 20 -> new highest, two-word scan
        if (!b || b->price != RS::to_price(100)) return 19;
        if (b->qty != ts::Qty{7})                return 20;
    }

    // --- Ask side: best() is the LOWEST occupied tick ------------------------
    RSA ask;                                      // fresh -> empty
    if (ask.best().has_value())              return 21;   // empty side -> nullopt

    ask.add(50, 10);
    ask.add(30, 20);                              // lower tick -> new best
    ask.add(70, 5);
    {
        auto b = ask.best();
        if (!b || b->price != RSA::to_price(30)) return 22;
        if (b->qty != ts::Qty{20})               return 23;
    }

    // Ask with the LOW word empty: only high-word slots (>= 64) occupied, so the
    // scan must fall through occ_[0] == 0 to occ_[1] to find the touch.
    RSA ask_hi;
    ask_hi.add(100, 9);
    ask_hi.add(120, 4);
    {
        auto b = ask_hi.best();                   // lowest of {100, 120} = 100
        if (!b || b->price != RSA::to_price(100)) return 24;
        if (b->qty != ts::Qty{9})                 return 25;
    }

    // ================= Unit 3: cancel() =======================================
    // The invariant cancel must preserve: occupancy bit set  <=>  level_ > 0.

    RS c;
    c.add(50, 100);
    c.add(60, 40);                                // best bid = 60 (higher tick)

    // Partial cancel: 40 -> 30. The level is STILL LIVE, so its bit must survive
    // and best() must still see it. (Clearing the bit here would blind best() to a
    // level that still has liquidity — the bug subtlety B guards against.)
    c.cancel(60, 10);
    {
        auto b = c.best();
        if (!b || b->price != RS::to_price(60)) return 26;   // best unchanged
        if (b->qty != ts::Qty{30})              return 27;   // reduced, not gone
    }

    // Cancel-to-zero: 30 -> 0. The level empties, its bit clears, and best() must
    // fall to the next occupied level (50). This is what catches an over-eager clear.
    c.cancel(60, 30);
    {
        auto b = c.best();
        if (!b || b->price != RS::to_price(50)) return 28;   // best falls to 50
        if (b->qty != ts::Qty{100})             return 29;
    }

    // Cancel the last remaining level to zero: the side becomes empty -> nullopt.
    c.cancel(50, 100);
    if (c.best().has_value())                   return 30;

    // Cancel-to-zero in the HIGH word: clears a bit in occ_[1], best() falls back
    // across the word boundary to the low-word level.
    RS c2;
    c2.add(10, 5);
    c2.add(100, 8);                               // best bid = 100 (high word)
    c2.cancel(100, 8);                            // empties slot 100, clears occ_[1] bit
    {
        auto b = c2.best();
        if (!b || b->price != RS::to_price(10)) return 31;   // falls back to low word
        if (b->qty != ts::Qty{5})               return 32;
    }

    // ================= Unit 4: slide() + the base_ != 0 rotate =================
    // Now base_ moves, so two things get exercised that Units 1-3 couldn't:
    //   * slide() clears exactly the ticks that scroll off (ghost-order guard),
    //   * best() rotates occ_ into offset-space so the touch is found in TICK
    //     order, not slot order (correct once slot != tick).

    // --- Up-slide: the BOTTOM ticks scroll off; survivors keep their qty, and
    // best() is correct at base_ != 0 (rotate reads the high-word survivor). -----
    RS u;
    u.add(10, 100);                               // will be vacated by the slide
    u.add(50, 200);
    u.add(120, 5);                                // best = 120 (high word)
    u.slide(20);                                  // window [0,128) -> [20,148);
                                                  // clear_span(0,20) drops tick 10
    {
        auto b = u.best();                        // 120 survives, now at offset 100
        if (!b || b->price != RS::to_price(120)) return 33;
        if (b->qty != ts::Qty{5})                return 34;
    }
    u.cancel(120, 5);                             // empty the top survivor
    {
        auto b = u.best();                        // falls to the OTHER survivor, 50
        if (!b || b->price != RS::to_price(50))  return 35;
        if (b->qty != ts::Qty{200})              return 36;   // untouched by the slide
    }

    // --- Down-slide: the TOP ticks scroll off. Establish base_ > 0 first (there
    // is no tick below 0 to slide down into from a fresh book). --------------------
    RS d;
    d.slide(100);                                 // empty window slides up to [100,228)
    d.add(120, 5);
    d.add(150, 30);
    d.add(220, 9);                                // best = 220, near the top
    d.slide(90);                                  // [100,228) -> [90,218);
                                                  // vacated top [218,228) drops tick 220
    {
        auto b = d.best();                        // 220 gone -> best falls to 150
        if (!b || b->price != RS::to_price(150)) return 37;
        if (b->qty != ts::Qty{30})               return 38;
    }
    d.cancel(150, 30);
    {
        auto b = d.best();                        // then to 120 (the low survivor)
        if (!b || b->price != RS::to_price(120)) return 39;
        if (b->qty != ts::Qty{5})                return 40;
    }

    // --- Gap >= N: old and new windows are DISJOINT -> full reset, nothing carries.
    RS g;
    g.add(10, 100);
    g.add(50, 200);                               // best = 50
    g.slide(500);                                 // |500 - 0| = 500 >= 128 -> reset
    if (g.best().has_value())                     return 41;   // window wiped clean
    g.add(510, 7);
    {
        auto b = g.best();                        // fresh window works normally
        if (!b || b->price != RS::to_price(510)) return 42;
        if (b->qty != ts::Qty{7})                return 43;
    }

    // --- Ghost-order guard: a slot vacated by a slide must NOT hand its old qty
    // to the next tick that reuses it. tick 10 lives in slot 10; after sliding to
    // base_ 20, tick 138 (= 10 + N) maps to the SAME slot 10. If the slide didn't
    // zero it, add(138) would aggregate onto the dead 100 and report 103. --------
    RS gh;
    gh.add(10, 100);                              // slot 10, qty 100
    gh.add(50, 5);                                // keeps the side non-empty post-slide
    gh.slide(20);                                 // [0,128) -> [20,148); clears slot 10
    gh.add(138, 3);                               // 138 & 127 == 10, reuses the slot
    {
        auto b = gh.best();                       // 138 is the highest live tick
        if (!b || b->price != RS::to_price(138)) return 44;
        if (b->qty != ts::Qty{3})                return 45;   // 3, NOT 103 (no ghost)
    }

    return 0;
}
