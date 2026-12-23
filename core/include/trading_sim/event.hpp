#pragma once

#include <cstdint>
#include <type_traits>

// One market-by-order event, as the rest of the library sees it. Fields that only matter while reading
// the file are checked there and not stored here.
namespace trading_sim {

// Values are the bytes used in the file, so conversion is a cast (ADR 0007). A cast does not validate;
// is_valid_action and is_valid_side do.

enum class Action : char {
    Add    = 'A',  // new order enters the book
    Cancel = 'C',  // remove some or all of an order's shares
    Modify = 'M',  // order changed (price/size); may lose queue priority
    Trade  = 'T',  // a trade was reported; the book does not change
    Fill   = 'F',  // a resting order traded; the paired Cancel removes it (ADR 0024)
    Clear  = 'R',  // wipe the entire book (session reset / failover)
};

enum class Side : char {
    Bid  = 'B',
    Ask  = 'A',
    None = 'N',  // side not applicable (e.g. some Trade / Clear events)
};

[[nodiscard]] constexpr bool is_valid_action(char c) noexcept {
    switch (c) {
        case 'A': case 'C': case 'M': case 'T': case 'F': case 'R': return true;
        default: return false;
    }
}

[[nodiscard]] constexpr bool is_valid_side(char c) noexcept {
    switch (c) {
        case 'B': case 'A': case 'N': return true;
        default: return false;
    }
}

// Fields are ordered largest first to avoid padding (ADR 0006). Price stays in integer nanodollars as
// in the file (ADR 0005): trade prints can be sub-penny, so rounding here would lose information.
struct Event {
    std::uint64_t ts_event;  // exchange/matching-engine timestamp, ns since epoch — book ordering
    std::uint64_t ts_recv;   // time the data vendor received it, ns
    std::uint64_t order_id;  // exchange order id — the book's key
    std::int64_t  price;     // nanodollars (1e-9 USD)
    std::uint32_t size;      // shares
    std::uint32_t sequence;  // per-feed sequence number — gap detection in replay
    Action        action;
    Side          side;
    std::uint8_t  flags;     // wire flag bits (e.g. end-of-event-group marker)
};

static_assert(sizeof(Event) == 48, "Event grew past one-and-a-half cache lines");
static_assert(alignof(Event) == 8);
static_assert(std::is_trivially_copyable_v<Event>);

// Shared by both books so they can be compared directly.
using Price   = std::int64_t;   // nanodollars, as Event::price
using Qty     = std::uint32_t;  // shares,      as Event::size
using OrderId = std::uint64_t;  //              as Event::order_id

// Best price on one side and the total shares resting there.
struct TopOfBook {
    Price price;
    Qty   qty;
};

}  // namespace trading_sim
