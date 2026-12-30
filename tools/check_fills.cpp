// check_fills <file.dbn> [events_to_follow]
//
// Checks QueuePosition and SimulatedOrder on a real session against a second method with its own bookkeeping.
// Simulated orders join at the best bid and ask, and one cent behind each, throughout the day. For each one the
// second method writes down every order ahead of it, takes off what later cancels remove, and applies the fill
// rules of ADR 0030 itself. The shares ahead and every fill must be equal. Exits non-zero on any difference, and
// on skipped records or unknown orders, since the counts are not meaningful then. A file that was cut short is not
// detected: the reader takes a partial last record as the end.
//
// Both methods use the same reader and the same rules and assume that only cancels remove shares (ADR 0029), so
// a mistake in any of those would not show up here.
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <exception>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>

#include "trading_sim/dbn_reader.hpp"
#include "trading_sim/map_order_book.hpp"
#include "trading_sim/queue_position.hpp"
#include "trading_sim/simulated_order.hpp"

namespace ts = trading_sim;

constexpr std::uint64_t kJoinEvery     = 2'000;   // events between batches of simulated orders
constexpr std::uint64_t kDefaultFollow = 50'000;  // events each one is followed for
constexpr ts::Price     kCent          = 10'000'000;
constexpr std::uint8_t  kLastInGroup   = 128;     // flag on the last event caused by one incoming order

struct Resting {
    ts::Side  side;
    ts::Price price;
    ts::Qty   qty;
};

// One simulated order as the second method sees it.
struct Expected {
    ts::Side  side;
    ts::Price price;
    ts::Qty   wanted;
    ts::Qty   remaining = wanted;
    ts::Qty   remaining_without_resting = wanted;  // had RestingOpposite fills not counted
    std::unordered_map<ts::OrderId, ts::Qty> ahead = {};
    std::uint64_t ahead_total = 0;

    ts::SimulatedFill on(const ts::Event& e) {
        if (e.action == ts::Action::Cancel) {
            if (const auto it = ahead.find(e.order_id); it != ahead.end()) {
                it->second -= e.size;
                ahead_total -= e.size;
            }
        }
        const auto reason = why(e);
        if (reason == ts::FillReason::None) return {};
        if (reason != ts::FillReason::RestingOpposite) {
            remaining_without_resting -= std::min(remaining_without_resting, e.size);
        }
        const ts::Qty shares = std::min(remaining, e.size);
        remaining -= shares;
        return shares == 0 ? ts::SimulatedFill{} : ts::SimulatedFill{shares, reason};
    }

private:
    ts::FillReason why(const ts::Event& e) const {
        if (ahead_total > 0) return ts::FillReason::None;
        const ts::Price beyond = side == ts::Side::Bid ? price - e.price : e.price - price;  // positive: worse than ours
        const bool displayed = e.action == ts::Action::Fill && e.side == side;
        const bool hidden    = e.action == ts::Action::Trade && e.side == ts::Side::None;
        const bool opposite  = e.action == ts::Action::Add && e.side != side;
        if (displayed && beyond == 0) return ts::FillReason::AtOurPrice;
        if ((displayed || hidden) && beyond > 0) return ts::FillReason::ThroughOurPrice;
        if (opposite && beyond >= 0) return ts::FillReason::RestingOpposite;
        return ts::FillReason::None;
    }
};

struct Simulated {
    ts::QueuePosition  position;
    ts::SimulatedOrder order;
    Expected           expected;
    std::uint64_t      ends;
};

// The whole text must be a number above zero. Anything else would follow the orders for almost no events and pass.
static bool parse_follow(std::string_view text, std::uint64_t& follow) {
    const char* end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, follow);
    return error == std::errc{} && stop == end && follow > 0;
}

static void print(const char* label, std::uint64_t value) {
    std::printf("%-34s: %llu\n", label, static_cast<unsigned long long>(value));
}

