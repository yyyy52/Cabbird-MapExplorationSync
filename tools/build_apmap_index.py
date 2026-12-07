#!/usr/bin/env python3
"""Build the compact point index used by the Cabbird APbetterMap bridge.

Input is the APbetterMap `maps/poi` directory (the files shipped in
APbetterMap-assets-*.zip).  Output is a UTF-8 TSV:

    region  sceneId  worldAreaId  mapId  apbetterId  markerType  category  name  x  y  z  primary  playableId

Only "primary" points are directly queryable by `worldmap_XXX.json:<raw id>`.
Child chest points such as `worldmap_100.json:300300:playable:10039:25` are
also included (primary=0) so the runtime chest scanner can match them by world
coordinates. Other child categories are intentionally omitted.

Usage:
    python tools/build_apmap_index.py --poi-dir path/to/maps/poi \
        --out plugins/MapExplorationSync/assets/apmap-points.tsv
"""
from __future__ import annotations

import argparse
import base64
import gzip
import json
from pathlib import Path
import re
from typing import Iterable

# APbetterMap region id -> POI data file.  Keep in sync with bsm/poi.py.
FILES = {
    "xysg": "tc-100000.js",
    "fls": "tc-101000.js",
    "xll": "tc-200000.js",
}
RECEIVE = re.compile(r'window\.TCMapData\.receive\("[^"]+","([^"]+)"\)')


def decode_poi(path: Path) -> dict:
    text = path.read_text(encoding="utf-8")
    match = RECEIVE.search(text)
    if not match:
        raise ValueError(f"{path}: not an APbetterMap POI file")
    return json.loads(gzip.decompress(base64.b64decode(match.group(1))))


def tsv_safe(value: object) -> str:
    return str(value or "").replace("\t", " ").replace("\r", " ").replace("\n", " ").strip()


def rows(poi_dir: Path) -> Iterable[str]:
    for region, filename in FILES.items():
        payload = decode_poi(poi_dir / filename)
        scene_id = int(payload["sceneId"])
        world_area_id = int(payload["worldAreaId"])
        source = tsv_safe(payload.get("sourceVersion"))
        yield f"# source={source} region={region} scene={scene_id} worldArea={world_area_id}\n"
        for point in payload["points"]:
            if point.get("markerType") == "spawner":
                continue
            raw = point.get("raw") or {}
            raw_id = str(raw.get("id") or "")
            point_id = str(point.get("id") or "")
            prefix, sep, suffix = point_id.partition(":")
            # Only the main world-map point.  Child/path/playable points share
            # the parent's raw id and are not safe to infer completion from.
            primary = bool(raw_id and sep and suffix == raw_id and prefix.endswith(".json"))
            playable_child_categories = {
                "拍照点", "解谜(雷)", "解谜(风)", "解谜(水)", "乌咪", "闪光调查点",
            }
            if not primary:
                category = point.get("categoryLabel") or ""
                if (point.get("markerType") != "chest" and category != "宝箱" and
                        not (category in playable_child_categories and playable_id)):
                    continue
            playable_id = raw.get("expandId") or raw.get("playableId") or 0
            if not primary:
                marker = ":playable:"
                at = point_id.find(marker)
                if at >= 0:
                    tail = point_id[at + len(marker):].split(":", 1)[0]
                    if tail.isdigit():
                        playable_id = int(tail)
            xyz = point.get("xyz") or (0, 0, 0)
            try:
                x, y, z = (float(xyz[0]), float(xyz[1]), float(xyz[2]))
            except (TypeError, ValueError, IndexError):
                x = y = z = 0.0
            yield "\t".join((
                region,
                str(scene_id),
                str(world_area_id),
                raw_id,
                tsv_safe(point_id),
                tsv_safe(point.get("markerType")),
                tsv_safe(point.get("categoryLabel")),
                tsv_safe(point.get("displayName")),
                f"{x:.6f}", f"{y:.6f}", f"{z:.6f}",
                "1" if primary else "0",
                str(int(playable_id or 0)),
            )) + "\n"


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--poi-dir", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("w", encoding="utf-8", newline="\n") as output:
        output.writelines(rows(args.poi_dir))
    print(f"wrote {args.out} ({args.out.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
