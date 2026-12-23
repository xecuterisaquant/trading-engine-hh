"""The book check must fail on real errors and ignore half-delivered events."""

import sys
from pathlib import Path

import pandas as pd

sys.path.insert(0, str(Path(__file__).parents[2] / "tools"))

from golden_diff import compare, passes  # noqa: E402

SETTLED, MID_EVENT = 128, 0


def golden(*rows: tuple[int, int, int]) -> pd.DataFrame:
    """Rows of (sequence, flags, bid size); the other book fields are constant."""
    return pd.DataFrame(
        [
            {"ts_recv": 1, "sequence": s, "flags": f, "bid_px_00": 100, "bid_sz_00": size,
             "ask_px_00": 101, "ask_sz_00": 5}
            for s, f, size in rows
        ]
    )


def ours(*rows: tuple[int, int]) -> pd.DataFrame:
    """Rows of (sequence, bid size)."""
    return pd.DataFrame(
        [
            {"ts_recv": 1, "sequence": s, "bid_px": 100, "bid_sz": size, "ask_px": 101, "ask_sz": 5}
            for s, size in rows
        ]
    )


def test_matching_books_pass() -> None:
    assert passes(compare(golden((1, SETTLED, 10), (2, SETTLED, 20)), ours((1, 10), (2, 20))))


def test_mid_event_difference_is_ignored() -> None:
    assert passes(compare(golden((1, MID_EVENT, 99), (2, SETTLED, 20)), ours((1, 10), (2, 20))))


def test_settled_difference_fails() -> None:
    assert not passes(compare(golden((1, SETTLED, 11)), ours((1, 10))))


def test_missing_row_fails_even_mid_event() -> None:
    assert not passes(compare(golden((1, MID_EVENT, 10), (2, SETTLED, 20)), ours((2, 20))))


def test_last_row_of_a_key_is_the_one_compared() -> None:
    assert passes(compare(golden((1, SETTLED, 10)), ours((1, 7), (1, 10))))


def test_nothing_settled_is_not_a_pass() -> None:
    assert not passes(compare(golden((1, MID_EVENT, 10)), ours((1, 10))))
