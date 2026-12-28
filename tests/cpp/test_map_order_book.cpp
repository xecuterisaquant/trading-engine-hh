// CTest for the MapOrderBook oracle (map_order_book.hpp). Same conventions as
// test_event.cpp: no framework, no assert() for the test's own checks (assert
// compiles out under NDEBUG), each failing check returns a distinct exit code so
// a red CTest names the broken line.
//
// What this proves: a sequence of events leaves the best bid and ask at the right price
// and size, emptied levels disappear, and impossible events are rejected in every build
// without changing the book (ADR 0028).
//
// The book model (ADR 0024): the feed narrates an execution as an F+C pair sharing
// a sequence number. F is a tape print with NO book effect (like Trade); the paired
// C is what removes the shares. So the book is driven by Add / Cancel / Modify /
// Clear only — Cancel is THE removal event, reducing an order by the event's size
// (a full cancel and a partial reduction are the same op).
//
// map_order_book.hpp is header-only; linking trading_sim_core provides the include
// path (and event.hpp, for Side).
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>

#include "trading_sim/map_order_book.hpp"

namespace ts = trading_sim;

// True if `action` throws, naming order 1, and leaves `book` with 50 shares bid at 100.
template <typename Action>
static bool rejected_unchanged(ts::MapOrderBook& book, Action action) {
    try {
        action();
        return false;
    } catch (const std::runtime_error& e) {
        const auto bid = book.best(ts::Side::Bid);
        return std::string(e.what()).find("order 1:") != std::string::npos
            && bid && bid->price == 100 && bid->qty == 50
            && !book.best(ts::Side::Ask);
    }
}

template <typename Action>
static bool throws_invalid(Action action) {
    try {
        action();
        return false;
    } catch (const std::invalid_argument&) {
        return true;
    }
}

