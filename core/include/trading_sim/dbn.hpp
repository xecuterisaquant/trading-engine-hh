#pragma once

#include <bit>       // std::endian — little-endian hygiene guard
#include <cstddef>   // offsetof — wire-offset compile-time proofs
#include <cstdint>
#include <expected>  // std::expected — value-or-typed-error return of to_event
#include <type_traits>

#include "trading_sim/event.hpp"  // Event + is_valid_action/is_valid_side

// The DBN (Databento Binary Encoding) record as it is on disk, and its conversion to Event.
// The two types are separate so a format change stops here and never reaches the book (ADR 0001).
namespace trading_sim {

// Records are copied straight into the struct below, which is only correct when the machine's byte
// order matches the file's (ADR 0009).
static_assert(std::endian::native == std::endian::little,
              "DBN is little-endian; this code assumes a little-endian host");

// One 56-byte market-by-order record, fields in file order. The layout is already naturally aligned,
// so it needs no packing; the asserts below prove it.
struct WireMbo {
    std::uint8_t  length;         // record length / 4  (== 14 for a 56-byte MBO)
    std::uint8_t  rtype;          // record type tag (validated, not stored in Event)
    std::uint16_t publisher_id;   // dataset/venue id (not checked, not stored)
    std::uint32_t instrument_id;  // exchange symbol id (not checked, not stored)
    std::uint64_t ts_event;       // exchange/matching-engine ts, ns since epoch
    std::uint64_t order_id;       // exchange order id
    std::int64_t  price;          // nanodollars (1e-9 USD)
    std::uint32_t size;           // shares
    std::uint8_t  flags;          // wire flag bits
    std::uint8_t  channel_id;     // feed channel (not checked, not stored)
    char          action;         // 'A' 'C' 'M' 'T' 'F' 'R' — validated at convert
    char          side;           // 'B' 'A' 'N' — validated at convert
    std::uint64_t ts_recv;        // consumer receive ts, ns since epoch
    std::int32_t  ts_in_delta;    // matching-to-send delta, ns (not checked, not stored)
    std::uint32_t sequence;       // per-feed sequence number
};

static_assert(sizeof(WireMbo) == 56, "DBN MBO record is exactly 56 bytes");
static_assert(alignof(WireMbo) == 8);
static_assert(std::is_trivially_copyable_v<WireMbo>,
              "memcpy in/out of the byte buffer requires trivial copyability");

static_assert(offsetof(WireMbo, length)        ==  0);
static_assert(offsetof(WireMbo, rtype)         ==  1);
static_assert(offsetof(WireMbo, publisher_id)  ==  2);
static_assert(offsetof(WireMbo, instrument_id) ==  4);
static_assert(offsetof(WireMbo, ts_event)      ==  8);
static_assert(offsetof(WireMbo, order_id)      == 16);
static_assert(offsetof(WireMbo, price)         == 24);
static_assert(offsetof(WireMbo, size)          == 32);
static_assert(offsetof(WireMbo, flags)         == 36);
static_assert(offsetof(WireMbo, channel_id)    == 37);
static_assert(offsetof(WireMbo, action)        == 38);
static_assert(offsetof(WireMbo, side)          == 39);
static_assert(offsetof(WireMbo, ts_recv)       == 40);
static_assert(offsetof(WireMbo, ts_in_delta)   == 48);
static_assert(offsetof(WireMbo, sequence)      == 52);

// Record type and length are checked earlier, by the reader (ADR 0003).
enum class ParseError {
    BadAction,  // action byte not in {'A','C','M','T','F','R'}
    BadSide,    // side byte not in {'B','A','N'}
};

// The only way to turn file bytes into an Event, so the book never sees an unchecked action or side.
// Malformed records are expected, so failure is a return value and not an exception (ADR 0002).
[[nodiscard]] inline std::expected<Event, ParseError>
to_event(const WireMbo& w) noexcept {
    if (!is_valid_action(w.action)) return std::unexpected(ParseError::BadAction);
    if (!is_valid_side(w.side))     return std::unexpected(ParseError::BadSide);

    Event e{};
    e.ts_event = w.ts_event;
    e.ts_recv  = w.ts_recv;
    e.order_id = w.order_id;
    e.price    = w.price;
    e.size     = w.size;
    e.sequence = w.sequence;
    e.action   = static_cast<Action>(w.action);
    e.side     = static_cast<Side>(w.side);
    e.flags    = w.flags;
    return e;
}

}  // namespace trading_sim
