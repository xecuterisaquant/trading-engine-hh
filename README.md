# trading-sim

A from-scratch trading-systems project: a **C++ limit-order-book matching engine
and market-data replay simulator**, with a **Python research layer** for strategy
development and validation, bridged by **pybind11**. Built for correctness and
**defensibility** — every component is designed to be explained and reasoned
about on a whiteboard, not just to run.

> **Status: early build, active.** The skeleton (build system, C++↔Python binding,
> CI) is green. The **market-data ingest layer is complete** — a typed `Event`
> representation, a validated DBN (Databento MBO) wire parser, and a memory-mapped
> reader (measured ~2.1× faster than streaming), unit-tested, fuzzed, and
> benchmarked. The **limit order book is now underway**: a map-based reference
> ("oracle") that reconstructs a full 3.5M-event MSFT session cleanly, plus the
> fast cache-conscious book — a per-side windowed ring buffer whose core operations
> (add/cancel, O(1) best bid/ask, window slide) are **hand-written by the author**
> and unit-tested. Still ahead: validating the fast book against the oracle
> (differential test), the matching loop, and the queue-aware fill model. See
> [`docs/STATUS.md`](docs/STATUS.md) for the live, detailed state; how the project
> is developed — teach-first, core hand-written — is under
> [Acknowledgements](#acknowledgements).

## Vision

One keystone C++ core serves two stories, then forks:

```
                C++ CORE
   Limit Order Book + price-time matching engine
   + market-data replay + queue-aware fills
                        │
        ┌───────────────┴────────────────┐
        ▼                                 ▼
   HFT FORK                          SYSTEMATIC FORK
   latency + systems depth          research + validation on top
        │                                 │
        └───────────────┬────────────────┘
                        ▼
        Paper deployment + honest track record
```

## Design philosophy

- **Pure C++ core, isolated from Python.** The core is a standalone static
  library with *no* Python dependency, so it can be unit-tested and
  latency-benchmarked in isolation. The pybind11 module is a separate target that
  links it. (This boundary already exists in the skeleton.)
- **Realistic fills over convenient fills (planned).** Backtests will use
  queue-position-aware fill modeling driven by real market-by-order (MBO) data,
  not mid-price or parametric approximations.
- **No claim without a defense.** A component is "done" only when its design
  decisions can be explained end-to-end, cold.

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
