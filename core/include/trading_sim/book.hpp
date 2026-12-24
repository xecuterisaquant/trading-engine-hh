#pragma once
// EXPERIMENTAL, not validated. Use MapOrderBook (map_order_book.hpp).
//
// A faster order book that keeps the 128 price levels nearest the best price in a fixed array per side
// (ADR 0010, 0011, 0025). Finding the best price and changing a level take constant time without
// allocating. A level's slot depends only on its price, so moving the window copies nothing; it clears
// the slots that left.
//
// Known gap: levels outside the window are dropped, not kept. When the window moves back over one, its
// cancel removes shares that are not there and an assertion fails. tools/diff_book reaches this early in a
// real session. The fix is to park those levels in an ordered map.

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

// Price in whole ticks.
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

    // The order of these checks matters: an empty side has no valid window to compare against.
    void apply_add(Tick t, Qty q){
        if (empty_side()) {
            slide(anchor(t));
            add(t, q);
            return;
        }
        if (is_deep(t)) {                // the known gap: this level is lost
            ++dropped_deep_;
            return;
        }
        if (!in_window(t)){              // a new best price beyond the window
            slide(anchor(t));
        }
        add(t,q);
    }

    void apply_cancel(Tick t, Qty q){
        if (!in_window(t)){
            ++cancel_gone_;
            return;
        }
        cancel(t,q);
        // If this emptied the best level, the next one may be outside the window. An empty side is left
        // alone; the next add places the window.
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

    // Centre the window on the best price (ADR 0026).
    Tick anchor(Tick touch) const {
        return (touch - (N/2 - 1));
    }
    // Worse than every price in the window: below it for bids, above it for asks.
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

// Bids and asks are different types, so events are routed with an if and not a shared reference.
class Book {
    RingSide<Side::Bid> bid_;
    RingSide<Side::Ask> ask_;
public:
    // No default: an unhandled new Action should fail the build.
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

    std::optional<TopOfBook> best(Side s) const{
        return s == Side::Bid ? bid_.best() : ask_.best();
    }
    // Both are zero only when no level was lost.
    std::uint64_t dropped_deep() const {
        return bid_.dropped_deep() + ask_.dropped_deep();
    }
    std::uint64_t cancel_gone()  const {
        return bid_.cancel_gone()  + ask_.cancel_gone();
    }
};

}  // namespace trading_sim
