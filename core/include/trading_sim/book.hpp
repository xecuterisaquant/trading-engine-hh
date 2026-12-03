#pragma once
// ===========================================================================
// Book — the fast, cache-conscious limit order book (the "fast book").
//
// Counterpart to MapOrderBook (map_order_book.hpp), the slow-but-obviously-
// correct oracle. Where the oracle uses two std::maps, this uses a per-side
// windowed ring buffer of contiguous price levels (ADR 0010, 0011) so the hot
// operations — best bid/ask, add, cancel — are O(1) with no heap traffic on the
// hot path. Correctness is proven by DIFFERENTIAL TEST against the oracle: feed
// both the same event stream, assert their top-of-book agrees at every step
// (ADR 0013).
//
// Built AGGREGATE first: a slot holds a level's total qty, exactly what the
// oracle exposes. That isolates the windowing machinery — the subtle part, where
// ADR 0010 warns the bugs live — so a red differential test points at the slide
// logic, not at an intrusive-list pool. The per-level FIFO + order-id map
// (ADR 0012), needed for queue-position fills, layers in later (Phase 4), when
// the oracle grows per-order awareness to validate it.
//
// The window (ADR 0010, 0025): each side is N = 128 contiguous ticks around the
// touch. A slot's address depends on the TICK ALONE — `slot = tick & (N-1)` — so
// sliding relocates nothing; `base` only range-checks which ticks are currently
// live. A slide advances `base` and clears the slots that scrolled off: O(levels
// vacated), with circular reuse falling out of the mask for free.
//
// STATUS (2026-09-02) — WORK IN PROGRESS, not yet validated:
//   * Built: the aggregate core (Units 1-4: construct, add/cancel, best(), slide +
//     base!=0 rotate) AND the event-apply driver — apply_add / apply_cancel on
//     RingSide, plus the Book wrapper that routes an Event to the correct side. All
//     hand-written; the driver's window policy is grounded in calibrate_slide + the
//     ADR 0026 centering rule.
//   * The DIFFERENTIAL TEST (examples/diff_book.cpp, ADR 0013) is now WIRED and RUNS
//     against the golden-validated oracle — but the fast book is NOT yet validated.
//     It aborts early (event ~598 of the 2026-05-11 session) on assert(q <= level_[s])
//     in cancel(). That abort is the KNOWN lossiness below surfacing, not a driver bug.
//   * Known lossy branch (the reason it aborts): there is NO overflow map yet. A tick
//     outside the window is DROPPED — is_deep() adds are dropped-and-counted, and a
//     gap>=N slide FULL-RESETS (clear()), silently dropping every resting order. When
//     the window later slides back OVER a dropped tick, that order's Cancel lands
//     in-window and underflows the level -> the abort. Centering the touch (ADR 0026,
//     base = touch-63) makes this fire fast: it leaves only 63 ticks of depth room
//     below a bid, and MSFT swings deeper than that within the first minutes of trading.
//   * Unit 5 (NEXT): the overflow map + far-jump re-anchor that PARK vacated non-empty
//     levels instead of dropping them. Once orders stop being lost, the in-window
//     underflow can't occur and the differential test runs to completion.
// ===========================================================================

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <array>
#include <bit>
#include <utility>
#include <optional>
#include "trading_sim/event.hpp"   // Side, Event (and the price/size field types)

