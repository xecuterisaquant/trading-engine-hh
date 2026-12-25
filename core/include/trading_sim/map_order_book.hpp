#pragma once
#include <cstdint>
#include <cassert>
#include <functional>   // std::greater<>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include "trading_sim/event.hpp"   // Action, Side, Event

// The reference order book: an ordered map of price levels per side, plus every live order by id.
// Simple on purpose. It matches Databento's own book at every settled moment of two full sessions
// (ADR 0027) and is what the faster book in book.hpp is tested against (ADR 0013).
//
// The feed reports what the exchange already did, so nothing is matched here; events are replayed.
//
// Invariant: each level's total equals the sum of the orders resting there. Every change updates both.
//
// An event that cannot be true of this book, such as cancelling more shares than an order has, throws
// std::runtime_error in every build and changes nothing (ADR 0028). The asserts only guard our own code.

namespace trading_sim {

// Side and price are kept because a cancel names only the order id.
struct RestingOrder {
    Side  side;
    Price price;
    Qty   qty;
};

class MapOrderBook {
public:
    // Fill and Trade report an execution; the paired Cancel is what removes the shares (ADR 0024).
    // No default: an unhandled new Action should fail the build.
    void apply(const Event& e){
        switch (e.action){
            case Action::Add:
                add(e.order_id, e.side, e.price, e.size);
                break;

            case Action::Cancel:
                cancel(e.order_id, e.size);
                break;

            case Action::Fill:
                break;

            case Action::Modify:
                modify(e.order_id, e.size, e.price);
                break;

            case Action::Trade:
                break;
            case Action::Clear:
                clear();
                break;
        }
    }

    void add(OrderId id, Side side, Price price, Qty qty){
        if (side != Side::Bid && side != Side::Ask) reject(id, "added without a side");
        if (qty == 0) reject(id, "added with no shares");
        if (!orders_.try_emplace(id, RestingOrder{side, price, qty}).second) reject(id, "added twice");
        if (side == Side::Bid){
            bids_[price] += qty;
        }
        else{
            asks_[price] += qty;
        }
    }

    // Remove `size` shares from an order, which may be only part of it. An unknown order is counted, not
    // an error: when a file starts mid-session the order may predate it (ADR 0024).
    void cancel(OrderId id, Qty size){
        auto it = orders_.find(id);
        if (it == orders_.end()) {
            ++skipped_unknown_;
            return;
        }
        RestingOrder& o = it->second;
        if (size > o.qty) {
            reject(id, "cancel of " + std::to_string(size) + " shares, but only "
                       + std::to_string(o.qty) + " rest");
        }
        o.qty -= size;
        if (o.side == Side::Bid) {
            auto lvl = bids_.find(o.price);
            assert(lvl != bids_.end() && lvl->second >= size);
            lvl->second -= size;
            if (lvl->second == 0) bids_.erase(lvl);
        }
        else{
            auto lvl = asks_.find(o.price);
            assert(lvl != asks_.end() && lvl->second >= size);
            lvl->second -= size;
            if (lvl->second == 0) asks_.erase(lvl);
        }
        if (o.qty == 0) orders_.erase(it);
    }

    // Set an order's price and size to new values. Queue priority (ADR 0014) does not show in a book that
    // keeps only level totals.
    void modify(OrderId id, Qty new_qty, Price new_price){
        auto it = orders_.find(id);
        if (it == orders_.end()) {
            ++skipped_unknown_;
            return;
        }
        if (new_qty == 0) reject(id, "modified to no shares");
        RestingOrder& o = it->second;
        if (o.side == Side::Bid) {
            auto lvl = bids_.find(o.price);
            if (new_price == o.price){
                assert(lvl->second >= o.qty);
                lvl->second = lvl->second - o.qty + new_qty;
                o.qty = new_qty;
            }
            else{
                assert(lvl->second >= o.qty);
                lvl->second -= o.qty;
                if (lvl->second == 0) bids_.erase(lvl);
                bids_[new_price] += new_qty;
                o.price = new_price;
                o.qty  = new_qty;
            }
        }
        else{
            auto lvl = asks_.find(o.price);
            if (new_price == o.price){
                assert(lvl->second >= o.qty);
                lvl->second = lvl->second - o.qty + new_qty;
                o.qty = new_qty;
            }
            else{
                assert(lvl->second >= o.qty);
                lvl->second -= o.qty;
                if (lvl->second == 0) asks_.erase(lvl);
                asks_[new_price] += new_qty;
                o.price = new_price;
                o.qty  = new_qty;
            }
        }
    }

    // nullopt when the side is empty.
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

    // Cancels and modifies for unknown orders. Zero over a complete session.
    std::uint64_t skipped_unknown() const noexcept { return skipped_unknown_; }

    void clear(){
        bids_.clear();
        asks_.clear();
        orders_.clear();
    }

private:
    [[noreturn]] static void reject(OrderId id, const std::string& why) {
        throw std::runtime_error("MapOrderBook: order " + std::to_string(id) + ": " + why);
    }

    // Each side is sorted so that begin() is its best price.
    std::map<Price, Qty, std::greater<>> bids_;
    std::map<Price, Qty>                 asks_;

    std::unordered_map<OrderId, RestingOrder> orders_;

    std::uint64_t skipped_unknown_ = 0;
};

}
