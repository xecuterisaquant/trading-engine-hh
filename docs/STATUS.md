# Status

Last updated 2026-12-31.

## 1. What is built

| Piece | Where | State |
|---|---|---|
| Events and file format | `event.hpp`, `dbn.hpp` | Done |
| File readers, streaming and memory-mapped | `dbn_reader.hpp`, `memory_mapped_file.hpp` | Done, fuzzed, benchmarked |
| Reference order book | `map_order_book.hpp` | Done, matches Databento on two full sessions |
| Queue position of a simulated order | `queue_position.hpp` | Matches a second method on four full sessions. |
| Fills of a simulated order | `simulated_order.hpp` | Matches a second method on four full sessions. No latency. |
| Fast order book | `book.hpp` | Experimental, not validated |
| Python module | `core/bindings/` | Only proves the build works |

Headers are in `core/include/trading_sim/`.

## 2. Current position

Next is order and data latency. The fast book waits until a benchmark
shows it is needed: the reference book replays a full MSFT session of 3.5 million events in about 0.7 seconds.

## 3. Known gaps

- Some C++ tests write fixed file names to the temp folder, so two test runs at once can fail.
- The fast book loses price levels outside its window, so `tools/diff_book` stops early on a real session.
- Only DBN version 1 is accepted, and files must be decompressed first.
- Auctions are not modelled, and their shares can fill a simulated order twice (ADR 0030).
- `check_fills` does not notice a file that was cut short.
- If a file starts mid-session, resting orders are missing from the queue count, so simulated orders fill too early.
- One stock per file. This is not checked: a file with two stocks is merged into one book.
- A `QueuePosition` used on its own must be discarded after a Clear event. This is not enforced; `SimulatedOrder` does it.
- How trades remove shares is assumed from Databento's Nasdaq data ([0029](decisions/0029-queue-position-by-arrival-number.md)). Other
  feeds may differ.

## 4. Measurements

2026-05-11, Nasdaq. Method and hardware are in [benchmarks/baseline.md](benchmarks/baseline.md).

| Measurement | Result |
|---|---|
| Memory-mapped reader | 18.8 ns per event |
| Streaming reader | 39.3 ns per event |
| Parsing alone, file already in memory | 6.9 ns per event |
| Reference book against `mbp-10`, MSFT | 1,344,890 of 1,344,890 settled rows agree |
| Reference book against `mbp-10`, AAL | 173,944 of 173,944 settled rows agree |
| Queue position and fills against a second method: MSFT, AAL, CMCSA, SOFI | 9,940 simulated orders, 486,935,316 comparisons, no differences |

## 5. What comes next

- [x] Make book consistency errors real errors in every build ([0028](decisions/0028-impossible-events-stop-the-replay.md))
- [x] Queue position for simulated orders ([0029](decisions/0029-queue-position-by-arrival-number.md))
- [x] Fill rules, including partial fills ([0030](decisions/0030-when-a-simulated-order-fills.md))
- [ ] Order and data latency
- [ ] Python interface: book, features, order questions, strategy runner
- [ ] Report on where a strategy breaks
- [ ] L2 estimates measured against L3
- [ ] Fast order book: keep levels outside the window

## 6. Decisions

| # | Decision | |
|---|---|---|
| [0001](decisions/0001-separate-wire-and-event-types.md) | Separate `WireMbo` (wire) and `Event` (engine) types |  |
| [0002](decisions/0002-expected-converter-return-type.md) | `std::expected<Event, ParseError>` as the converter return type |  |
| [0003](decisions/0003-routing-vs-validation-split.md) | Routing (`rtype`/`length`) in the loop; field validation in `to_event` |  |
| [0004](decisions/0004-pure-cpp-core-no-python.md) | Pure C++ core, zero Python dependency |  |
| [0005](decisions/0005-integer-nanodollars-price.md) | Price as integer nanodollars; no tick quantization in the converter |  |
| [0006](decisions/0006-largest-first-layout-pinning.md) | Largest-first struct layout + compile-time layout pinning |  |
| [0007](decisions/0007-char-valued-scoped-enums.md) | `char`-valued `enum class : char` for `Action` and `Side` |  |
| [0008](decisions/0008-no-framework-tests-exit-codes.md) | No-framework tests: distinct exit codes, never `assert()` |  |
| [0009](decisions/0009-little-endian-static-assert.md) | Little-endian `static_assert`: the memcpy byte-order contract |  |
| [0010](decisions/0010-windowed-ring-buffer-order-book.md) | Windowed ring-buffer order book (tick-indexed) + slide mechanics |  |
| [0011](decisions/0011-one-ring-per-side.md) | One ring per side, not one combined array |  |
| [0012](decisions/0012-intrusive-fifo-and-order-id-map.md) | Intrusive FIFO list per level + `order_id`→node hash map |  |
| [0013](decisions/0013-map-book-test-oracle.md) | Map-based order book as a differential-test oracle |  |
| [0014](decisions/0014-action-to-book-mapping-modify-rule.md) | MBO action→book mapping and the modify priority rule |  |
| [0015](decisions/0015-timestamp-sequence-flags-roles.md) | Roles of `ts_event`, `ts_recv`, `sequence`, and `flags` |  |
| [0016](decisions/0016-data-slice-xnas-itch-msft.md) | Data slice: XNAS.ITCH MBO via DBN, single large-cap, one session |  |
| [0017](decisions/0017-queue-position-aware-fills.md) | Queue-position-aware fill model (design principles) |  |
| [0018](decisions/0018-corrupt-frame-stop-and-failed-flag.md) | Corrupt frame stops the stream and sets `failed()` |  |
| [0019](decisions/0019-ingest-benchmark-methodology.md) | Ingest benchmark methodology (two-mode decomposition) |  |
| [0020](decisions/0020-supported-dbn-version-guard.md) | Reject unvalidated DBN versions at construction |  |
| [0021](decisions/0021-modular-ingest-shared-core-file-and-socket.md) | Modular ingest: one framing/routing core, per-source readers |  |
| [0022](decisions/0022-fuzzing-the-framer.md) | Fuzzing the framer: portable property test + libFuzzer harness |  |
| [0023](decisions/0023-fill-cancel-pair-tolerate-and-count.md) | The F+C pair, and tolerate-and-count for feed-legitimate references | superseded by 0024 |
| [0024](decisions/0024-fill-is-tape-cancel-is-removal.md) | F is tape, C is the book-removal event (correcting ADR 0023) |  |
| [0025](decisions/0025-window-size-calibration-n128.md) | Sizing the ring-buffer window (N = 128) from measured data |  |
| [0026](decisions/0026-slide-reanchor-center-the-touch.md) | Slide re-anchor policy: center the touch |  |
| [0027](decisions/0027-golden-validation-oracle-vs-mbp10.md) | Golden-validate the map-book oracle against Databento mbp-10 |  |
| [0028](decisions/0028-impossible-events-stop-the-replay.md) | Impossible events stop the replay |  |
| [0029](decisions/0029-queue-position-by-arrival-number.md) | Queue position by arrival number |  |
| [0030](decisions/0030-when-a-simulated-order-fills.md) | When a simulated order fills |  |

## 7. Keeping this current

Update it in the same pull request as the work. A measured claim needs its number here and its method in
`benchmarks/` or a decision record.
