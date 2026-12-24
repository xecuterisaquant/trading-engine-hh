#pragma once

#include <algorithm>   // std::min — chunked discard of the metadata prologue
#include <array>       // std::array — the fixed 8-byte DBN header
#include <cstddef>  // std::byte, std::size_t, std::to_integer
#include <cstdint>
#include <cstring>     // std::memcpy — raw record bytes into a WireMbo
#include <filesystem>  // std::filesystem::path — the byte source opens a file
#include <fstream>     // std::ifstream — the file byte pump
#include <optional>    // std::optional<Event> — the pull-iterator return
#include <span>
#include <stdexcept>   // std::runtime_error — thrown once on a failed open
#include <string>      // std::string — path.string() for the error message
#include <vector>

#include "trading_sim/dbn.hpp"  // WireMbo framing convention (length == bytes/4)
#include "trading_sim/memory_mapped_file.hpp"  // whole-file mapping for MmapDbnReader

// Turns the bytes of a DBN file into validated Events.
//
//   frame_one        finds one record at the front of a buffer (pure, no I/O)
//   RecordAssembler  joins records that were split across two reads
//   DbnReader        streaming reader: any size of file, constant memory
//   MmapDbnReader    memory-mapped reader: about twice as fast, local files only
//
// Both readers share the same framing, validation and counting code.
namespace trading_sim {

// What frame_one found at the front of a buffer.
enum class FrameStatus {
    Ok,        // a whole record is present; rtype + record_size are set
    NeedMore,  // fewer bytes than the record needs — carry the tail, wait for more
    Corrupt,   // impossible framing (length == 0); more bytes cannot fix it
};

struct FrameResult {
    FrameStatus  status;
    std::uint8_t rtype;        // meaningful ONLY when status == Ok
    std::size_t  record_size;  // bytes the record occupies; meaningful ONLY when Ok
};

// Decide whether `buf` starts with a complete record. The length byte counts 4-byte words.
// A zero length is Corrupt, not Ok: a caller advancing by record_size would never move.
[[nodiscard]] inline FrameResult
frame_one(std::span<const std::byte> buf) noexcept {
    if (buf.size() < 2) {
        return {FrameStatus::NeedMore, 0, 0};
    }

    const auto length = std::to_integer<std::uint8_t>(buf[0]);
    const std::size_t record_size = static_cast<std::size_t>(length) * 4;

    if (record_size == 0) {
        return {FrameStatus::Corrupt, 0, 0};
    }

    if (buf.size() < record_size) {
        return {FrameStatus::NeedMore, 0, 0};
    }

    const auto rtype = std::to_integer<std::uint8_t>(buf[1]);
    return {FrameStatus::Ok, rtype, record_size};
}

// FrameStatus one layer up. NeedMore and Corrupt stay separate so the caller can tell them apart.
enum class PullStatus { Record, NeedMore, Corrupt };

struct Pull {
    PullStatus                 status;
    std::span<const std::byte> record;  // valid ONLY when status == Record
};

// Holds bytes between reads so a record split by a read is joined again. It does not know where
// the bytes come from; when it runs dry the caller supplies the next chunk.
class RecordAssembler {
public:
    // Add a chunk, first dropping bytes already consumed so the buffer does not keep growing.
    void append(std::span<const std::byte> chunk) {
        if (read_pos_ != 0) {
            buf_.erase(buf_.begin(),
                       buf_.begin() + static_cast<std::ptrdiff_t>(read_pos_));
            read_pos_ = 0;
        }
        buf_.insert(buf_.end(), chunk.begin(), chunk.end());
    }

    // The returned record points into the internal buffer. Use it before the next append(), which may
    // move that memory.
    [[nodiscard]] Pull next() {
        const std::span<const std::byte> view{buf_.data() + read_pos_,
                                               buf_.size() - read_pos_};
        const FrameResult r = frame_one(view);

        // No default: a new FrameStatus should fail the build (ADR 0007). The return after the switch
        // only satisfies MSVC.
        switch (r.status) {
            case FrameStatus::Ok: {
                const std::span<const std::byte> rec = view.first(r.record_size);
                read_pos_ += r.record_size;
                return {PullStatus::Record, rec};
            }
            case FrameStatus::NeedMore:
                return {PullStatus::NeedMore, {}};
            case FrameStatus::Corrupt:
                return {PullStatus::Corrupt, {}};
        }
        return {PullStatus::Corrupt, {}};
    }

    // Bytes held but not yet consumed.
    [[nodiscard]] std::size_t buffered() const noexcept {
        return buf_.size() - read_pos_;
    }

private:
    std::vector<std::byte> buf_;
    std::size_t            read_pos_ = 0;  // advanced by next(), reset by append()
};

// Reads raw bytes from a file into the caller's buffer. Knows nothing about DBN.
class FileByteSource {
public:
    // Throws std::runtime_error if the file cannot be opened.
    explicit FileByteSource(const std::filesystem::path& path)
        : file_(path, std::ios::binary) {
        if (!file_) {
            throw std::runtime_error("FileByteSource: cannot open " + path.string());
        }
    }

