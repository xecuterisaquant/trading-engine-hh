// Fills of a simulated order (simulated_order.hpp, ADR 0030). Hand-worked examples; each failing check has
// its own exit code.
#include <stdexcept>

#include "trading_sim/map_order_book.hpp"
#include "trading_sim/simulated_order.hpp"

namespace ts = trading_sim;
using ts::Action;
using ts::FillReason;
using ts::Side;

namespace {

struct Market {
    ts::MapOrderBook book;

    ts::Removal apply(const ts::Event& e) { return book.apply(e); }
    void add(Side side, ts::OrderId id, ts::Price price, ts::Qty size) { apply(event(Action::Add, side, id, price, size)); }

    static ts::Event event(Action action, Side side, ts::OrderId id, ts::Price price, ts::Qty size) {
        ts::Event e{};
        e.action = action;
        e.side = side;
        e.order_id = id;
        e.price = price;
        e.size = size;
        return e;
    }

    // Apply one event and return what our order fills.
    ts::SimulatedFill send(ts::SimulatedOrder& us, Action action, Side side, ts::OrderId id, ts::Price price,
                           ts::Qty size) {
        const ts::Event e = event(action, side, id, price, size);
        return us.update(e, apply(e));
    }

    // A real order trades: the feed sends a Fill, then the Cancel that removes the shares.
    ts::SimulatedFill trade(ts::SimulatedOrder& us, Side side, ts::OrderId id, ts::Price price, ts::Qty size) {
        const ts::SimulatedFill fill = send(us, Action::Fill, side, id, price, size);
        if (send(us, Action::Cancel, side, id, price, size).shares != 0) throw std::logic_error("filled on a cancel");
        return fill;
    }
};

bool is(const ts::SimulatedFill& fill, ts::Qty shares, FillReason reason) {
    return fill.shares == shares && fill.reason == reason;
}

template <typename Action>
bool throws_invalid(Action action) {
    try {
        action();
        return false;
    } catch (const std::invalid_argument&) {
        return true;
    }
}

}  // namespace

