#pragma once

#include <cstdint>
#include <stdexcept>

#include "trading_sim/event.hpp"
#include "trading_sim/map_order_book.hpp"

namespace trading_sim {

// How many displayed shares are ahead of a simulated order that joined the back of the line at one price.
//
//   QueuePosition us(book, Side::Bid, price);      // join
//   us.update(book.apply(event));                  // for every later event
//
// The starting count already includes every event the book has applied, so those are ignored if they are passed
// in later. Counting one again would put us too far forward.
//
// Orders that arrived before ours are ahead, so shares they lose move us up. Anything that arrives later is
// behind us and never matters (ADR 0029).
//
// The simulated order is not in the book, and hidden orders are not in the feed. After a Clear event the line
// no longer exists and the position must be discarded.
class QueuePosition {
public:
    QueuePosition(const MapOrderBook& book, Side side, Price price)
        : side_(side), price_(price), arrival_(book.next_arrival()), joined_after_(book.events()),
          ahead_(book.shares_at(side, price)) {}

    void update(const Removal& removal) {
        if (is_before_join(removal)) return;
        if (removal.side != side_ || removal.price != price_ || removal.arrival >= arrival_) return;
        if (removal.shares > ahead_) {
            throw std::logic_error("QueuePosition: more shares removed than were ahead; wrong book?");
        }
        ahead_ -= removal.shares;
    }

    [[nodiscard]] Qty shares_ahead() const noexcept { return ahead_; }
    [[nodiscard]] bool is_before_join(const Removal& removal) const noexcept { return removal.event <= joined_after_; }

private:
    Side          side_;
    Price         price_;
    std::uint64_t arrival_;
    std::uint64_t joined_after_;  // events the book had applied when we joined
    Qty           ahead_;
};

}  // namespace trading_sim
