#!/usr/bin/env python3
"""Check our reconstructed top of book against Databento's mbp-10 for the same day (ADR 0027).

    build/Release/dump_bbo.exe day.mbo.dbn > our_bbo.csv
    python tools/golden_diff.py day.mbp-10.dbn our_bbo.csv

Rows are matched on (ts_recv, sequence), keeping the last row of each key on both sides.
Action is not part of the key because mbp-10 relabels modifies and drops fills.

Only SETTLED rows decide the result. One exchange event can arrive as several records, and
Databento sets the F_LAST flag on the final one. Before that record the two feeds can
legitimately show different halves of the same update, so those rows are counted but not judged.

An empty side is INT64_MAX price and zero size in both inputs.
"""

import sys

import pandas as pd

KEY = ["ts_recv", "sequence"]
FIELDS = {
    "bid_px": "bid_px_00",
    "bid_sz": "bid_sz_00",
    "ask_px": "ask_px_00",
    "ask_sz": "ask_sz_00",
}
F_LAST = 128


def load_golden(path: str) -> pd.DataFrame:
    import databento as db  # only needed to decode the file, so the comparison tests without it

    frame = db.DBNStore.from_file(path).to_df(price_type="fixed", pretty_ts=False)
    return frame.reset_index()[[*KEY, "flags", *FIELDS.values()]]


def compare(golden: pd.DataFrame, ours: pd.DataFrame) -> pd.DataFrame:
    """One row per golden key, with columns `found`, `settled` and `agrees`."""
    golden = golden.drop_duplicates(KEY, keep="last")
    ours = ours.drop_duplicates(KEY, keep="last")
    rows = golden.merge(ours[[*KEY, *FIELDS]], on=KEY, how="left", indicator=True)
    rows["found"] = rows["_merge"] == "both"
    rows["settled"] = (rows["flags"].astype(int) & F_LAST) != 0
    rows["agrees"] = rows["found"]
    for our_column, golden_column in FIELDS.items():
        rows["agrees"] &= rows[our_column] == rows[golden_column]
    return rows


def passes(rows: pd.DataFrame) -> bool:
    """Every golden row was found, and every settled one agrees. No settled rows is a failure."""
    settled = rows[rows["settled"]]
    return bool(len(settled) and rows["found"].all() and settled["agrees"].all())


def main() -> int:
    if len(sys.argv) != 3:
        print(f"usage: {sys.argv[0]} <golden.mbp-10.dbn> <our_bbo.csv>", file=sys.stderr)
        return 2

    rows = compare(load_golden(sys.argv[1]), pd.read_csv(sys.argv[2]))
    settled = rows[rows["settled"]]
    unsettled = rows[~rows["settled"]]
    wrong = settled[~settled["agrees"]]

    print(f"golden rows      : {len(rows):,} ({(~rows['found']).sum():,} not found in our dump)")
    print(f"settled rows     : {len(settled):,} ({len(wrong):,} disagree)")
    differ = (~unsettled["agrees"]).sum()
    print(f"mid-event rows   : {len(unsettled):,} ({differ:,} differ, expected)")
    if len(wrong):
        print("\nfirst disagreements:")
        print(wrong[[*KEY, *FIELDS, *FIELDS.values()]].head(10).to_string(index=False))

    ok = passes(rows)
    print("\nRESULT:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