    // Returns the number of bytes read; fewer than requested means end of file.
    [[nodiscard]] std::size_t read(std::span<std::byte> dst) {
        file_.read(reinterpret_cast<char*>(dst.data()),
                   static_cast<std::streamsize>(dst.size()));
        return static_cast<std::size_t>(file_.gcount());
    }

private:
    std::ifstream file_;
};

// Record routing, shared by both readers.

// Record type tag for market-by-order.
inline constexpr std::uint8_t kMboRtype = 0xA0;

// The only version whose record layout is checked field by field in dbn.hpp. Other versions are
// refused: reading them through this layout could produce wrong events without any error (ADR 0020).
inline constexpr std::uint8_t kSupportedDbnVersion = 1;

// Why a record was dropped matters: another record type is normal, a malformed MBO record is a
// data problem.
enum class RouteOutcome { Emit, SkipNonMbo, SkipMalformed };

struct Routed {
    RouteOutcome outcome;
    Event        event;  // meaningful ONLY when outcome == Emit
};

// What a reader has seen so far.
struct IngestStats {
    std::uint64_t records           = 0;  // records framed (frame_one Ok)
    std::uint64_t events            = 0;  // Events emitted (routed Emit)
    std::uint64_t skipped_non_mbo   = 0;  // non-MBO rtype or wrong size (ADR 0003)
    std::uint64_t skipped_malformed = 0;  // MBO frame, bad action/side  (ADR 0002)
};

// Decode one framed record. Pure; counting happens in tally(). The size check stops a short record
// from being filled in with bytes of the next one.
[[nodiscard]] inline Routed
route_record(std::span<const std::byte> record) noexcept {
    const auto rtype = std::to_integer<std::uint8_t>(record[1]);
    if (rtype != kMboRtype || record.size() != sizeof(WireMbo)) {
        return {RouteOutcome::SkipNonMbo, {}};  // non-MBO rtype or wrong size (ADR 0003)
    }
    WireMbo w;
    std::memcpy(&w, record.data(), sizeof(WireMbo));
    const std::expected<Event, ParseError> e = to_event(w);
    if (e) {
        return {RouteOutcome::Emit, *e};  // raw bytes are now a trusted Event
    }
    return {RouteOutcome::SkipMalformed, {}};  // valid frame, bad action/side (ADR 0002)
}

// Count a routed record and return its Event, or nullopt if it was skipped.
[[nodiscard]] inline std::optional<Event>
tally(IngestStats& stats, const Routed& routed) noexcept {
    ++stats.records;
    switch (routed.outcome) {
        case RouteOutcome::Emit:
            ++stats.events;
            return routed.event;
        case RouteOutcome::SkipNonMbo:
            ++stats.skipped_non_mbo;
            return std::nullopt;
        case RouteOutcome::SkipMalformed:
            ++stats.skipped_malformed;
            return std::nullopt;
    }
    return std::nullopt;  // -Wswitch: no default, so a new RouteOutcome fails to build
}

// Streaming reader. next() returns the next valid Event, or nullopt at the end of the stream;
// failed() then says whether it ended on a corrupt frame.
//
//   other record types, bad action or side   skipped and counted (ADR 0002, 0003)
//   corrupt frame                            stops, because framing is lost (ADR 0018)
//   bad header or unsupported version        throws on construction (ADR 0020)
class DbnReader {
public:
    // 64 KiB sits on the flat part of the measured chunk-size curve (docs/benchmarks/baseline.md).
    explicit DbnReader(const std::filesystem::path& path,
                       std::size_t chunk_size = std::size_t{64} * 1024)
        : source_(path), scratch_(chunk_size) {
        skip_prologue_();  // consume the DBN header so next() sees only records
    }

    [[nodiscard]] std::uint8_t version() const noexcept { return version_; }

    [[nodiscard]] std::optional<Event> next() {
        for (;;) {
            const Pull p = assembler_.next();
            switch (p.status) {
                case PullStatus::Record: {
                    if (const std::optional<Event> e =
                            tally(stats_, route_record(p.record))) {
                        return *e;
                    }
                    continue;
                }
                case PullStatus::NeedMore: {
                    const std::size_t n = source_.read(std::span<std::byte>{scratch_});
                    if (n == 0) {
                        return std::nullopt;  // clean EOF; failed_ stays false
                    }
                    assembler_.append(
                        std::span<const std::byte>{scratch_.data(), n});
                    continue;
                }
                case PullStatus::Corrupt:
                    failed_ = true;
                    return std::nullopt;
            }
        }
    }

    // True if next() stopped on a corrupt frame rather than a clean end of file.
    [[nodiscard]] bool failed() const noexcept { return failed_; }

