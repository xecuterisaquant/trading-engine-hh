# STATUS — where this project actually stands

> **Purpose.** This file is the project's memory. It exists so a new contributor (or a
> new AI session with zero context) can get fully oriented in five minutes without
> re-deriving anything. It is updated at the end of every unit of work — see
> [Update protocol](#update-protocol) at the bottom.
>
> **Last updated:** 2026-07-23 · **at commit:** `4f07cb3` · **branch:** `main` (clean)

---

## 1. What this is, in one paragraph

A trading-systems project in C++23 (with a Python research layer via pybind11) built to
be **defended line-by-line**, not merely to work. It ingests real market-by-order data
(Databento DBN / NASDAQ ITCH), and will grow a limit order book, a matching engine, and
a queue-position-aware fill model on top. Every non-obvious decision is recorded as an
ADR in `docs/decisions/`; every performance claim is backed by a benchmark in
`docs/benchmarks/`. The governing rule: **if it can't be explained on a whiteboard cold,
it isn't done.**

## 2. Current position

| | |
|---|---|
| **Phase complete** | Ingest — built, hardened, benchmarked, fuzzed, merged |
| **Phase next** | **Limit order book** (the keystone; author hand-writes it) |
| **Immediate next step** | Review ADRs 0010–0017 together, then author writes the first sub-unit |
| **CI** | Green on Linux + Windows (`.github/workflows/ci.yml`) |
| **Open branches** | none — single clean `main` |

## 3. Component inventory (built & merged)

### Ingest — data on disk → typed `Event` stream

| Component | Lives in | What it does / why it exists |
|---|---|---|
| `WireMbo` | `core/include/trading_sim/dbn.hpp` | Exact 56-byte on-wire MBO layout. Separated from `Event` by **ADR 0001**. |
| `Event` | `core/include/trading_sim/event.hpp` | Clean internal type. Integer nano-dollar prices (**ADR 0005**), largest-first layout (**ADR 0006**), char-valued scoped enums (**ADR 0007**). |
| `to_event()` | `core/include/trading_sim/dbn.hpp` | Wire → Event, returns `std::expected` (**ADR 0002**). |
| `frame_one()` | `core/include/trading_sim/dbn_reader.hpp` | Pure framer: given bytes, return `Ok` / `NeedMore` / `Corrupt`. The fuzz target. |
| `RecordAssembler` | `core/include/trading_sim/dbn_reader.hpp` | Handles the **straddle** — records don't align to read boundaries. Owns the compaction buffer. |
| `FileByteSource` | `core/include/trading_sim/dbn_reader.hpp` | Chunked `ifstream` byte source (64 KiB default). |
| `route_record()` | `dbn_reader.hpp:251` | **Pure**: one framed record → `Routed{outcome, event}`. No state, trivially testable. |
| `tally()` | `dbn_reader.hpp:268` | Applies a `Routed` to `IngestStats`, yields Event-or-skip. The only stateful half. |
| `IngestStats` | `dbn_reader.hpp:237` | Observability counters: `records / events / skipped_non_mbo / skipped_malformed`. |
| `DbnReader` | `dbn_reader.hpp:300` | Streaming reader (source + assembler + routing). |
| `MemoryMappedFile` | `core/include/trading_sim/memory_mapped_file.hpp` `.cpp` | RAII, **move-only**, whole-file read-only mapping. Platform split (`mmap` / `MapViewOfFile`) confined to the `.cpp`. |
| `MmapDbnReader` | `dbn_reader.hpp:451` | Cursor over the whole mapped file. No assembler, no scratch buffer, **no dangling-view contract**. ~2.1× faster. |

**Shared core (ADR 0021):** `frame_one` + `route_record` + `tally` are source-agnostic.
A new source (socket, S3, zstd) only writes a byte-producing shim — framing, decoding,
and stats are reused untouched.

### Supporting artifacts

| | |
|---|---|
| Driver | `examples/replay_dbn.cpp` — real-file end-to-end + stats printout |
| Benchmark | `bench/bench_dbn.cpp` — three modes + parity cross-check (**ADR 0019**) |
| Results | `docs/benchmarks/baseline.md` |
| Tests | `tests/cpp/` — `test_dbn`, `test_event`, `test_dbn_reader`, `test_memory_mapped_file`, `test_frame_fuzz`, `test_smoke` (no framework; distinct exit codes, **ADR 0008**) |
| Fuzzing | `tests/cpp/test_frame_fuzz.cpp` (portable, in ctest) + `fuzz/frame_fuzz_libfuzzer.cpp` (clang, opt-in via `-DTRADING_SIM_FUZZER=ON`) (**ADR 0022**) |

## 4. Measured facts (do not re-derive these — re-measure if in doubt)

188 MB XNAS-ITCH MSFT MBO file, 3,520,518 events, Windows/MSVC Release, warm cache,
20 passes, 64 KiB chunk. Median **ns per event**:

```
A  streaming end-to-end   = 39.3      (DbnReader: kernel read + framing + decode)
C  mmap end-to-end        = 18.8      (MmapDbnReader)
B  CPU floor (in-RAM)     =  6.9      (framing + decode only)

A − C  = 20.5   mmap win, MEASURED       ->  25.5 -> 53.3 M ev/s  (~2.1x)
C − B  = 11.8   page-fault / touch cost mmap cannot remove
parity OK: both readers decode the identical 3,520,518 events
```

**Three findings worth remembering:**

1. **~85% of streaming ingest cost was the kernel→user copy**, not framing, not the
   compaction `memmove`, not the decode. Measurement, not intuition, located the cost.
2. **The ring buffer was therefore correctly *not* built for ingest.** It targets a
   slice of the 6.9 ns bucket — real complexity, ~zero throughput benefit *here*. It
   remains the right tool for the order book (ADR 0010).
3. **A predicted ceiling is not a guarantee.** `A − B` predicted ~32 ns of headroom;
   mmap delivered 20.5. The 11.8 ns residual is page-fault + TLB + bandwidth cost.

Chunk size is a broad **plateau** (4 KiB–256 KiB flat), not a knife-edge — and it
*regresses* at 1–4 MiB (chunk exceeds L2, framer reloads its own front from L3/RAM).

## 5. Decision index (ADRs — `docs/decisions/`)

**Types & representation:** 0001 wire/event split · 0002 `expected` converter ·
0005 integer nano-dollar price · 0006 largest-first layout · 0007 char-valued enums ·
0009 little-endian static_assert

**Ingest behaviour:** 0003 routing-vs-validation split · 0018 corrupt frame stops the
stream + `failed()` flag · 0020 unsupported DBN version throws at construction ·
0021 modular ingest (shared core, file + socket sources)

**Quality & measurement:** 0008 no-framework tests with exit codes · 0019 benchmark
methodology · 0022 fuzzing the framer

**Order book (agreed, not yet built):** 0010 windowed ring buffer · 0011 one ring per
side · 0012 intrusive FIFO + order-id map · 0013 map-book test oracle · 0014 action→book
mapping and the modify rule · 0015 timestamp/sequence/flags roles · 0017
queue-position-aware fills

**Scope & data:** 0004 pure C++ core, no Python in core · 0016 data slice (XNAS-ITCH MSFT)

### The error taxonomy (memorize this table — it's the interview question)

| Situation | Response | Why |
|---|---|---|
| Bad `action` byte in an otherwise well-framed record | **skip, keep going** | One bad record; the rest of the stream is fine |
| Length-0 frame (framing is lost) | **stop + set `failed()`** | Cannot advance; but valid events already emitted must be preserved |
| Unsupported DBN version | **throw in the constructor** | Unusable from byte 1; there is no valid output to preserve |

The axis is **when it's discovered / whether valid output exists to preserve** — *not*
how frequent the error is.

## 6. Roadmap checklist

Strategy and personal timeline live in the private `Trading_System_Roadmap.md`. This is
the engineering checklist only.

### Phase 0 — Foundation
- [x] Repo, CMake + Ninja, Release/Debug, C++23, `/W4 /WX`
- [x] CI: GitHub Actions, Linux + Windows, ctest + pytest + clang-tidy + ruff/mypy
- [x] ADR process (`docs/decisions/`)
- [x] Real data slice acquired and gitignored (ADR 0016)

### Phase 1 — Ingest ✅ COMPLETE
- [x] `Event` / `WireMbo` types + converter
- [x] `frame_one` framer + `RecordAssembler` (straddle handling)
- [x] `FileByteSource` + `DbnReader`
- [x] `replay_dbn` end-to-end on real data
- [x] Benchmark harness + documented baseline (ADR 0019)
- [x] `MemoryMappedFile` (RAII, move-only, cross-platform)
- [x] `MmapDbnReader` — measured 2.1×, parity-verified
- [x] Observability: `IngestStats` counters
- [x] Robustness: DBN version guard, corrupt-frame policy
- [x] Fuzzing: portable in-ctest + libFuzzer harness

### Phase 2 — Limit order book ⬅ **NEXT** (author hand-writes)
- [ ] Re-read ADRs 0010–0017 as a set
- [ ] Price-level representation (windowed ring buffer, one per side)
- [ ] Intrusive FIFO per level + order-id → node map
- [ ] Apply-event loop: add / cancel / modify / trade (ADR 0014)
- [ ] Map-book oracle + differential test against real data (ADR 0013)
- [ ] Best-bid/ask + depth queries
- [ ] Benchmark: ns/event applied, p50/p99

### Phase 3 — Matching engine
- [ ] Price-time-priority matching loop
- [ ] Order entry / ack / fill lifecycle
- [ ] Determinism + replay tests

### Phase 4 — Queue-position-aware fills
- [ ] Queue-position tracking through the book
- [ ] Fill determination model (ADR 0017)
- [ ] Validation against realized fills

### Phase 5 — Python research layer
- [ ] pybind11 bindings over the core
- [ ] Backtest loop, bias-free (point-in-time discipline)
- [ ] One strategy, end to end

### Phase 6 — India / live path
- [ ] Adapter for NSE L2 snapshot data (see the private roadmap: this data shape
      breaks the queue-aware fill model as-is — the differentiator does not transfer
      unchanged)
- [ ] Paper deployment + honest track record

## 7. Build & run (Windows, this machine)

```powershell
# CMake/ctest live under the VS BuildTools CMake dir; multi-config generator.
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Debug --output-on-failure

# End-to-end on real data:
build\Release\replay_dbn.exe data\MSFT\xnas-itch-20260511.mbo.dbn

# Benchmark (Release only — the numbers are meaningless in Debug):
build\Release\bench_dbn.exe data\MSFT\xnas-itch-20260511.mbo.dbn 20

# Opt-in libFuzzer build (clang only):
cmake -S . -B build-fuzz -DTRADING_SIM_FUZZER=ON
```

`ctest` needs an explicit `-C <config>` here because the generator is multi-config.

## 8. Update protocol

**At the end of every unit of work, update this file.** Specifically:

1. Bump the **Last updated / commit** line at the top.
2. Tick the roadmap checkbox and move the "Phase next" marker in §2.
3. Add the new component to the §3 inventory with its file path.
4. If anything was measured, put the number in §4 — a claim without a number is a
   guess, and a number not written down is a number that will be re-derived badly.
5. If a real decision was made (an option rejected for a reason), write an ADR and add
   it to the §5 index.

Keep it **dense**. This file earns its keep by being short enough to actually read at
the start of every session. Prune stale detail rather than appending forever.