int main() {
    ts::MapOrderBook book;

    // --- add: levels aggregate; best() honors the two comparators -----------
    book.add(1, ts::Side::Bid, 100'000, 500);   // bid 100.000 x 500
    book.add(2, ts::Side::Bid, 100'000, 200);   // same level -> aggregates to 700
    book.add(3, ts::Side::Bid,  99'000, 300);   // lower bid
    book.add(4, ts::Side::Ask, 101'000, 400);   // ask 101.000 x 400
    book.add(5, ts::Side::Ask, 102'000, 100);   // higher ask

    // best bid = highest price = 100.000 @ 700; best ask = lowest = 101.000 @ 400
    auto bb = book.best(ts::Side::Bid);
    auto ba = book.best(ts::Side::Ask);
    if (!bb || bb->price != 100'000 || bb->qty != 700) return 1;
    if (!ba || ba->price != 101'000 || ba->qty != 400) return 2;

    // --- cancel: partial reduction in place (C carries a size) --------------
    // Order 1: 500 -> 300 via a size-200 cancel. Level 100.000: 700 - 200 = 500.
    // This is also the shape of a partial execution's C half.
    book.cancel(1, 200);
    bb = book.best(ts::Side::Bid);
    if (!bb || bb->price != 100'000 || bb->qty != 500) return 3;

    // --- cancel: size == resting removes the whole order --------------------
    // Cancel order 2's full 200. Level 100.000 now holds just order 1's 300.
    book.cancel(2, 200);
    bb = book.best(ts::Side::Bid);
    if (!bb || bb->price != 100'000 || bb->qty != 300) return 4;

    // --- cancel to zero: level reaped, best() falls to the next level -------
    // Remove order 1's remaining 300. Level 100.000 emptied -> reaped; best bid 99.000.
    book.cancel(1, 300);
    bb = book.best(ts::Side::Bid);
    if (!bb || bb->price != 99'000 || bb->qty != 300) return 5;

    // --- empty side: nullopt, not a sentinel (the empty() guard) ------------
    book.cancel(3, 300);
    bb = book.best(ts::Side::Bid);
    if (bb) return 6;

    // --- modify: pure state transition (priority-blind by construction) ------
    // Fresh book so the modify checks don't depend on the churn above.
    ts::MapOrderBook m;
    m.add(10, ts::Side::Ask, 101'000, 400);   // best ask 101.000 x 400
    m.add(11, ts::Side::Ask, 101'000, 100);   // same level -> aggregates to 500
    m.add(12, ts::Side::Ask, 103'000, 200);   // a second level up top
    m.add(20, ts::Side::Bid, 100'000, 300);   // best bid 100.000 x 300

    // same-price size-DOWN: order 10 400 -> 150. Level 101k: 500 - (400-150) = 250.
    m.modify(10, 150, 101'000);
    ba = m.best(ts::Side::Ask);
    if (!ba || ba->price != 101'000 || ba->qty != 250) return 7;

    // same-price size-UP: order 11 100 -> 350. Level 101k: 250 - 100 + 350 = 500.
    m.modify(11, 350, 101'000);
    ba = m.best(ts::Side::Ask);
    if (!ba || ba->price != 101'000 || ba->qty != 500) return 8;

    // price move that does NOT reap: order 10 (150) leaves 101k, which still holds
    // order 11's 350; lands at a new level 102k.
    m.modify(10, 150, 102'000);
    ba = m.best(ts::Side::Ask);
    if (!ba || ba->price != 101'000 || ba->qty != 350) return 9;

    // price move that DOES reap: order 11 (350) is the last order at 101k; moving it
    // to 102k merges with order 10's 150 there. 101k reaped -> best ask now 102k @ 500.
    m.modify(11, 350, 102'000);
    ba = m.best(ts::Side::Ask);
    if (!ba || ba->price != 102'000 || ba->qty != 500) return 10;

    // bid-side price move + reap in one: order 20 (300) is alone at 100k -> move to 99k.
    m.modify(20, 300, 99'000);
    bb = m.best(ts::Side::Bid);
    if (!bb || bb->price != 99'000 || bb->qty != 300) return 11;

    // --- apply(Event): the dispatch loop maps each Action to the right method ---
    // A separate book driven ONLY through apply(), so this proves the switch wiring
    // — in particular that Fill is a book no-op and Modify routes (order_id, size,
    // price) in that order, not Event's (price, size) field order.
    auto ev = [](ts::Action a, ts::Side s, ts::OrderId id, ts::Price p, ts::Qty q) {
        ts::Event e{};
        e.action = a; e.side = s; e.order_id = id; e.price = p; e.size = q;
        return e;
    };
    ts::MapOrderBook d;
    d.apply(ev(ts::Action::Add, ts::Side::Bid, 1, 100'000, 500));  // A -> add
    d.apply(ev(ts::Action::Add, ts::Side::Ask, 2, 101'000, 400));  // A -> add
    bb = d.best(ts::Side::Bid);
    ba = d.best(ts::Side::Ask);
    if (!bb || bb->price != 100'000 || bb->qty != 500) return 12;
    if (!ba || ba->price != 101'000 || ba->qty != 400) return 13;

    // M -> modify, same price, size 500 -> 300. If the switch flipped price/size,
    // this lands at the wrong level or size and the check fails.
    d.apply(ev(ts::Action::Modify, ts::Side::Bid, 1, 100'000, 300));
    bb = d.best(ts::Side::Bid);
    if (!bb || bb->price != 100'000 || bb->qty != 300) return 14;

    // The F+C execution pair (ADR 0024), applied in order:
    //   F -> tape only: filling ask order 2 by 100 must leave the book UNTOUCHED.
    //        If Fill wrongly reduced the level, ask reads 300 here and we return 15.
    d.apply(ev(ts::Action::Fill, ts::Side::Ask, 2, 101'000, 100));
    ba = d.best(ts::Side::Ask);
    if (!ba || ba->price != 101'000 || ba->qty != 400) return 15;

    //   C -> the paired removal: reduce ask order 2 by the same 100 -> 300 rests.
    //        This is the event that actually books the execution.
    d.apply(ev(ts::Action::Cancel, ts::Side::Ask, 2, 101'000, 100));
    ba = d.best(ts::Side::Ask);
    if (!ba || ba->price != 101'000 || ba->qty != 300) return 16;

    // T -> no-op: side=N, must not touch the book.
    d.apply(ev(ts::Action::Trade, ts::Side::None, 0, 101'000, 50));
    ba = d.best(ts::Side::Ask);
    if (!ba || ba->price != 101'000 || ba->qty != 300) return 17;

    // C -> full cancel: removes bid order 1's whole 300 -> bid side empty.
    d.apply(ev(ts::Action::Cancel, ts::Side::Bid, 1, 100'000, 300));
    bb = d.best(ts::Side::Bid);
    if (bb) return 18;

    // R -> clear, wipes everything -> both sides empty.
    d.apply(ev(ts::Action::Clear, ts::Side::None, 0, 0, 0));
    if (d.best(ts::Side::Ask)) return 19;

    // --- impossible events are rejected, in Release too, and change nothing --
    ts::MapOrderBook b;
    b.add(1, ts::Side::Bid, 100, 50);
    if (!rejected_unchanged(b, [&] { b.cancel(1, 80); })) return 20;                      // more than rests
    if (!rejected_unchanged(b, [&] { b.add(1, ts::Side::Ask, 101, 10); })) return 21;     // id already live
    if (!rejected_unchanged(b, [&] { b.modify(1, 0, 100); })) return 22;                  // to nothing

    // The rejected calls must not have touched the order either: it still cancels cleanly.
    b.cancel(1, 50);
    if (b.best(ts::Side::Bid)) return 23;

    // An add that is itself invalid leaves no order behind, so the id can still be used.
    b.add(2, ts::Side::Bid, 100, 50);
    if (!rejected_unchanged(b, [&] { b.add(1, ts::Side::None, 100, 10); })) return 24;    // no side
    if (!rejected_unchanged(b, [&] { b.add(1, ts::Side::Bid, 100, 0); })) return 25;      // no shares
    b.add(1, ts::Side::Ask, 101, 10);

    // --- a level total must fit in Qty: reject instead of wrapping round to a small number ---
    constexpr ts::Qty kMax = std::numeric_limits<ts::Qty>::max();
    ts::MapOrderBook f;
    f.add(2, ts::Side::Bid, 100, 50);
    if (!rejected_unchanged(f, [&] { f.add(1, ts::Side::Bid, 100, kMax - 49); })) return 28;
    f.add(1, ts::Side::Bid, 99, 10);
    if (!rejected_unchanged(f, [&] { f.modify(1, kMax - 49, 100); })) return 29;          // moving onto it
    if (!rejected_unchanged(f, [&] { f.modify(1, kMax, 100); })) return 30;
    f.modify(1, kMax - 50, 100);                                                          // exactly full is fine
    bb = f.best(ts::Side::Bid);
    if (!bb || bb->qty != kMax) return 31;
    if (!throws_invalid([&] { (void)f.shares_at(ts::Side::None, 100); })) return 32;
    if (!throws_invalid([&] { (void)f.best(ts::Side::None); })) return 33;

    // Growing in place counts only the growth.
    f.modify(1, 10, 100);
    f.modify(2, kMax - 10, 100);
    bb = f.best(ts::Side::Bid);
    if (!bb || bb->qty != kMax) return 34;

    // --- orders we never saw: skipped and counted, not an error --------------
    ts::MapOrderBook u;
    u.add(1, ts::Side::Bid, 100, 50);
    u.cancel(7, 10);
    u.modify(8, 10, 100);
    if (u.skipped_unknown() != 2) return 26;
    bb = u.best(ts::Side::Bid);
    if (!bb || bb->price != 100 || bb->qty != 50) return 27;

    return 0;
}
