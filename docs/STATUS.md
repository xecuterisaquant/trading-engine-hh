# STATUS — where this project actually stands

> **Purpose.** This file is the project's memory. It exists so a new contributor (or a
> new AI session with zero context) can get fully oriented in five minutes without
> re-deriving anything. It is updated at the end of every unit of work — see
> [Update protocol](#update-protocol) at the bottom.
>
> **Last updated:** 2026-09-02 · **at commit:** `66b04be` (+ uncommitted fast-book apply-driver & differential harness) · **branch:** `feat/fast-book`

---

## 1. What this is, in one paragraph

A **reusable, institutional-grade backtesting toolkit** in C++23 (with a Python research
layer via pybind11), built to be **defended line-by-line**, not merely to work. The
target: queue-position-aware, maker-style backtests that are meaningfully more realistic
than L1/L2-only approaches, because the book is reconstructed from real market-by-order
data (Databento DBN / NASDAQ ITCH) and fills are earned by queue position rather than
assumed from a touched price. It began as a personal learning build; the **audience**
grew to "a tool others can use", the **standard did not move**. Today the ingest layer
is complete and the limit order book is in progress; the matching engine, the
queue-aware fill model, and the public backtest API are still ahead — see §2 for the
honest position. Every non-obvious decision is recorded as an ADR in `docs/decisions/`;
every performance claim is backed by a benchmark in `docs/benchmarks/`. The governing
rule: **if it can't be explained on a whiteboard cold, it isn't done.**

## 2. Current position

| | |
|---|---|
| **Phase complete** | Ingest — built, hardened, benchmarked, fuzzed, merged |
| **Phase in progress** | **Limit order book** (the keystone; Units 1–4 + the apply-driver were hand-written by the author, before that rule was retired on 2026-12-04 — see CLAUDE.md §2) — map-book oracle written + gated: `add`/`cancel`(by size)/`best`/`modify`/`clear`/`apply` (Fill is a tape no-op). Corrected to the true F+C model: **F is tape, C is the removal event — ADR 0024, superseding 0023.** Window sized from data (**N=128, ADR 0025**). **Reconstructs a full MSFT session (3.52M events, crossed/locked = 0/0, cancel_gone = 0) — the book is seen.** |
| **Immediate next step** | **Fast-book event-apply driver WRITTEN** (hand-written, reserved): `apply_add` / `apply_cancel` on `RingSide` (empty-side first-anchor → deep-drop → leading-slide-before-add; cancel tolerates out-of-window + re-anchors on a receded touch) + a `Book` wrapper that dispatches an Event to the right side. **Differential test WIRED and RUN** (`examples/diff_book.cpp`, ADR 0013) against the golden-validated oracle — and it immediately earned its keep: **aborts at event ~598** on `assert(q <= level_[s])`. Root-caused (empirically, via a SIGABRT culprit dump) to the **known lossiness, not a driver bug**: no overflow map yet, so dropped ticks (deep adds + slide scroll-off) underflow when the window later slides back over them; **centering the touch (ADR 0026) leaves only 63 ticks of depth room below a bid**, so MSFT trips it within the first minutes. **NEXT (tomorrow): build Unit 5 (overflow map + far-jump re-anchor) FIRST, then the test runs clean on a whole book** — deliberately not wiring a throwaway tolerate-hack for a partial book. |
| **CI** | Green on Linux + Windows (`.github/workflows/ci.yml`) |
| **Open branches** | `feat/fast-book` — fast-book core (Units 1–4) + apply-driver + differential harness **uncommitted; unit-tested, compiles clean, but NOT yet differentially validated** (see next-step: aborts on the Unit-5 lossiness) |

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

**Order book:** 0010 windowed ring buffer *(amended 2026-09-01: base-free `slot = tick &
(N−1)`, `base` is a range-check only → slide relocates nothing)* · 0011 one ring per side ·
0012 intrusive FIFO + order-id map · 0013 map-book test oracle · 0014 action→book mapping +
modify rule (F/C rows corrected by 0024) · 0015 timestamp/sequence/flags roles · 0017
queue-position-aware fills · 0023 F+C pair, tolerate-and-count *(superseded)* · **0024 F is
tape, C is the removal event (supersedes 0023)** · **0025 window size calibration (N=128)** ·
**0026 slide re-anchor: center the touch (`base = touch − 63`)** · **0027 golden-validate the
oracle vs Databento `mbp-10` — 100.0000% at settled book states; the oracle is a trusted ruler**

**⏳ Pending / owed ADRs (decided or measured, not yet written up):**
- *(none currently owed — 0027 is written)*

**Scope & data:** 0004 pure C++ core, no Python in core · 0016 data slice (XNAS-ITCH MSFT)

### The error taxonomy (memorize this table — it's the interview question)

| Situation | Response | Why |
|---|---|---|
| Bad `action` byte in an otherwise well-framed record | **skip, keep going** | One bad record; the rest of the stream is fine |
| Length-0 frame (framing is lost) | **stop + set `failed()`** | Cannot advance; but valid events already emitted must be preserved |
| Unsupported DBN version | **throw in the constructor** | Unusable from byte 1; there is no valid output to preserve |

The axis is **when it's discovered / whether valid output exists to preserve** — *not*
how frequent the error is.

The **order book** has a sibling axis (ADR 0024), applied to real-data surprises: *soften
what a correct feed legitimately produces (a cancel of an order that predates our capture
window); keep loud what only our own bookkeeping drift can cause (over-remove, level
underflow, dup-add).* Same discipline — classify the condition, don't reflexively assert or
reflexively swallow. **The cautionary tale:** we first mis-modelled this (ADR 0023) as
"F reduces the book" and softened ~65k order-gone cancels as feed-legitimate — but tracing
the feed showed **F is tape and C is the removal event**, so those 65k were the *real
removals* we were skipping. Corrected, order-gone falls to **0** over a full session and
the loud invariants stay 0. Lesson: `crossed = 0` is structurally blind to over-removal —
only per-order conservation / the differential test catches a book that's wrongly *thin*.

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
- [ ] Price-level representation (windowed ring buffer, one per side) — **in progress**
      (`core/include/trading_sim/book.hpp`, class template `RingSide<Side>`). CTest
      `cpp_book_test` green (Debug + Release).
      - Unit 1 done: the tick↔slot **coordinate layer** — `to_tick` / `in_window`
        (half-open `[base_, base_+N)`) / `slot_of` (`tick & MASK`, base-free absolute address).
      - Unit 2 done: **aggregate storage + `add` / `best`**. `add(tick, qty)` deposits into
        a slot-indexed `std::array<Qty, N> level_` and marks a slot-space occupancy summary
        (`std::array<uint64_t, N/64> occ_`, two words). `best()` finds the touch in O(1) via a
        hardware bit-scan (`std::countl_zero` for the highest bid / `std::countr_zero` for the
        lowest ask, chosen by `if constexpr` on the `Side` template param — option A, side is
        part of the type), returning `std::optional<TopOfBook>` (empty side → `nullopt`).
        Occupancy is kept in **slot-space (design α)** so both arrays share one coordinate and
        every mutation is symmetric; the price is a per-call rotate in `best()` — cheap and
        cacheable — deferred to the slide unit where `base_ != 0` first makes it necessary and
        testable. So `best()` is currently correct at `base_ = 0` only, by design. See ADR 0011.
      - Unit 3 done: **`cancel(tick, qty)`** — add's mirror. Subtracts from `level_[s]`,
        with two guards add lacks: `assert(q <= level_[s])` (over-cancel would wrap the
        unsigned `Qty` into phantom liquidity — a desync, so it fails loud like the oracle's
        over-fill), and it clears the occupancy bit **only when `level_[s]` hits 0** (a level
        with qty left is still live). Invariant preserved: occupancy bit set ⟺ `level_ > 0`.
        Clear idiom is `occ_[s>>6] &= ~(uint64_t{1} << (s&63))` — AND with the inverse mask.
      - Unit 4 done: **`slide(new_base)` + the base≠0 rotate.** `slide` scrolls the window
        with three branches — no-op; **gap ≥ N → full reset** (bulk `level_ = {}; occ_ = {}`,
        the disjoint case, ~3–6×/session); **partial → `clear_span(lo,hi)`** over exactly the
        vacated tick span (up-slide vacates `[base_, new_base)`, down-slide `[new_base+N,
        base_+N)`), then commit `base_ = new_base`. **Clear-before-commit** and **base-free
        addressing** mean a slide relocates *nothing* — cost is O(vacated), and clearing the
        vacated slots is the ghost-order guard (the next tick to reuse a slot must not inherit
        dead qty). `best()` now rotates `occ_` into offset-space (`rotated_occ()`: 128-bit
        right-rotate by `base_ & MASK` across the two words, `r≥64`→swap+`r-=64`, UB-safe) so
        the bit-scan reads ticks in order at any `base_` — still O(1). `cpp_book_test` grew
        four cases (up-slide, down-slide, gap≥N reset, **ghost-order guard**: tick 138 reuses
        slot 10 and reads 3 not 103), green Debug+Release. **slide + `best()` are RESERVED —
        author hand-wrote every line; AI taught/sketched/reviewed and wrote the tests only.**
      - **Apply-driver DONE** (Units 1–4 + driver): `apply_add` / `apply_cancel` on
        `RingSide` and a `Book` wrapper that routes an Event to the correct side. Compiles
        clean `/W4 /WX`. Hand-written (reserved); window policy from calibrate_slide + ADR 0026.
      - **Unit 5 — overflow map + far-jump re-anchor — is NEXT (the active blocker).** Vacated
        *non-empty* levels must be PARKED, not dropped. Without it the differential test aborts
        (see below): dropped ticks underflow when the window slides back over them. Centering
        (ADR 0026) leaving only 63 ticks of bid depth room makes it fire within minutes — a
        real ADR-0026-vs-correctness tension to fold into Unit 5's write-up.
      - **Slide policy CALIBRATED** (`examples/calibrate_slide.cpp`, companion to
        `calibrate_window`) over the 2026-05-11 session: swept the re-anchor headroom `H` and
        counted slides. Clean U-curve, minimized at the **center** — recommend **center the
        touch on slide: `base = touch − (N/2 − 1)`, same rule both sides** (~204 slides/session
        at H=64 vs 604–679 at the edges; depth room 63 ≥ 2× the ~32-tick near-touch depth). Key
        findings: (1) the data is oscillatory not trending at the $1.28 scale, so the bid/ask
        asymmetry collapses into one symmetric rule — no directional headroom bet; (2) slides are
        **rare, ~1 per 17,000 events**, validating the windowed design; (3) `resets` (gap ≥ N,
        the ~688-tick outlier) fire 3–6×/session → the **full-reset branch is real**, not
        theoretical. Owed: fold this into a short ADR (0026) when the slide mechanism lands.
- [x] **Validated the oracle against a golden reference (ADR 0027).** `dump_bbo` (C++) emits the
      oracle's post-event BBO; `tools/golden_diff.py` decodes Databento `mbp-10` for the same
      session (via the `databento` package) and compares. Aligned on `(ts_recv, sequence)` (no
      unique key exists; **not** on `action` — mbp-10 rewrites to A/C/T only); empty side via the
      `INT64_MAX`/0 sentinel. **Result: 100.0000% agreement at settled book states** (1,345,030 /
      1,345,030 per-`ts_recv` batch-final), 0 unmatched golden rows. The 2.4% per-`(ts_recv,seq)`
      gap is entirely *intra-batch* snapshot-boundary noise (converges by batch end), not a
      reconstruction error. **The oracle is now a trusted ruler** — `crossed=0` was blind to a
      wrong-but-consistent book; this is not.
- [ ] Intrusive FIFO per level + order-id → node map
- [ ] Apply-event loop: add / cancel / modify / trade (ADR 0014)
- [x] Map-book oracle (`core/include/trading_sim/map_order_book.hpp`) — `add` /
      `cancel`(by size) / `best(Side)` / `modify` / `clear` written + gated; `apply(Event)`
      dispatch (A/C/M/T/F/R, no `default:` for exhaustiveness; **F and T are tape no-ops, C
      is the removal event — ADR 0024**). Fully reader-commented (build-in-public). Compiles
      `/W4 /WX C++23`. CTest `cpp_map_order_book_test` exercises aggregation / partial-cancel
      / reap / empty-side / all modify cases / **Fill-is-noop / the F+C pair** / all six
      actions through `apply` — green under Debug **and** Release.
- [x] Run the oracle over real MSFT MBO (`examples/replay_book.cpp`). First crash was the
      **F+C pair**; the first fix (ADR 0023) mis-modelled it, and a full-session diagnostic
      corrected it (**ADR 0024**: F tape / C removal). Result: **3,520,518 events,
      crossed/locked = 0/0, cancel_gone = 0, clean EOF**.
- [x] Surface the skip count: `skipped_cancel_gone()` accessor + `replay_book` "book skips"
      line. Under the corrected model, **0** over the full session (was a misdiagnosed 64,865).
- [x] Calibrate the ring-buffer window from real data (`examples/calibrate_window.cpp`):
      near-touch depth saturates ~32 ticks + slide headroom (99.88% of touch jumps ≤ 32) →
      **N = 128 per side (ADR 0025)**; far field (~35% at ≥ $10.24) → overflow map by design.
- [~] Differential test vs the fast book (ADR 0013) — **harness WIRED and RUN**
      (`examples/diff_book.cpp`: feeds both books each event, compares `best()` both sides,
      reports agreement + first divergences + skip counters). Currently RED: aborts at event
      ~598 on the Unit-5 lossiness (dropped tick's cancel underflows in-window). Runs clean
      once Unit 5 lands. Has a TEMPORARY SIGABRT culprit-dump (marked, to be removed).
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
