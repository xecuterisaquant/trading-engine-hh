#pragma once

#include <algorithm>
#include <cstdint>
#include <stdexcept>

#include "trading_sim/event.hpp"
#include "trading_sim/map_order_book.hpp"
#include "trading_sim/queue_position.hpp"

namespace trading_sim {

enum class FillReason : std::uint8_t {
    None,
    AtOurPrice,       // a trade happened at our price with nobody ahead of us
    ThroughOurPrice,  // a trade happened at a worse price, so it would have reached us first
    RestingOpposite,  // an opposite order came to rest at our price or better; less certain (ADR 0030)
};

struct SimulatedFill {
    Qty        shares = 0;  // always at our own price
    FillReason reason = FillReason::None;
};

// A passive limit order that was never in the real market, filled by what really happened around it.
//
//   SimulatedOrder order(book, Side::Bid, price, 200);            // join the back of the line
//   SimulatedFill fill = order.update(event, book.apply(event));  // for every later event
//
// It fills only when nobody is ahead of it, and one event never fills it for more shares than that event had.
// The real events are not changed, so nobody reacts to our order and the shares we take also trade in the
// real data. Orders do not know about each other: two of them can each take the same real shares (ADR 0030).
//
// One incoming order can cause several events. Join after the last of them (flags & 128), or the rest of a trade
// that was already under way will fill us.
class SimulatedOrder {
public:
    SimulatedOrder(const MapOrderBook& book, Side side, Price price, Qty size)
        : side_(side), price_(price), remaining_(size), line_(book, side, price) {
        if (size == 0) throw std::invalid_argument("SimulatedOrder: no shares");
        const auto opposite = book.best(side == Side::Bid ? Side::Ask : Side::Bid);
        if (opposite && (opposite->price == price || is_worse(opposite->price))) {
            throw std::invalid_argument("SimulatedOrder: would trade at once; only passive orders are simulated");
        }
    }

    // Pass every event the book applies, with the removal it returned.
    SimulatedFill update(const Event& event, const Removal& removal) {
        if (!open_ || line_.is_before_join(removal)) return {};
        if (event.action == Action::Clear) {
            open_ = false;
            return {};
        }
        line_.update(removal);
        const FillReason reason = reason_to_fill(event);
        if (reason == FillReason::None) return {};

        const Qty shares = std::min(remaining_, event.size);
        remaining_ -= shares;
        if (remaining_ == 0) open_ = false;
        return {shares, reason};
    }

    // False once the order is full, or after a Clear event wiped the line it was in.
    [[nodiscard]] bool open() const noexcept { return open_; }
    [[nodiscard]] Qty  remaining() const noexcept { return remaining_; }
    [[nodiscard]] Qty  shares_ahead() const noexcept { return line_.shares_ahead(); }

private:
    FillReason reason_to_fill(const Event& event) const noexcept {
        if (line_.shares_ahead() > 0) return FillReason::None;
        // A Fill names the resting order that traded, so its side is that order's side.
        if (event.action == Action::Fill && event.side == side_) {
            if (event.price == price_) return FillReason::AtOurPrice;
            if (is_worse(event.price)) return FillReason::ThroughOurPrice;
        }
        // A Trade without a side was against a hidden order, or is the total of an auction (a limit in ADR 0030).
        // Either way, someone accepted a worse price than ours.
        if (event.action == Action::Trade && event.side == Side::None && is_worse(event.price)) {
            return FillReason::ThroughOurPrice;
        }
        if (event.action == Action::Add && event.side != side_) {
            if (event.price == price_ || is_worse(event.price)) return FillReason::RestingOpposite;
        }
        return FillReason::None;
    }

    // Whether orders on our side at this price wait behind ours: lower for a bid, higher for an ask.
    bool is_worse(Price price) const noexcept { return side_ == Side::Bid ? price < price_ : price > price_; }

    Side          side_;
    Price         price_;
    Qty           remaining_;
    QueuePosition line_;
    bool          open_ = true;
};

}  // namespace trading_sim
