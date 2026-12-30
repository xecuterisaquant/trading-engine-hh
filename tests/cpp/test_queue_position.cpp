// Queue position: shares ahead of a simulated order (queue_position.hpp). Hand-worked examples;
// tools/check_fills compares the same count with a separate method on real data.
#include <stdexcept>

#include "trading_sim/map_order_book.hpp"
#include "trading_sim/queue_position.hpp"

namespace ts = trading_sim;
using ts::Action;
using ts::Side;

namespace {

ts::Event event(Action action, Side side, ts::OrderId id, ts::Price price, ts::Qty size) {
    ts::Event e{};
    e.action = action;
    e.side = side;
    e.order_id = id;
    e.price = price;
    e.size = size;
    return e;
}

// A book with order 1 (300 shares), then order 2 (200 shares), then us, all bidding 1000.
struct Line {
    ts::MapOrderBook book;
    ts::QueuePosition us;

    Line() : us(joined()) {}

    // Apply one event and return the shares ahead of us afterwards.
    ts::Qty after(const ts::Event& e) {
        us.update(book.apply(e));
        return us.shares_ahead();
    }

private:
    ts::QueuePosition joined() {
        book.apply(event(Action::Add, Side::Bid, 1, 1000, 300));
        book.apply(event(Action::Add, Side::Bid, 2, 1000, 200));
        return {book, Side::Bid, 1000};
    }
};

}  // namespace

int main() {
    {   // The worked example: a cancel ahead, an order joining behind, then a trade at the front.
        Line line;
        if (line.us.shares_ahead() != 500) return 1;
        if (line.after(event(Action::Cancel, Side::Bid, 2, 1000, 50)) != 450) return 2;
        if (line.after(event(Action::Add, Side::Bid, 3, 1000, 400)) != 450) return 3;
        // A trade arrives as T, F and C. Only C takes shares away, so 300 is counted once.
        if (line.after(event(Action::Trade, Side::Ask, 0, 1000, 300)) != 450) return 4;
        if (line.after(event(Action::Fill, Side::Bid, 1, 1000, 300)) != 450) return 5;
        if (line.after(event(Action::Cancel, Side::Bid, 1, 1000, 300)) != 150) return 6;
        // What a price total cannot show: this cancel is behind us.
        if (line.after(event(Action::Cancel, Side::Bid, 3, 1000, 50)) != 150) return 7;
        if (line.after(event(Action::Cancel, Side::Bid, 2, 1000, 150)) != 0) return 8;
        // The rest of the line is behind us.
        if (line.after(event(Action::Cancel, Side::Bid, 3, 1000, 350)) != 0) return 9;
    }
    {   // Other prices and the other side do not matter, and neither do orders the book never saw.
        Line line;
        line.after(event(Action::Add, Side::Bid, 4, 999, 70));
        line.after(event(Action::Add, Side::Ask, 5, 1001, 80));
        ts::QueuePosition lower(line.book, Side::Bid, 999);
        ts::QueuePosition ask(line.book, Side::Ask, 1001);
        if (lower.shares_ahead() != 70 || ask.shares_ahead() != 80) return 10;
        const ts::Removal removal = line.book.apply(event(Action::Cancel, Side::Bid, 4, 999, 70));
        line.us.update(removal);
        lower.update(removal);
        ask.update(removal);
        if (line.us.shares_ahead() != 500 || lower.shares_ahead() != 0) return 11;
        if (ask.shares_ahead() != 80) return 12;
        if (line.after(event(Action::Cancel, Side::Bid, 99, 1000, 10)) != 500) return 13;
    }
    {   // An order that arrived before us but rests elsewhere is not ahead of us.
        ts::MapOrderBook book;
        book.apply(event(Action::Add, Side::Bid, 1, 999, 70));
        book.apply(event(Action::Add, Side::Ask, 2, 1001, 80));
        book.apply(event(Action::Add, Side::Bid, 3, 1000, 100));
        ts::QueuePosition us(book, Side::Bid, 1000);
        us.update(book.apply(event(Action::Cancel, Side::Bid, 1, 999, 70)));
        if (us.shares_ahead() != 100) return 25;
        us.update({Side::Ask, 1000, 0, 80, book.events() + 1});
        if (us.shares_ahead() != 100) return 26;
    }
    {   // Alone at a new price, nobody is ahead, and later orders stay behind.
        ts::MapOrderBook book;
        ts::QueuePosition us(book, Side::Ask, 1002);
        if (us.shares_ahead() != 0) return 14;
        us.update(book.apply(event(Action::Add, Side::Ask, 1, 1002, 10)));
        us.update(book.apply(event(Action::Cancel, Side::Ask, 1, 1002, 10)));
        if (us.shares_ahead() != 0) return 15;
    }
    {   // Modify (ADR 0014): a smaller size keeps the order's place.
        Line line;
        if (line.after(event(Action::Modify, Side::Bid, 1, 1000, 100)) != 300) return 16;
        if (line.after(event(Action::Cancel, Side::Bid, 1, 1000, 100)) != 200) return 17;
    }
    {   // A larger size loses the order's place, so all of it goes behind us.
        Line line;
        if (line.after(event(Action::Modify, Side::Bid, 1, 1000, 400)) != 200) return 18;
        if (line.after(event(Action::Cancel, Side::Bid, 1, 1000, 400)) != 200) return 19;
    }
    {   // Moving away and coming back also loses it.
        Line line;
        if (line.after(event(Action::Modify, Side::Bid, 2, 999, 200)) != 300) return 20;
        if (line.after(event(Action::Modify, Side::Bid, 2, 1000, 200)) != 300) return 21;
        if (line.after(event(Action::Cancel, Side::Bid, 2, 1000, 200)) != 300) return 22;
    }
    {   // More removed from ahead of us than was there: the caller mixed up books. Never wrap around.
        Line line;
        try {
            line.us.update({Side::Bid, 1000, 0, 501, line.book.events() + 1});
            return 23;
        } catch (const std::logic_error&) {
            if (line.us.shares_ahead() != 500) return 24;
        }
    }
    {   // A position needs a side.
        Line line;
        try {
            ts::QueuePosition us(line.book, Side::None, 1000);
            return 27;
        } catch (const std::invalid_argument&) {
        }
    }
    {   // A modify that changes nothing keeps the order's place.
        Line line;
        if (line.after(event(Action::Modify, Side::Bid, 1, 1000, 300)) != 500) return 28;
        if (line.after(event(Action::Cancel, Side::Bid, 1, 1000, 300)) != 200) return 29;
    }
    {   // The event the book applied just before we joined is already in our count.
        Line line;
        const ts::Removal removal = line.book.apply(event(Action::Cancel, Side::Bid, 1, 1000, 50));
        ts::QueuePosition late(line.book, Side::Bid, 1000);
        late.update(removal);
        if (late.shares_ahead() != 450) return 31;
        line.us.update(removal);
        if (line.us.shares_ahead() != 450) return 32;
    }
    {   // Arrival numbers are never reused, even after a Clear.
        Line line;
        const auto before = line.book.next_arrival();
        line.book.apply(event(Action::Clear, Side::None, 0, 0, 0));
        if (line.book.next_arrival() < before) return 30;
    }
    return 0;
}
