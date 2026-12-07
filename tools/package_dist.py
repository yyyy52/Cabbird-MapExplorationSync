#!/usr/bin/env python3
"""Assemble the portable installer zip from a built/installed package."""
from __future__ import annotations

import argparse
import json
import shutil
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile


def copy_package(source: Path, destination: Path) -> None:
    if destination.exists():
        shutil.rmtree(destination)
    destination.mkdir(parents=True)
    for name in ("plugin.dll", "manifest.json"):
        shutil.copy2(source / name, destination / name)
    for name in ("assets", "locales"):
        shutil.copytree(source / name, destination / name)


def zip_tree(source: Path, output: Path, root: str) -> None:
    with ZipFile(output, "w", ZIP_DEFLATED) as archive:
        for path in sorted(source.rglob("*")):
            if path.is_file():
                archive.write(path, arcname=str(Path(root) / path.relative_to(source)))
    print(f"{output} {output.stat().st_size}")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--package", required=True, help="built packages/MapExplorationSync directory")
    parser.add_argument("--out", default="dist", help="output directory")
    parser.add_argument("--source", default=".", help="source tree")
    args = parser.parse_args()

    package = Path(args.package).resolve()
    source = Path(args.source).resolve()
    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)

    staging = out / "installer"
    if staging.exists():
        shutil.rmtree(staging)
    staging.mkdir()
    copy_package(package, staging / "MapExplorationSync")
    for name in ("Install.ps1", "Test-Install.ps1", "README.txt"):
        shutil.copy2(source / "installer" / name, staging / name)
    shutil.copy2(source / "README.md", staging / "README.md")
    if (source / "docs").is_dir():
        shutil.copytree(source / "docs", staging / "docs")

    manifest = json.loads((package / "manifest.json").read_text(encoding="utf-8"))
    version = manifest["version"]
    zip_tree(staging, out / f"Cabbird-MapExplorationSync-{version}-installer.zip", "")

    # The pluginmaster release ZIP must contain manifest.json/plugin.dll at its
    # root, not a wrapper directory.
    release = out / f"{manifest['id']}-{version}.zip"
    with ZipFile(release, "w", ZIP_DEFLATED) as archive:
        for path in sorted((staging / "MapExplorationSync").rglob("*")):
            if path.is_file():
                archive.write(path, arcname=str(path.relative_to(staging / "MapExplorationSync")))
    print(f"{release} {release.stat().st_size}")

    src_staging = out / "source"
    if src_staging.exists():
        shutil.rmtree(src_staging)
    shutil.copytree(source, src_staging, ignore=shutil.ignore_patterns("build", ".build", "dist", ".temp", ".git", "__pycache__"))
    zip_tree(src_staging, out / f"Cabbird-MapExplorationSync-{version}-src.zip", "Cabbird-MapExplorationSync")


if __name__ == "__main__":
    main()
