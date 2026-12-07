#!/usr/bin/env python3
"""Fast integrity checks for the bundled APbetterMap point index."""
from __future__ import annotations

import math
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
INDEX = ROOT / "plugins" / "MapExplorationSync" / "assets" / "apmap-points.tsv"

EXPECTED = {
    "宝箱", "挑战", "场景玩法", "拍照点", "观景点", "探索挑战",
    "奇波解谜", "解谜(雷)", "解谜(风)", "解谜(水)", "星律",
    "乌咪", "阅读物", "精装典籍",
}


def main() -> None:
    rows = []
    for line in INDEX.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        fields = line.split("\t")
        assert len(fields) >= 13, f"short row: {line[:80]}"
        rows.append(fields)
    assert len(rows) > 15000, f"index too small: {len(rows)}"
    ids = [row[4] for row in rows]
    assert len(ids) == len(set(ids)), "duplicate APbetterMap ids"
    categories = {row[6] for row in rows}
    missing = EXPECTED - categories
    assert not missing, f"missing permanent categories: {sorted(missing)}"
    for row in rows:
        assert math.isfinite(float(row[8]))
        assert math.isfinite(float(row[9]))
        assert math.isfinite(float(row[10]))
        if row[11] == "0" and row[6] == "宝箱":
            assert ":playable:" in row[4], row[4]
            assert int(row[12]) > 0, row[4]
    print(f"index OK: {len(rows)} rows, {len(categories)} categories")


if __name__ == "__main__":
    main()