namespace trading_sim {

// Price / Qty / OrderId and TopOfBook come from event.hpp — the shared book
// vocabulary, so this book and the oracle compare like with like in the
// differential test. Only Tick is book-specific: a price quantized to whole
// ticks (ADR 0005/0010), the dense integer the ring indexes by.
using Tick = std::int64_t;   // price / TICK_SIZE — one tick per price level

template<Side S> class RingSide {
public:
    static constexpr Tick  N         = 128;
    static constexpr Price TICK_SIZE = 10'000'000;  
    static_assert(S == Side::Bid || S == Side::Ask, "a book side is Bid or Ask");  
    
    static Tick to_tick(Price p) {
        return p / TICK_SIZE;
    }
    
    static Price to_price(Tick t) { 
        return t * TICK_SIZE; 
    }
    
    bool in_window(Tick t) const {
        return base_ <= t && t < base_ + N;
    }
    
    std::size_t   slot_of(Tick t) const {
        assert(in_window(t));
        return static_cast<std::size_t>(t & MASK);
    }

    void add(Tick t, Qty q) {
        assert(in_window(t));
        std::size_t s = slot_of(t);
        level_[s] += q;
        occ_[ s >> 6 ] |= (std::uint64_t{1} << (s & 63));
    }

    void cancel(Tick t, Qty q) {
        assert(in_window(t));
        std::size_t s = slot_of(t);          
        assert(q <= level_[s]);              
        level_[s] -= q;
        if (level_[s] == 0){
            occ_[s >> 6] &= ~(std::uint64_t{1} << (s & 63));
        }
    }

    void slide(Tick new_base) {
        if (new_base == base_){
            return;
        }
        else if (std::abs(new_base - base_) >= N){
            clear();
            base_  = new_base;
        }
        else{
            if (new_base > base_) {
                clear_span(base_, new_base);
            } else {                  
                clear_span(new_base + N, base_ + N);
            }
            base_ = new_base;
        }
    }

    std::optional<TopOfBook> best() const {
        auto off_occ = rotated_occ();

        int off = 0;

        if constexpr (S == Side::Bid) {
            if (off_occ[1] != 0){
                off = 64 + (63 - std::countl_zero(off_occ[1]));
            }
            else if (off_occ[0] != 0){
                off = 63 - std::countl_zero(off_occ[0]);
            }
            else{
                return std::nullopt;
            }
        }
        else {
            if (off_occ[0] != 0){
                off = std::countr_zero(off_occ[0]);
            }
            else if (off_occ[1] != 0){
                off = 64 + std::countr_zero(off_occ[1]);
            }
            else{
                return std::nullopt;
            }
        }

        Tick tick = base_ + off;
        Price price = to_price(tick);
        Qty qty = level_[slot_of(tick)];
        return TopOfBook{price, qty};
    }

    std::uint64_t dropped_deep() const { 
        return dropped_deep_; 
    }

    std::uint64_t cancel_gone()  const { 
        return cancel_gone_; 
    }

    // Apply one aggregate ADD. Four cases — and the ORDER of the guards is load-bearing.
    void apply_add(Tick t, Qty q){
        if (empty_side()) {              // first order this side (or right after clear()):
            slide(anchor(t));            // base_ is stale, so deep-vs-leading can't be judged
            add(t, q);                   // yet. place the window on t, then add.
            return;
        }
        if (is_deep(t)) {                // past the window on the DEPTH side. No overflow map
            ++dropped_deep_;             // yet (Unit 5) -> we can't hold it: drop and count.
            return;                      // this is the correctness gap the diff test measures.
        }
        if (!in_window(t)){              // not deep, yet outside the window => a new touch past
            slide(anchor(t));            // the leading edge. re-anchor to admit it -- slide
        }                                // BEFORE add, or add() asserts on the triggering tick.
        add(t,q);                        // in-window now: deposit the qty.
    }

    // Apply one aggregate CANCEL.
    void apply_cancel(Tick t, Qty q){
        if (!in_window(t)){              // not in our window -- the order was dropped (deep /
            ++cancel_gone_;              // scroll-off) or pre-dates our view. tolerate + count,
            return;                      // like the oracle (ADR 0024); cancel() would assert.
        }
        cancel(t,q);
        // a cancel can strip the touch level, and the new touch may sit past the trailing
        // edge (a big gap down). keep the window on the touch. if the side emptied, best() is
        // nullopt -> leave it; the next add re-anchors via empty_side().
        auto top = best();
        if (top && !in_window(to_tick(top->price))) {
            slide(anchor(to_tick(top->price)));
        }
    }

    void clear() { 
        *this = RingSide{}; 
    }

private:
    static constexpr Tick MASK = N - 1;
    Tick base_ = 0;
    std::array<Qty, N> level_ = {};
    std::array<std::uint64_t, N/64> occ_ = {};

    std::uint64_t dropped_deep_ = 0;   
    std::uint64_t cancel_gone_  = 0;

    void clear_span(Tick lo, Tick hi) {
        for (Tick t = lo; t < hi; ++t) {
            std::size_t s = t & MASK;
            level_[s] = 0;
            occ_[s >> 6] &= ~(std::uint64_t{1} << (s & 63));
        }
    }

    std::array<std::uint64_t, 2> rotated_occ() const {
        unsigned r = static_cast<unsigned>(base_ & MASK);
        std::uint64_t lo = occ_[0];
        std::uint64_t hi = occ_[1];
        if (r >= 64) { 
            std::swap(lo, hi); 
            r -= 64; 
        }
        if (r == 0) return {lo, hi};
        else{
            std::uint64_t new_lo = (lo >> r) | (hi << (64 - r));
            std::uint64_t new_hi = (hi >> r) | (lo << (64 - r));
            return {new_lo, new_hi};
        }
    }

    // Where base_ lands so the window sits on the touch: ADR 0026 centers it (touch at
    // offset N/2-1), one rule both sides — the data is oscillatory, not trending, so there
    // is no directional-headroom bet to make.
    Tick anchor(Tick touch) const {
        return (touch - (N/2 - 1));
    }
    // A tick past the window on the DEPTH side — below a bid's base_, above an ask's top.
    // Distinct from a leading-edge overshoot (a new, better touch, which slide() admits);
    // this is a deep resting level that, without the Unit 5 overflow map, we have to drop.
    bool is_deep(Tick t) const {
        if constexpr (S == Side::Bid){
            return (t < base_);
        }
        else{
            return (t >= base_ + N);
        }
    }
    bool empty_side() const { 
        return !best().has_value(); 
    }
};

// The two-sided book: owns one ring per side (ADR 0011) and routes each Event to the
// right one. RingSide<Bid> and RingSide<Ask> are distinct TYPES, so the routing is a
// real if/else on e.side, not a ternary — nothing can hold "a ring" without committing
// to a side. apply() dispatches on action first (T/F/R carry side=N), then on side.
class Book {
    RingSide<Side::Bid> bid_;
    RingSide<Side::Ask> ask_;
public:
    // No default: — a scoped-enum switch that covers every action keeps the /W4 /WX
    // exhaustiveness check, so a future 7th Action left unhandled fails the build.
    void apply (const Event& e){
        switch (e.action) {
            case Action::Trade:              // tape only, no book change (ADR 0024)
                return;
            case Action::Fill:               // tape only; the paired C does the removal
                return;
            case Action::Clear:
                bid_.clear();
                ask_.clear();
                return;
            case Action::Add:
                if (e.side == Side::Bid) {
                    bid_.apply_add(RingSide<Side::Bid>::to_tick(e.price), e.size);
                }
                else{
                    ask_.apply_add(RingSide<Side::Ask>::to_tick(e.price), e.size);
                }                     
                return;
            case Action::Cancel:
                if (e.side == Side::Bid) {
                    bid_.apply_cancel(RingSide<Side::Bid>::to_tick(e.price), e.size);
                }
                else{
                    ask_.apply_cancel(RingSide<Side::Ask>::to_tick(e.price), e.size);
                } 
                return;
            case Action::Modify:
                assert(false && "no M in this feed");
                return;
        }
    }

    // Top of book for one side (ternary is fine here: both arms are optional<TopOfBook>).
    std::optional<TopOfBook> best(Side s) const{
        return s == Side::Bid ? bid_.best() : ask_.best();
    }
    // Observability: session totals of the two tolerated losses, summed over both sides.
    // dropped_deep = deep adds we couldn't hold (no overflow map); cancel_gone = cancels
    // of orders already gone from the window. Both are 0 once Unit 5 lands.
    std::uint64_t dropped_deep() const {
        return bid_.dropped_deep() + ask_.dropped_deep();
    }
    std::uint64_t cancel_gone()  const {
        return bid_.cancel_gone()  + ask_.cancel_gone();
    }
};

}  // namespace trading_sim