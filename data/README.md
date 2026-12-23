# Market data

Nothing here is tracked by git except this file. Market data is licensed, so it cannot be shared in this repo.

The tools read order-by-order (`mbo`) files from [Databento](https://databento.com), dataset `XNAS.ITCH`:

1. Create an account and request one stock for one day: schema `mbo`, encoding DBN, split by day.
2. For the book check, request schema `mbp-10` for the same stock and day.
3. Save the files in a folder per stock, for example `data/MSFT/`.
4. Decompress them: `zstd -d file.dbn.zst`.

If you use the Databento API, keep the key in the `DATABENTO_API_KEY` environment variable.
