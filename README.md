# trading-sim

**A reusable, institutional-grade backtesting toolkit built on a from-scratch C++
limit-order-book matching engine.** Market-data replay and the matching core are
pure C++; a **Python research layer** sits on top via **pybind11**.

The goal that shapes every design decision: let anyone run **queue-position-aware,
maker-style backtests** that are meaningfully more realistic than the L1/L2-only
approaches most accessible tooling settles for. The difference is the data model —
the book is reconstructed from real **market-by-order (MBO)** feeds, so the engine
knows *where in a price level's queue an order actually sits*. A passive fill has to
be **earned by queue position**, not assumed the moment a price is touched.

**The engineering standard has not moved.** This began as a personal build under one
rule: every component must be explainable end-to-end on a whiteboard, cold, with no
notes. That rule still holds and is still enforced component by component. What has
grown is the **ambition of the audience** — from "a project I can defend" to "a tool
other people can use" — not the bar for depth, rigour, or defensibility. The
hand-written, defend-every-line core is the reason the toolkit is worth trusting,
not a phase it is growing out of.

> **Status: early build, active. The engine is incomplete — this is not yet a usable
> backtesting toolkit, and the toolkit framing above describes the target, not the
> current state.** The skeleton (build system, C++↔Python binding, CI) is green. The
> **market-data ingest layer is complete** — a typed `Event` representation, a
> validated DBN (Databento MBO) wire parser, and a memory-mapped reader (measured
> ~2.1× faster than streaming), unit-tested, fuzzed, and benchmarked. The **limit
> order book is underway**: a map-based reference ("oracle") that reconstructs a full
> 3.5M-event MSFT session cleanly and is **golden-validated against Databento
> `mbp-10` at 100.0000%** of settled states (ADR 0027), plus the fast cache-conscious
> book — a per-side windowed ring buffer whose core operations (add/cancel, O(1) best
> bid/ask, window slide) and event-apply driver are **hand-written by the author** and
> unit-tested. The **differential test** against the oracle (ADR 0013) is **wired and
> running but currently red**: it aborts early on a known gap — the fast book has no
> overflow map yet, so it drops price levels outside its window. Closing that gap is
> the active task. Still ahead after it: the matching loop, the queue-aware fill
> model, and the public backtest API. See [`docs/STATUS.md`](docs/STATUS.md) for the
> live, detailed state; how the project is developed — teach-first, core hand-written
> — is under [Acknowledgements](#acknowledgements).

## Vision

One keystone C++ core, built to be reused rather than read once:

```
                        C++ CORE
      Limit Order Book + price-time matching engine
      + MBO market-data replay + queue-aware fills
                            │
          ┌─────────────────┴─────────────────┐
          ▼                                   ▼
     TOOLKIT SURFACE                    SYSTEMS DEPTH
  Python API others can                latency + cache
  point at their own data              + hot-path rigour
          │                                   │
          └─────────────────┬─────────────────┘
                            ▼
        Maker-style backtests whose fills are earned,
           not assumed — and defensible end to end
```

**Why this exists.** Most accessible backtesting tooling models fills from L1/L2
snapshots: if the price trades at or through your limit, you filled. For passive,
maker-side strategies that assumption is the single biggest source of fantasy
returns — it quietly grants you a fill that, in the real queue, hundreds of orders
ahead of you would have taken first. Modelling the queue from MBO data is the
difference between a backtest that flatters a strategy and one that can disappoint
it honestly.

**Intended audience.** Anyone researching passive or mixed execution who needs fill
realism they can inspect and argue with. That is a change of audience, not of
standard: the toolkit is only worth using if its internals hold up to exactly the
scrutiny they were built for.

## Design philosophy

- **Pure C++ core, isolated from Python.** The core is a standalone static
  library with *no* Python dependency, so it can be unit-tested and
  latency-benchmarked in isolation. The pybind11 module is a separate target that
  links it. (This boundary already exists in the skeleton.)
- **Realistic fills over convenient fills (planned).** Backtests will use
  queue-position-aware fill modeling driven by real market-by-order (MBO) data,
  not mid-price or parametric approximations. This is the toolkit's reason to
  exist, and it is the part not yet built — see the status note above.
- **Correctness is proven by differential test, not asserted.** The fast book is
  only "correct" insofar as it matches a slow, obviously-correct map-based oracle
  event for event — and that oracle is itself golden-validated against the venue's
  own `mbp-10` book (ADR 0013, ADR 0027). Every performance claim is measured, and
  the measurement lives in `docs/`.
- **Reusable means an API and an honest contract, not just working code.** Growing
  into a toolkit means the surface others point at their own data must be
  documented, versioned, and clear about what it does *not* model. Scope is allowed
  to grow; unproven claims are not.
- **No claim without a defense.** A component is "done" only when its design
  decisions can be explained end-to-end, cold. This predates the toolkit framing
  and outranks it: if a choice cannot be defended, it does not ship, however
  convenient it would be for the roadmap.

## Architecture

```
trading-sim/
├── core/                 # C++ core (pure C++, no Python)
│   ├── include/          #   public headers (trading_sim/…)
│   ├── src/              #   implementation
│   └── bindings/         #   pybind11 ONLY — the C++↔Python boundary, isolated here
├── research/             # Python research layer
│   ├── strategies/       #   trading strategies
│   ├── signals/          #   signal / feature generation
│   └── backtest/         #   backtest harness that drives the core
├── tests/
│   ├── cpp/              #   CTest unit tests for the core
│   └── python/           #   pytest (imports the compiled binding)
├── data/                 # gitignored market data (see data/README.md to obtain)
├── docs/                 # design notes / ADRs
├── CMakeLists.txt        # single source of truth for the C++ build
├── pyproject.toml        # scikit-build-core drives CMake on `pip install`
└── .github/workflows/    # CI: build, ctest, pytest, clang-tidy, ruff, mypy
```

Build / dependency wiring:

```
            ┌─────────────────────────────┐
            │   research/  (Python)       │
            │   signals · strategies ·    │
            │   backtest                  │
            └─────────────┬───────────────┘
                          │  import trading_sim
            ┌─────────────▼───────────────┐
            │   core/bindings (pybind11)  │   ← only place Python meets C++
            └─────────────┬───────────────┘
                          │  links
            ┌─────────────▼───────────────┐
            │   trading_sim_core (C++)    │   ← pure C++, unit-tested alone
            │   ingest ✓ · order book 🚧 ·│
            │   matching · fills (planned)│
            └─────────────────────────────┘
```

## Build

**Requirements:** a C++23 toolchain, CMake ≥ 3.20 + Ninja, and Python ≥ 3.10
(developed on 3.14).

> **Windows/MSVC:** run every build from a Visual Studio developer shell
> (`vcvars64.bat`) so `cl`, `cmake`, and `ninja` are on `PATH`. The project is
> built and verified with MSVC 19.5x (VS Build Tools), which is ABI-matched to the
> MSVC-built CPython it binds against.

### C++ core + tests (standalone CMake)

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

### Python package (builds the C++ core + binding via scikit-build-core)

```bash
pip install .
python -c "import trading_sim; print(trading_sim.ping())"
pytest tests/python
```

For an editable dev install (Python-side edits picked up immediately; re-run
after C++ changes to rebuild the extension):

```bash
pip install --no-build-isolation -Cbuild-dir=build/skbuild -e .
```

> Avoid scikit-build-core's `-Ceditable.rebuild=true` on Windows/MSVC: it shells
> out to `cmake` on *every import*, which fails unless every `python` invocation
> runs inside the VS developer shell. The plain editable install above imports
> from any shell.

### Lint + types

```bash
ruff check research tests
mypy research
```

## How the build is wired (the 30-second interview answer)

- **One CMake source of truth.** `CMakeLists.txt` defines a pure-C++ static lib
  (`trading_sim_core`), a pybind11 module (`trading_sim`) that links it, and a
  CTest target. `scikit-build-core` (via `pyproject.toml`) drives that *same*
  CMake for `pip install`, so there's no second build description to maintain.
- **Clean Python boundary.** Only `core/bindings/` includes Python; the core has
  no interpreter dependency and is tested on its own.
- **Portable optimizer flags.** Release uses `-O3 -march=native` on GCC/Clang and
  the MSVC analogues (`/O2 /arch:AVX2`), selected in CMake.

## Roadmap

A high-level view; the live, detailed checklist lives in
[`docs/STATUS.md`](docs/STATUS.md).

| Phase | Component | Status |
|-------|-----------|--------|
| 0  | Repo skeleton, build system, CI, binding | ✅ done |
| 1  | Market-data (MBO) ingest: typed `Event` + DBN parser + mmap reader | ✅ done |
| 2  | Limit order book: map oracle + fast windowed-ring core | 🚧 in progress |
| 2  | Matching engine (price-time priority) | 🔲 planned (author-written) |
| 2  | Queue-position-aware fill model | 🔲 planned (author-written) |
| 3  | Latency benchmarking + optimization | 🔲 planned |
| 3  | Research framework (walk-forward, DSR) + a strategy | 🔲 planned |
| 4  | Paper deployment + track record | 🔲 planned |

## Acknowledgements

Built with [Claude Code](https://claude.com/claude-code) (Anthropic) as a pair
programmer and, more importantly, as a **teacher**. The working agreement is
deliberate and the order matters: Claude explains each concept and its design
trade-offs *before* any code is written; the performance-critical core — the limit
order book, the matching loop, queue-position and fill logic — is **hand-written
by me**, with Claude limited to teaching, review, and debugging on those parts;
and nothing is treated as "done" until I can explain every line cold, unaided.

The AI compressed the learning curve on low-latency C++ and market-data
internals. The design decisions, and the understanding behind them, are my own —
which is the entire point of the project.

## License

MIT — see [LICENSE](LICENSE).