    [[nodiscard]] const IngestStats& stats() const noexcept { return stats_; }

private:
    // Read until `dst` is full or the file ends. One read() may return less than asked.
    [[nodiscard]] std::size_t read_fully_(std::span<std::byte> dst) {
        std::size_t total = 0;
        while (total < dst.size()) {
            const std::size_t n = source_.read(dst.subspan(total));
            if (n == 0) {
                break;  // EOF before dst filled
            }
            total += n;
        }
        return total;
    }

    // Header: "DBN", a version byte, a u32 metadata length, then the metadata, which is skipped by
    // reading so this also works on a source that cannot seek.
    void skip_prologue_() {
        std::array<std::byte, 8> header{};
        if (read_fully_(header) != header.size()) {
            throw std::runtime_error("DbnReader: truncated DBN header");
        }
        if (header[0] != std::byte{'D'} || header[1] != std::byte{'B'} ||
            header[2] != std::byte{'N'}) {
            throw std::runtime_error("DbnReader: not a DBN stream (bad magic)");
        }
        version_ = std::to_integer<std::uint8_t>(header[3]);
        if (version_ != kSupportedDbnVersion) {
            throw std::runtime_error(
                "DbnReader: unsupported DBN version " + std::to_string(version_) +
                " (only v" + std::to_string(kSupportedDbnVersion) +
                " record layout is validated)");
        }

        std::uint32_t metadata_len = 0;  // u32 LE; host is little-endian (dbn.hpp)
        std::memcpy(&metadata_len, header.data() + 4, sizeof(metadata_len));

        std::size_t remaining = metadata_len;
        while (remaining > 0) {
            const std::size_t want = std::min(remaining, scratch_.size());
            const std::size_t got =
                read_fully_(std::span<std::byte>{scratch_.data(), want});
            if (got != want) {
                throw std::runtime_error("DbnReader: truncated DBN metadata");
            }
            remaining -= got;
        }
    }

    FileByteSource         source_;
    RecordAssembler        assembler_;
    std::vector<std::byte> scratch_;
    std::uint8_t           version_ = 0;
    bool                   failed_  = false;
    IngestStats            stats_{};
};

// Same behaviour as DbnReader over a memory-mapped file. Records are never split, so there is no
// assembler and no buffer. A partial record at the end counts as a clean end of file. The file must
// not shrink while mapped; see MemoryMappedFile.
class MmapDbnReader {
public:
    explicit MmapDbnReader(const std::filesystem::path& path) : map_(path) {
        skip_prologue_();  // validate header + version, position cursor_ at record 0
    }

    [[nodiscard]] std::uint8_t version() const noexcept { return version_; }

    [[nodiscard]] std::optional<Event> next() {
        for (;;) {
            const std::span<const std::byte> rest = map_.bytes().subspan(cursor_);
            const FrameResult r = frame_one(rest);
            switch (r.status) {
                case FrameStatus::Ok: {
                    const std::span<const std::byte> rec = rest.first(r.record_size);
                    cursor_ += r.record_size;  // advance BEFORE routing (route may skip)
                    if (const std::optional<Event> e =
                            tally(stats_, route_record(rec))) {
                        return *e;
                    }
                    continue;  // skipped record; frame the next
                }
                case FrameStatus::NeedMore:
                    return std::nullopt;
                case FrameStatus::Corrupt:
                    failed_ = true;
                    return std::nullopt;
            }
        }
    }

    [[nodiscard]] bool failed() const noexcept { return failed_; }

    [[nodiscard]] const IngestStats& stats() const noexcept { return stats_; }

private:
    // Same checks as DbnReader, without reading: the cursor moves past the metadata.
    void skip_prologue_() {
        const std::span<const std::byte> f = map_.bytes();
        if (f.size() < 8) {
            throw std::runtime_error("MmapDbnReader: truncated DBN header");
        }
        if (f[0] != std::byte{'D'} || f[1] != std::byte{'B'} ||
            f[2] != std::byte{'N'}) {
            throw std::runtime_error("MmapDbnReader: not a DBN stream (bad magic)");
        }
        version_ = std::to_integer<std::uint8_t>(f[3]);
        if (version_ != kSupportedDbnVersion) {  // enforce BEFORE framing any record
            throw std::runtime_error(
                "MmapDbnReader: unsupported DBN version " + std::to_string(version_) +
                " (only v" + std::to_string(kSupportedDbnVersion) +
                " record layout is validated)");
        }
        std::uint32_t metadata_len = 0;  // u32 LE; host is little-endian (dbn.hpp)
        std::memcpy(&metadata_len, f.data() + 4, sizeof(metadata_len));
        cursor_ = std::size_t{8} + metadata_len;  // u32 + 8 cannot overflow size_t
        if (cursor_ > f.size()) {
            throw std::runtime_error("MmapDbnReader: truncated DBN metadata");
        }
    }

    MemoryMappedFile map_;
    std::size_t      cursor_  = 0;  // index of the next unframed byte in map_.bytes()
    std::uint8_t     version_ = 0;
    bool             failed_  = false;
    IngestStats      stats_{};
};

}  // namespace trading_sim
