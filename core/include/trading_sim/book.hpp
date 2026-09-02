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
// STATUS (2026-09-01) — WORK IN PROGRESS, not yet validated:
//   * Built: the aggregate core — construct, add/cancel, best(), slide + base!=0
//     rotate (Units 1-4). Guaranteed only by the hand-written unit tests in
//     tests/cpp/test_book.cpp. The DIFFERENTIAL TEST above is the correctness
//     PLAN; it has NOT been wired yet, so nothing here is "proven against the
//     oracle" today.
//   * Known lossy branch: a gap >= N slide does a FULL RESET (level_ = {}; occ_ =
//     {}) — it DROPS every resting order rather than parking the non-empty
//     vacated levels. The overflow map + far-jump re-anchor that fix this are
//     Unit 5 (deferred). Correct for near-touch replay; lossy across a large gap.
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
            level_ = {};
            occ_  = {};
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

private:
    static constexpr Tick MASK = N - 1;
    Tick base_ = 0;
    std::array<Qty, N> level_ = {};
    std::array<std::uint64_t, N/64> occ_ = {};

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
};

}  // namespace trading_sim