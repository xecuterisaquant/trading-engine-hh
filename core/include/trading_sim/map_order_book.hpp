#pragma once
#include <cstdint>
#include <cassert>
#include <functional>   // std::greater<>
#include <map>
#include <optional>
#include <unordered_map>
#include "trading_sim/event.hpp"   // Action, Side, Event

// ===========================================================================
// MapOrderBook — the "oracle" limit order book.
//
// This is the deliberately SLOW, deliberately SIMPLE book: two ordered maps
// (one per side) plus a hash map from order id to its resting record. It makes
// no attempt to be fast. Its whole job is to be *obviously correct*, so it can
// serve three purposes:
//
//   1. Correctness reference. The fast, cache-optimised book (a windowed ring
//      buffer, built later) is differentially tested against this one: feed both
//      the same event stream, assert their top-of-book agrees at every step.
//   2. Measurement instrument. Run it over real market data to see how deep and
//      how wide the book actually gets — which calibrates the ring buffer's
//      window before a line of it is written.
//   3. Permanent test fixture.
//
// It is built on market-by-order (MBO) data, which is RECONSTRUCTION, not
// matching: the exchange's matching engine already ran, and the feed narrates
// what happened one order at a time (add / cancel / modify / fill), naming each
// affected order by id. We never cross bids against asks here — we just replay
// the consequences the venue already decided.
//
// THE INVARIANT that every method preserves:
//   for each (side, price), the level's aggregate qty == the sum of the sizes of
//   all orders resting at that (side, price).
// Concretely: the two side-maps and `orders_` must move in LOCKSTEP. Every
// mutation writes both — the level total and the per-order record — by the same
// amount, or they drift and the book reports liquidity that isn't there.
// ===========================================================================

namespace trading_sim {

// Book-domain aliases. They mirror the matching Event field types exactly, so
// dispatching an Event into the book (see apply) needs zero casts.
using Price   = std::int64_t;   // nanodollars, as Event::price
using Qty     = std::uint32_t;  // shares,      as Event::size
using OrderId = std::uint64_t;  //              as Event::order_id

// One side of the top of book: the best price and the total size resting there.
struct TopOfBook {
    Price price;
    Qty   qty;
};

// What we remember about a single live order, keyed by id in `orders_`. We keep
// side+price so cancel/modify can find the exact level to adjust from the id alone
// (the events that touch an order don't repeat its side or resting price).
struct RestingOrder {
    Side  side;
    Price price;
    Qty   qty;
};

class MapOrderBook {   // the oracle: slow, simple, obviously correct
public:
    // -----------------------------------------------------------------------
    // apply: the event-dispatch seam. One MBO Event -> one book mutation.
    //
    // Each case forwards the Event's fields to the method that already maintains
    // the lockstep invariant. Nothing here matches or crosses orders — MBO is
    // reconstruction (see the file header): the venue already matched, we replay.
    //
    // There is deliberately no `default:`. A switch over a scoped enum that
    // handles every enumerator compiles clean; add a seventh Action later and
    // forget it here, and /W4 /WX fails the build and names the gap. A `default:`
    // would silence exactly that safety check.
    // -----------------------------------------------------------------------
    void apply(const Event& e){
        switch (e.action){
            case Action::Add:                          // a new order joins the book
                add(e.order_id, e.side, e.price, e.size);
                break;

            case Action::Cancel:                       // the book-removal event: reduce the
                cancel(e.order_id, e.size);            // named order by e.size (ADR 0024)
                break;

            case Action::Fill:                         // tape print only, like Trade: an execution
                break;                                 // is narrated per order, but the paired C
                                                       // does the book removal (ADR 0024)

            case Action::Modify:                       // NOTE the arg order (id, qty, price) —
                modify(e.order_id, e.size, e.price);   // NOT Event's field order (price, size);
                break;                                 // flipping it silently corrupts the book

            case Action::Trade:                        // tape print only: the book moves via the
                break;                                 // paired F/C, and side is often N, so we
                                                       // do nothing and deliberately don't assert
            case Action::Clear:                        // session reset / failover:
                clear();                               // wipe both sides and orders_ in one shot
                break;
        }
    }

    // A new resting order. Its size aggregates into its price level (a level that
    // didn't exist is auto-created at 0 by operator[] then incremented), and the
    // order is recorded by id so later events can find it.
    void add(OrderId id, Side side, Price price, Qty qty){
        assert(side == Side::Bid || side == Side::Ask);   // None => our dispatch is broken
        assert(!orders_.contains(id));                     // id already live => duplicate add
        if (side == Side::Bid){
            bids_[price] += qty;
        }
        else{
            asks_[price] += qty;
        }
        orders_[id] = {side, price, qty};
    }

