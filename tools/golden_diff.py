#!/usr/bin/env python3
"""Golden validation of the map-book oracle against Databento's mbp-10 (ADR 0027).

The oracle reconstructs the book from the raw MBO event stream; Databento's mbp-10
schema is the SAME session's book, computed independently by the venue/vendor. If
our reconstruction is correct, our top-of-book after each event must equal theirs.
This is the "trust the ruler before you measure" step: only a validated oracle can
serve as the reference the fast book is differentially tested against (ADR 0013).

    # 1. dump our post-event BBO (C++):
    build/Release/dump_bbo.exe data/MSFT/xnas-itch-20260511.mbo.dbn > our_bbo.csv
    # 2. diff against the golden mbp-10:
    python tools/golden_diff.py data/MSFT/xnas-itch-20260511.mbp-10.dbn our_bbo.csv

ALIGNMENT. There is no unique join key (sequence, ts_recv and (ts_event,sequence)
all repeat), and mbp-10 is a SUBSET of MBO events (it emits only when the top-10
moves) with a REWRITTEN action alphabet (A/C/T only — Modifies folded, Fills
dropped). So we align on (ts_recv, sequence) — enough to pin the event without
depending on the action relabeling — de-duplicating each side to its LAST row per
key (the state after the whole same-timestamp batch is applied, which is what an
mbp-10 snapshot reflects). Every golden row we can key into our dump is checked;
keys we cannot find are reported, not hidden.

EMPTY SIDE. Databento encodes "no bid/ask" as INT64_MAX price / 0 size; dump_bbo
emits the same sentinel for the oracle's empty side, so the two compare directly.
"""
import sys
import databento as db
import pandas as pd

INT64MAX = 9223372036854775807
KEY = ["ts_recv", "sequence"]
# our dump column  ->  golden mbp-10 column
FIELDS = {
    "bid_px": "bid_px_00",
    "bid_sz": "bid_sz_00",
    "ask_px": "ask_px_00",
    "ask_sz": "ask_sz_00",
}


def load_golden(path):
    df = (
        db.DBNStore.from_file(path)
        .to_df(price_type="fixed", pretty_ts=False)
        .reset_index()
    )
    cols = KEY + list(FIELDS.values())
    return df[cols]


def main():
    if len(sys.argv) != 3:
        sys.exit(f"usage: {sys.argv[0]} <golden.mbp-10.dbn> <our_bbo.csv>")
    golden_path, ours_path = sys.argv[1], sys.argv[2]

    golden = load_golden(golden_path)
    ours = pd.read_csv(ours_path)

    print(f"golden rows : {len(golden):>10,}")
    print(f"our events  : {len(ours):>10,}")

    # Collapse each key to its final row (post-batch state). keep='last' matches the
    # snapshot semantics of an mbp-10 row: the book AFTER that (ts_recv,sequence).
    g_dup = int(golden.duplicated(KEY).sum())
    o_dup = int(ours.duplicated(KEY).sum())
    golden = golden.drop_duplicates(KEY, keep="last")
    ours = ours.drop_duplicates(KEY, keep="last")
    print(f"dup keys    : golden={g_dup:,}  ours={o_dup:,}  (collapsed to last)")

    merged = golden.merge(ours[KEY + list(FIELDS)], on=KEY, how="left",
                          indicator=True)
    matched = merged["_merge"] == "both"
    n_matched = int(matched.sum())
    n_missing = int((~matched).sum())
    print(f"aligned     : {n_matched:>10,} / {len(golden):,} golden rows"
          f"   ({n_missing:,} had no matching event in our dump)")

    m = merged[matched]
    # Field-by-field agreement over the aligned rows.
    ok = pd.Series(True, index=m.index)
    per_field = {}
    for ours_col, gold_col in FIELDS.items():
        agree = m[ours_col] == m[gold_col]
        per_field[ours_col] = int((~agree).sum())
        ok &= agree

    n_ok = int(ok.sum())
    n_bad = int((~ok).sum())
    print("\n--- top-of-book agreement over aligned rows ---")
    for f, bad in per_field.items():
        print(f"  {f:<7} mismatches: {bad:,}")
    print(f"  ALL FOUR agree  : {n_ok:,} / {n_matched:,}"
          f"   ({100.0 * n_ok / max(n_matched,1):.4f}%)")
    print(f"  rows with any mismatch: {n_bad:,}")

    if n_bad:
        print("\n--- first 10 mismatching rows (ours vs golden) ---")
        bad = m[~ok].head(10)
        for _, r in bad.iterrows():
            print(f"  ts_recv={r.ts_recv} seq={r.sequence}")
            for ours_col, gold_col in FIELDS.items():
                mark = "" if r[ours_col] == r[gold_col] else "   <-- differs"
                print(f"     {ours_col:<7} ours={r[ours_col]:>15}"
                      f"   golden={r[gold_col]:>15}{mark}")

    # Exit non-zero if the oracle disagrees anywhere it could be checked, or if we
    # could not align a meaningful fraction of the golden feed.
    clean = (n_bad == 0) and (n_missing == 0)
    print("\nRESULT:", "PASS — oracle matches the golden feed" if clean
          else "MISMATCH — see above")
    sys.exit(0 if clean else 1)


if __name__ == "__main__":
    main()
