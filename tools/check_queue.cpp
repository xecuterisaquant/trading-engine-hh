// check_queue <file.dbn>
//
// Checks QueuePosition on a real session against a second method that shares none of its logic. Simulated
// orders join at the best bid and ask, and one cent behind each, throughout the day. For each one the second
// method writes down every order resting at that price, then takes off whatever later cancels remove from
// those orders. The two counts must be equal after every event. Exits non-zero on any difference.
#include <cstdint>
#include <cstdio>
#include <deque>
#include <exception>
#include <unordered_map>

#include "trading_sim/dbn_reader.hpp"
#include "trading_sim/map_order_book.hpp"
#include "trading_sim/queue_position.hpp"

namespace ts = trading_sim;

constexpr std::uint64_t kJoinEvery = 2'000;   // events between batches of simulated orders
constexpr std::uint64_t kLifetime  = 50'000;  // events each one is followed for
constexpr ts::Price     kCent      = 10'000'000;

struct Resting {
    ts::Side  side;
    ts::Price price;
    ts::Qty   qty;
};

struct Simulated {
    ts::QueuePosition position;
    std::unordered_map<ts::OrderId, ts::Qty> ahead;
    std::uint64_t ahead_total;
    std::uint64_t ends;
};

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <file.dbn>\n", argv[0]);
        return 2;
    }
    try {
        ts::MmapDbnReader reader(argv[1]);
        ts::MapOrderBook book;
        std::unordered_map<ts::OrderId, Resting> resting;
        std::deque<Simulated> live;
        std::uint64_t events = 0, joined = 0, reached_front = 0, comparisons = 0, wrong = 0;

        const auto join = [&](ts::Side side, ts::Price price) {
            Simulated s{ts::QueuePosition(book, side, price), {}, 0, events + kLifetime};
            for (const auto& [id, order] : resting) {
                if (order.side == side && order.price == price) {
                    s.ahead.emplace(id, order.qty);
                    s.ahead_total += order.qty;
                }
            }
            live.push_back(std::move(s));
            ++joined;
        };

        while (const auto e = reader.next()) {
            const ts::Removal removal = book.apply(*e);
            ++events;

            if (e->action == ts::Action::Modify) {
                std::fprintf(stderr, "check_queue: modify events are not supported by the second method\n");
                return 1;
            }
            if (e->action == ts::Action::Clear) {
                resting.clear();
                live.clear();
            } else if (e->action == ts::Action::Add) {
                resting[e->order_id] = {e->side, e->price, e->size};
            } else if (e->action == ts::Action::Cancel) {
                if (const auto it = resting.find(e->order_id); it != resting.end()) {
                    it->second.qty -= e->size;
                    if (it->second.qty == 0) resting.erase(it);
                }
            }

            for (Simulated& s : live) {
                s.position.update(removal);
                if (e->action == ts::Action::Cancel) {
                    if (const auto it = s.ahead.find(e->order_id); it != s.ahead.end()) {
                        it->second -= e->size;
                        s.ahead_total -= e->size;
                    }
                }
                ++comparisons;
                if (s.position.shares_ahead() != s.ahead_total) ++wrong;
            }
            while (!live.empty() && live.front().ends <= events) {
                if (live.front().ahead_total == 0) ++reached_front;
                live.pop_front();
            }

            if (events % kJoinEvery == 0) {
                if (const auto bid = book.best(ts::Side::Bid)) {
                    join(ts::Side::Bid, bid->price);
                    join(ts::Side::Bid, bid->price - kCent);
                }
                if (const auto ask = book.best(ts::Side::Ask)) {
                    join(ts::Side::Ask, ask->price);
                    join(ts::Side::Ask, ask->price + kCent);
                }
            }
        }

        std::printf("events           : %llu\n", static_cast<unsigned long long>(events));
        std::printf("simulated orders : %llu (%llu reached the front)\n",
                    static_cast<unsigned long long>(joined),
                    static_cast<unsigned long long>(reached_front));
        std::printf("comparisons      : %llu (%llu differ)\n",
                    static_cast<unsigned long long>(comparisons),
                    static_cast<unsigned long long>(wrong));
        const bool ok = !reader.failed() && comparisons > 0 && wrong == 0;
        std::printf("RESULT: %s\n", ok ? "PASS" : "FAIL");
        return ok ? 0 : 1;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "check_queue error: %s\n", ex.what());
        return 1;
    }
}