    // Cancel is THE book-removal event (ADR 0024): it reduces the named order by
    // `size`. A full cancel and a partial reduction are the same op — distinguished
    // only by whether `size` equals the resting qty — and an execution's removal
    // arrives here too, as the C half of its F+C pair (the F is tape; see apply).
    // `size` is bounded by that one order, so size > resting is never real matching
    // (an aggressor sweeping N orders arrives as N separate events, each naming its
    // own order) — it's desync, and the assert catches it. Level and record move in
    // lockstep; the record is erased once it hits zero.
    //
    // A reference to an order the book no longer holds is tolerated and counted, not
    // fatal: on a mid-session capture the order may predate our window. On a full
    // session this never fires — every order we cancel we first saw added.
    void cancel(OrderId id, Qty size){
        auto it = orders_.find(id);
        if (it == orders_.end()) {
            ++skipped_cancel_gone_;
            return;
        }
        RestingOrder& o = it->second;
        assert(o.qty >= size);
        o.qty -= size;
        if (o.side == Side::Bid) {
            auto lvl = bids_.find(o.price);                       // iterator to the level
            assert(lvl != bids_.end() && lvl->second >= size);   // exists, and holds enough
            lvl->second -= size;                                 // decrement the level's value
            if (lvl->second == 0) bids_.erase(lvl);               // reap the empty level (erase by iterator)
        }
        else{
            auto lvl = asks_.find(o.price);                       // iterator to the level
            assert(lvl != asks_.end() && lvl->second >= size);   // exists, and holds enough
            lvl->second -= size;                                // decrement the level's value
            if (lvl->second == 0) asks_.erase(lvl);               // reap the empty level (erase by iterator)
        }
        if (o.qty == 0) orders_.erase(it);
    }

    // Modify carries the order's NEW absolute price and size (the wire has no
    // "old" fields — we look the old values up from the record). Two shapes:
    //   - price unchanged: swap this order's contribution in place on its level,
    //     old-out/new-in as one signed step (handles size up and size down alike).
    //   - price changed: the order moves to a different level, so it's a cancel
    //     from the old level (reap if it empties) plus an add to the new one.
    // A modify to size 0 is nonsensical here — that's what Cancel is for — so
    // new_qty > 0 is a precondition. Queue-priority effects (ADR 0014) are invisible
    // to an aggregate book and are deferred to the per-order phase.
    void modify(OrderId id, Qty new_qty, Price new_price){
        auto it = orders_.find(id);
        assert(it != orders_.end() && new_qty > 0);
        RestingOrder& o = it->second;
        if (o.side == Side::Bid) {
            auto lvl = bids_.find(o.price);
            if (new_price == o.price){
                assert(lvl->second >= o.qty);
                lvl->second = lvl->second - o.qty + new_qty;   // remove old contribution, add new
                o.qty = new_qty;
            }
            else{
                assert(lvl->second >= o.qty);
                lvl->second -= o.qty;                          // leave the old level...
                if (lvl->second == 0) bids_.erase(lvl);        // ...reaping it if now empty
                bids_[new_price] += new_qty;                   // ...and join the new one
                o.price = new_price;
                o.qty  = new_qty;
            }
        }
        else{
            auto lvl = asks_.find(o.price);
            if (new_price == o.price){
                assert(lvl->second >= o.qty);
                lvl->second = lvl->second - o.qty + new_qty;   // remove old contribution, add new
                o.qty = new_qty;
            }
            else{
                assert(lvl->second >= o.qty);
                lvl->second -= o.qty;                          // leave the old level...
                if (lvl->second == 0) asks_.erase(lvl);        // ...reaping it if now empty
                asks_[new_price] += new_qty;                   // ...and join the new one
                o.price = new_price;
                o.qty  = new_qty;
            }
        }
    }

    // Top of book for one side, or nullopt if that side is empty. begin() is the
    // best price in O(1) because the maps are ordered by the right comparator (see
    // below). Three things keep this honest: the empty() guard (begin()==end() on
    // an empty map would be UB), the reaping in cancel/modify (so begin() is never a
    // zombie 0-qty level), and the precondition assert (nobody asks for the best of a
    // side that has no book). "No best" is a real state, so we return an optional
    // rather than a sentinel the caller might forget to check.
    std::optional<TopOfBook> best(Side side){
        assert(side == Side::Bid || side == Side::Ask);
        if (side == Side::Bid){
            if (bids_.empty()) return std::nullopt;
            auto it = bids_.begin();
            return TopOfBook{ it->first, it->second };
        }
        else{
            if (asks_.empty()) return std::nullopt;
            auto it = asks_.begin();
            return TopOfBook{ it->first, it->second };
        }
    }

    // Observability: how many times cancel() tolerated a reference to an order the
    // book no longer holds — on a mid-session slice the order can predate our capture
    // window (ADR 0024). Counted, not fatal; this accessor lets a harness surface it.
    // Zero over a full session, where every order we cancel we first saw added.
    std::uint64_t skipped_cancel_gone() const noexcept { return skipped_cancel_gone_; }

    // Full structural reset (the R / Clear action: session reset or failover).
    // Must wipe all THREE containers — leaving stale records in orders_ would trip
    // a later add's duplicate-id assert or point a later cancel at a level that no
    // longer exists.
    void clear(){
        bids_.clear();
        asks_.clear();
        orders_.clear();
    }

private:
    // Bids sort descending (std::greater), asks ascending (default), so for BOTH
    // sides begin() is the best price — highest bid, lowest ask. The two maps are
    // therefore different types, which is why every method branches on side rather
    // than selecting a map through one reference.
    std::map<Price, Qty, std::greater<>> bids_;   // best bid = begin()
    std::map<Price, Qty>                 asks_;    // best ask = begin()

    // id -> where that order rests. The join between "an event names an order id"
    // and "which level to adjust."
    std::unordered_map<OrderId, RestingOrder> orders_;

    std::uint64_t skipped_cancel_gone_ = 0;
};

}  // namespace trading_sim