int main(int argc, char** argv) {
    std::uint64_t follow = kDefaultFollow;
    if (argc < 2 || argc > 3 || (argc == 3 && !parse_follow(argv[2], follow))) {
        std::fprintf(stderr, "usage: %s <file.dbn> [events_to_follow]\n", argv[0]);
        return 2;
    }
    try {
        ts::MmapDbnReader reader(argv[1]);
        ts::MapOrderBook book;
        std::unordered_map<ts::OrderId, Resting> resting;
        std::deque<Simulated> live;
        std::uint64_t events = 0, next_join = kJoinEvery, joined = 0, comparisons = 0, wrong = 0;
        std::uint64_t followed = 0, full = 0, full_without_resting = 0;
        std::uint64_t filled_shares[4] = {};  // by FillReason

        const auto join = [&](ts::Side side, ts::Price price, ts::Qty size) {
            Simulated s{ts::QueuePosition(book, side, price), ts::SimulatedOrder(book, side, price, size),
                        Expected{side, price, size}, events + follow};
            for (const auto& [id, order] : resting) {
                if (order.side == side && order.price == price) {
                    s.expected.ahead.emplace(id, order.qty);
                    s.expected.ahead_total += order.qty;
                }
            }
            live.push_back(std::move(s));
            ++joined;
        };

        while (const auto e = reader.next()) {
            const ts::Removal removal = book.apply(*e);
            ++events;

            if (e->action == ts::Action::Modify) {
                std::fprintf(stderr, "check_fills: modify events are not supported by the second method\n");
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
                const ts::SimulatedFill fill = s.order.update(*e, removal);
                const ts::SimulatedFill expected = s.expected.on(*e);
                filled_shares[static_cast<int>(fill.reason)] += fill.shares;
                ++comparisons;
                if (s.position.shares_ahead() != s.expected.ahead_total || fill.shares != expected.shares ||
                    fill.reason != expected.reason) {
                    ++wrong;
                }
            }
            while (!live.empty() && live.front().ends <= events) {
                ++followed;
                if (live.front().expected.remaining == 0) ++full;
                if (live.front().expected.remaining_without_resting == 0) ++full_without_resting;
                live.pop_front();
            }

            if (events >= next_join && (e->flags & kLastInGroup) != 0) {
                next_join += kJoinEvery;
                if (const auto bid = book.best(ts::Side::Bid)) {
                    join(ts::Side::Bid, bid->price, 1'000);
                    join(ts::Side::Bid, bid->price - kCent, 100);
                }
                if (const auto ask = book.best(ts::Side::Ask)) {
                    join(ts::Side::Ask, ask->price, 1'000);
                    join(ts::Side::Ask, ask->price + kCent, 100);
                }
            }
        }

        print("events", events);
        print("simulated orders", joined);
        print("comparisons", comparisons);
        print("differences", wrong);
        print("malformed records", reader.stats().skipped_malformed);
        print("records of other types", reader.stats().skipped_non_mbo);
        print("unknown orders", book.skipped_unknown());
        print("shares filled at our price", filled_shares[static_cast<int>(ts::FillReason::AtOurPrice)]);
        print("shares filled through our price", filled_shares[static_cast<int>(ts::FillReason::ThroughOurPrice)]);
        print("shares filled by resting orders", filled_shares[static_cast<int>(ts::FillReason::RestingOpposite)]);
        print("orders followed to the end", followed);
        print("  filled completely", full);
        print("  filled without resting orders", full_without_resting);

        const bool ok = !reader.failed() && reader.stats().skipped_malformed == 0
                     && reader.stats().skipped_non_mbo == 0 && book.skipped_unknown() == 0
                     && comparisons > 0 && wrong == 0;
        std::printf("RESULT: %s\n", ok ? "PASS" : "FAIL");
        return ok ? 0 : 1;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "check_fills error: %s\n", ex.what());
        return 1;
    }
}
