#pragma once
#include <cstdint>
#include <cassert>
#include <functional>   // std::greater<>
#include <limits>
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

// Side and price are kept because orders are looked up by id alone.
struct RestingOrder {
    Side  side;
    Price price;
    Qty   qty;
    std::uint64_t arrival;  // place in time: lower joined its price earlier
};

// Shares that left their place in a line when an event was applied. Zero shares if none did.
struct Removal {
    Side  side = Side::None;
    Price price = 0;
    std::uint64_t arrival = 0;
    Qty   shares = 0;
    std::uint64_t event = 0;  // which event: apply numbers them from 1, so older ones can be recognised
};

class MapOrderBook {
public:
    // Returns the shares that left their place in a line, for QueuePosition and SimulatedOrder.
    Removal apply(const Event& e){
        Removal removal = change(e);
        removal.event = ++events_;
        return removal;
    }

    void add(OrderId id, Side side, Price price, Qty qty){
        if (side != Side::Bid && side != Side::Ask) reject(id, "added without a side");
        if (qty == 0) reject(id, "added with no shares");
        require_fits(id, shares_at(side, price), qty);
        if (!orders_.try_emplace(id, RestingOrder{side, price, qty, next_arrival_}).second) {
            reject(id, "added twice");
        }
        ++next_arrival_;
        if (side == Side::Bid){
            bids_[price] += qty;
        }
        else{
            asks_[price] += qty;
        }
    }

    // Remove `size` shares from an order, which may be only part of it. An unknown order is counted, not
    // an error: when a file starts mid-session the order may predate it (ADR 0024).
    Removal cancel(OrderId id, Qty size){
        auto it = orders_.find(id);
        if (it == orders_.end()) {
            ++skipped_unknown_;
            return {};
        }
        RestingOrder& o = it->second;
        if (size > o.qty) {
            reject(id, "cancel of " + std::to_string(size) + " shares, but only "
                       + std::to_string(o.qty) + " rest");
        }
        const Removal removed{o.side, o.price, o.arrival, size};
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
        return removed;
    }

    // Set an order's price and size to new values. A smaller size at the same price keeps the order's place
    // in line; a new price or a larger size sends it to the back (ADR 0014).
    Removal modify(OrderId id, Qty new_qty, Price new_price){
        auto it = orders_.find(id);
        if (it == orders_.end()) {
            ++skipped_unknown_;
            return {};
        }
        if (new_qty == 0) reject(id, "modified to no shares");
        RestingOrder& o = it->second;
        const Qty own = new_price == o.price ? o.qty : 0;
        require_fits(id, shares_at(o.side, new_price) - own, new_qty);
        const bool keeps_place = new_price == o.price && new_qty <= o.qty;
        const Removal removed{o.side, o.price, o.arrival, keeps_place ? o.qty - new_qty : o.qty};
        if (!keeps_place) o.arrival = next_arrival_++;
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
        return removed;
    }

    // nullopt when the side is empty.
    std::optional<TopOfBook> best(Side side) const {
        require_side(side);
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

    // Total shares resting at one price; zero if there are none.
    Qty shares_at(Side side, Price price) const {
        require_side(side);
        if (side == Side::Bid) {
            const auto level = bids_.find(price);
            return level == bids_.end() ? 0 : level->second;
        }
        const auto level = asks_.find(price);
        return level == asks_.end() ? 0 : level->second;
    }

    // The arrival number the next order will get. Every order now in the book has a lower one.
    std::uint64_t next_arrival() const noexcept { return next_arrival_; }

    // How many events have been applied.
    std::uint64_t events() const noexcept { return events_; }

    // Cancels and modifies for unknown orders. Zero over a complete session.
    std::uint64_t skipped_unknown() const noexcept { return skipped_unknown_; }

    void clear(){
        bids_.clear();
        asks_.clear();
        orders_.clear();
    }

private:
    // Fill and Trade report an execution; the paired Cancel is what removes the shares (ADR 0024).
    // No default: an unhandled new Action should fail the build.
    Removal change(const Event& e) {
        switch (e.action){
            case Action::Add:
                add(e.order_id, e.side, e.price, e.size);
                break;

            case Action::Cancel:
                return cancel(e.order_id, e.size);

            case Action::Fill:
                break;

            case Action::Modify:
                return modify(e.order_id, e.size, e.price);

            case Action::Trade:
                break;
            case Action::Clear:
                clear();
                break;
        }
        return {};
    }

    [[noreturn]] static void reject(OrderId id, const std::string& why) {
        throw std::runtime_error("MapOrderBook: order " + std::to_string(id) + ": " + why);
    }

    // A level total that wrapped round would erase the level while orders still rest there.
    static void require_fits(OrderId id, Qty resting, Qty added) {
        if (added > std::numeric_limits<Qty>::max() - resting) reject(id, "level total too large");
    }

    static void require_side(Side side) {
        if (side != Side::Bid && side != Side::Ask) {
            throw std::invalid_argument("MapOrderBook: side must be Bid or Ask");
        }
    }

    // Each side is sorted so that begin() is its best price.
    std::map<Price, Qty, std::greater<>> bids_;
    std::map<Price, Qty>                 asks_;

    std::unordered_map<OrderId, RestingOrder> orders_;

    std::uint64_t next_arrival_ = 0;
    std::uint64_t events_ = 0;
    std::uint64_t skipped_unknown_ = 0;
};

}