int main() {
    {   // 100 ahead, we want 200, 250 are sold at our price: 100 go to the order ahead, 150 to us.
        Market m;
        m.add(Side::Bid, 1, 1000, 100);
        ts::SimulatedOrder us(m.book, Side::Bid, 1000, 200);
        m.apply(Market::event(Action::Add, Side::Bid, 2, 1000, 400));
        if (!is(m.trade(us, Side::Bid, 1, 1000, 100), 0, FillReason::None)) return 1;
        if (!is(m.trade(us, Side::Bid, 2, 1000, 150), 150, FillReason::AtOurPrice)) return 2;
        if (us.remaining() != 50 || !us.open()) return 3;
        // The next trade is larger than what we still want.
        if (!is(m.trade(us, Side::Bid, 2, 1000, 90), 50, FillReason::AtOurPrice)) return 4;
        if (us.remaining() != 0 || us.open()) return 5;
        if (!is(m.trade(us, Side::Bid, 2, 1000, 10), 0, FillReason::None)) return 6;
    }
    {   // 300 ahead, nobody behind, we want 100, 350 are sold: the last 50 trade one level down.
        Market m;
        m.add(Side::Bid, 1, 1000, 300);
        m.add(Side::Bid, 2, 999, 500);
        ts::SimulatedOrder us(m.book, Side::Bid, 1000, 100);
        if (!is(m.trade(us, Side::Bid, 1, 1000, 300), 0, FillReason::None)) return 7;
        if (!is(m.trade(us, Side::Bid, 2, 999, 50), 50, FillReason::ThroughOurPrice)) return 8;
        if (us.remaining() != 50) return 9;
    }
    {   // An order behind us trades while someone is still ahead: that does not show we would have traded.
        Market m;
        m.add(Side::Bid, 1, 1000, 100);
        ts::SimulatedOrder us(m.book, Side::Bid, 1000, 200);
        m.apply(Market::event(Action::Add, Side::Bid, 2, 1000, 400));
        if (!is(m.trade(us, Side::Bid, 2, 1000, 150), 0, FillReason::None)) return 10;
        if (us.shares_ahead() != 100) return 11;
    }
    {   // A real seller comes to rest at our bid, and another below it. We take what each one has.
        Market m;
        ts::SimulatedOrder us(m.book, Side::Bid, 1000, 200);
        if (!is(m.send(us, Action::Add, Side::Ask, 1, 1001, 70), 0, FillReason::None)) return 12;
        if (!is(m.send(us, Action::Add, Side::Ask, 2, 1000, 80), 80, FillReason::RestingOpposite)) return 13;
        if (!is(m.send(us, Action::Add, Side::Ask, 3, 999, 30), 30, FillReason::RestingOpposite)) return 14;
        if (us.remaining() != 90) return 15;
        // Trades against those sellers are not trades on our side.
        if (!is(m.trade(us, Side::Ask, 2, 1000, 80), 0, FillReason::None)) return 16;
    }
    {   // The same rules for an ask, with the prices the other way round.
        Market m;
        m.add(Side::Ask, 1, 1000, 100);
        m.add(Side::Ask, 2, 1001, 100);
        ts::SimulatedOrder us(m.book, Side::Ask, 1000, 200);
        m.apply(Market::event(Action::Add, Side::Ask, 3, 1000, 100));
        if (!is(m.trade(us, Side::Ask, 1, 1000, 100), 0, FillReason::None)) return 17;
        if (!is(m.trade(us, Side::Ask, 3, 1000, 20), 20, FillReason::AtOurPrice)) return 18;
        if (!is(m.trade(us, Side::Ask, 2, 1001, 30), 30, FillReason::ThroughOurPrice)) return 19;
        if (!is(m.send(us, Action::Add, Side::Bid, 4, 999, 40), 0, FillReason::None)) return 20;
        if (!is(m.send(us, Action::Add, Side::Bid, 5, 1000, 40), 40, FillReason::RestingOpposite)) return 21;
        if (!is(m.send(us, Action::Add, Side::Bid, 6, 1001, 5), 5, FillReason::RestingOpposite)) return 22;
    }
    {   // Trades at a better price, trade reports and new orders on our side do not fill us.
        Market m;
        m.add(Side::Bid, 1, 1001, 100);
        ts::SimulatedOrder us(m.book, Side::Bid, 1000, 200);
        if (!is(m.trade(us, Side::Bid, 1, 1001, 50), 0, FillReason::None)) return 23;
        if (!is(m.send(us, Action::Trade, Side::Ask, 0, 1000, 50), 0, FillReason::None)) return 24;
        if (!is(m.send(us, Action::Trade, Side::Bid, 0, 999, 50), 0, FillReason::None)) return 25;
        if (!is(m.send(us, Action::Add, Side::Bid, 2, 1000, 50), 0, FillReason::None)) return 26;
        if (!is(m.send(us, Action::Add, Side::Bid, 3, 999, 50), 0, FillReason::None)) return 27;
    }
    {   // A trade without a side was against a hidden order. At a worse price it would have reached us first.
        Market m;
        m.add(Side::Bid, 1, 1000, 10);
        ts::SimulatedOrder us(m.book, Side::Bid, 1000, 200);
        if (!is(m.send(us, Action::Trade, Side::None, 0, 999, 50), 0, FillReason::None)) return 41;  // 10 ahead
        m.send(us, Action::Cancel, Side::Bid, 1, 1000, 10);
        if (!is(m.send(us, Action::Trade, Side::None, 0, 1001, 50), 0, FillReason::None)) return 42;
        if (!is(m.send(us, Action::Trade, Side::None, 0, 1000, 50), 0, FillReason::None)) return 43;
        if (!is(m.send(us, Action::Trade, Side::None, 0, 999, 50), 50, FillReason::ThroughOurPrice)) return 44;
        ts::SimulatedOrder ask(m.book, Side::Ask, 1005, 200);
        if (!is(m.send(ask, Action::Trade, Side::None, 0, 1004, 50), 0, FillReason::None)) return 45;
        if (!is(m.send(ask, Action::Trade, Side::None, 0, 1006, 50), 50, FillReason::ThroughOurPrice)) return 46;
    }
    {   // One sell takes the order ahead of us, then reaches a hidden order below. We fill once, for what we still want.
        Market m;
        m.add(Side::Bid, 1, 1000, 100);
        ts::SimulatedOrder us(m.book, Side::Bid, 1000, 30);
        if (!is(m.trade(us, Side::Bid, 1, 1000, 100), 0, FillReason::None)) return 47;
        if (!is(m.send(us, Action::Trade, Side::None, 0, 999, 50), 30, FillReason::ThroughOurPrice)) return 48;
        if (us.open() || !is(m.send(us, Action::Trade, Side::None, 0, 999, 50), 0, FillReason::None)) return 49;
    }
    {   // An auction fills us from the displayed order and again from its total, a known limit (ADR 0030).
        Market m;
        m.add(Side::Bid, 1, 999, 40);
        ts::SimulatedOrder us(m.book, Side::Bid, 1000, 500);
        if (!is(m.trade(us, Side::Bid, 1, 999, 40), 40, FillReason::ThroughOurPrice)) return 50;
        if (!is(m.send(us, Action::Trade, Side::None, 0, 999, 100), 100, FillReason::ThroughOurPrice)) return 51;
    }
    {   // A Clear wipes the line we were in, so the order ends with its shares unfilled.
        Market m;
        ts::SimulatedOrder us(m.book, Side::Bid, 1000, 200);
        m.send(us, Action::Clear, Side::None, 0, 0, 0);
        if (us.open() || us.remaining() != 200) return 28;
        if (!is(m.send(us, Action::Add, Side::Ask, 1, 1000, 80), 0, FillReason::None)) return 29;
    }
    {   // Events from before we joined cannot fill us, even if they are passed in afterwards.
        Market m;
        m.add(Side::Bid, 1, 999, 100);
        const ts::Event trade = Market::event(Action::Fill, Side::Bid, 1, 999, 100);
        const ts::Removal removal = m.apply(trade);
        ts::SimulatedOrder us(m.book, Side::Bid, 1000, 200);
        if (!is(us.update(trade, removal), 0, FillReason::None)) return 36;
        if (!is(m.send(us, Action::Fill, Side::Bid, 1, 999, 100), 100, FillReason::ThroughOurPrice)) return 37;
    }
    {   // Orders are independent: both of ours take the same 50 real shares (ADR 0030).
        Market m;
        ts::SimulatedOrder first(m.book, Side::Bid, 1000, 50);
        ts::SimulatedOrder second(m.book, Side::Bid, 1000, 50);
        const ts::Event sell = Market::event(Action::Add, Side::Ask, 1, 1000, 50);
        const ts::Removal removal = m.apply(sell);
        if (!is(first.update(sell, removal), 50, FillReason::RestingOpposite)) return 38;
        if (!is(second.update(sell, removal), 50, FillReason::RestingOpposite)) return 39;
    }
    {   // An opposite order that moves to our price with a modify is ignored (a stated limit).
        Market m;
        m.add(Side::Ask, 1, 1001, 80);
        ts::SimulatedOrder us(m.book, Side::Bid, 1000, 200);
        if (!is(m.send(us, Action::Modify, Side::Ask, 1, 1000, 80), 0, FillReason::None)) return 40;
    }
    {   // Only passive orders with a side and a size.
        Market m;
        m.add(Side::Bid, 1, 1000, 100);
        m.add(Side::Ask, 2, 1002, 100);
        if (!throws_invalid([&] { ts::SimulatedOrder(m.book, Side::Bid, 1002, 10); })) return 30;
        if (!throws_invalid([&] { ts::SimulatedOrder(m.book, Side::Bid, 1003, 10); })) return 31;
        if (!throws_invalid([&] { ts::SimulatedOrder(m.book, Side::Ask, 1000, 10); })) return 32;
        if (!throws_invalid([&] { ts::SimulatedOrder(m.book, Side::Bid, 1001, 0); })) return 33;
        if (!throws_invalid([&] { ts::SimulatedOrder(m.book, Side::None, 1001, 10); })) return 34;
        ts::SimulatedOrder inside(m.book, Side::Bid, 1001, 10);
        if (inside.shares_ahead() != 0) return 35;
    }
    return 0;
}
