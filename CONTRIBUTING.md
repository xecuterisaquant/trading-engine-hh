# Contributing

## Setup

Follow the build steps in the [README](README.md). For the Python tools and checks:

```bash
pip install ".[dev,validation]"
pytest tests/python
ruff check tools tests
mypy tools
```

If a step does not work as written, fixing the instructions is a good first pull request.

## Rules

1. **Simple first.** Add speed or generality only with a measurement showing it is needed.
2. **Nothing unused.** No function, option or class without something that uses it now.
3. **Prove it.** New behaviour comes with a test that fails without it. Anything that affects the book or fills
   is also checked on real data. Speed claims come with a benchmark.
4. **Fail loudly.** Bad input stops with a clear error or is counted. It never quietly changes a result.
5. **Comments say why**, in a line or two. Longer reasoning goes in `docs/decisions/`.
6. **One thing per pull request**, small enough to review in about 15 minutes.
7. **Explain it.** The author explains the change, and the reviewer explains it back before approving. Using AI is
   fine. Not understanding what it wrote is not.

## Pull requests

Branch from `main`. CI must pass on Linux and Windows. Say what changed, why, and how you checked it.

If you rejected a reasonable alternative, add a short record to `docs/decisions/`, using a recent one as a model.

## Data

Never commit market data or API keys. Everything in `data/` except its README is ignored by git. Tests use small
made-up data.
