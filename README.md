# trading-sim

[![CI](https://github.com/xecuterisaquant/trading-engine-hh/actions/workflows/ci.yml/badge.svg)](https://github.com/xecuterisaquant/trading-engine-hh/actions/workflows/ci.yml)

An open-source toolkit for backtesting on order-by-order (L3) US equities data, in C++ with a Python interface.

When you place a limit order, you join a queue. Whether you trade depends on how many shares are ahead of
you. Price-level data hides that, so most backtests have to guess it. Order-by-order data shows every order,
so your place among the displayed orders can be counted.

**Status: early.** Reading data, rebuilding the order book, tracking queue position and filling simulated orders
work in C++ and are checked against real data. Latency and the Python interface are not built yet, so you cannot run
a full backtest with this today.

## What works

| Piece | Evidence |
|---|---|
| Reading Databento MBO files (DBN version 1) | Unit tests, a fuzz test, and a [benchmark](docs/benchmarks/baseline.md): about 53 million events per second, memory-mapped, on one desktop |
| Rebuilding the order book | Best bid and ask, price and size, equal Databento's own `mbp-10` book at every settled moment of two full sessions: MSFT (1,344,890) and AAL (173,944), 2026-05-11 |
| Queue position and fills of a simulated order | Shares ahead and every fill equal a second implementation of the same [rules](docs/decisions/0030-when-a-simulated-order-fills.md) after every event: 9,940 simulated orders on four stocks, 2026-05-11 |

## What comes next

1. Order and data latency
2. Python: step through a day, get book features as tables, ask when an order would have filled, run a strategy
3. A report on where a strategy breaks as latency, size and queue position change
4. A measurement of how far price-level (L2) queue estimates are from the L3 answer

See [docs/STATUS.md](docs/STATUS.md) for detail and known gaps.

## Build

You need a C++23 compiler, CMake 3.20 or later, and Python 3.10 or later with `pybind11`.

```bash
pip install pybind11
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

CI runs this on Linux (GCC) and Windows (Visual Studio). `pip install .` builds the Python module, which for
now only confirms that the build works.

## Try it on real data

Market data is not included. [data/README.md](data/README.md) explains how to get a file. Decompress it, then:

```bash
build/Release/replay_book data/MSFT/xnas-itch-20260511.mbo.dbn
```

On Linux the programs are in `build/`. To repeat the checks, see [tools/golden_diff.py](tools/golden_diff.py)
for the book and [tools/check_fills.cpp](tools/check_fills.cpp) for queue position and fills.

## Layout

| Folder | Contents |
|---|---|
| `core/` | The C++ library, and its Python binding in `core/bindings/` |
| `tools/` | Programs that replay, check and measure real data |
| `tests/` | C++ and Python tests |
| `bench/`, `fuzz/` | Benchmark and optional Clang fuzzer |
| `docs/decisions/` | Why each significant choice was made |

## Limits

- Displayed orders only. Hidden orders are not in the feed.
- One exchange at a time. US stocks trade on many, and a Nasdaq file shows only Nasdaq.
- Replayed history does not react to your orders.
- `core/include/trading_sim/book.hpp` is an unfinished faster order book. Use `map_order_book.hpp`.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). This project is built with help from
[Claude Code](https://claude.com/claude-code); whoever opens a pull request must be able to explain it.

## License

MIT. See [LICENSE](LICENSE).
