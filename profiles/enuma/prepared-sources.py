#!/usr/bin/env python3
"""Prepare candidate source files with the pinned XNU patch series."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess


DEVICE = Path(__file__).resolve().parents[2]
REGEN = DEVICE / "profiles/enuma/regen.py"
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOC = DEVICE.parent / "UniXNU-sm8250-common"
XNU = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced"))
SOURCES = ("bsd/kern/bsd_init.c", "iokit/Kernel/IOUserClient.cpp")
DEVICE_SERIES = DEVICE / "patches/xnu/series"
SERIES = (BASE / "profiles/arch/arm64/patches/xnu/series",
          SOC / "patches/xnu/series", DEVICE / "patches/xnu/os-series",
          DEVICE_SERIES)


def _load_regen():
    spec = importlib.util.spec_from_file_location("enuma_prepared_regen", REGEN)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def apply_series(tree, series, base=BASE):
    regen = _load_regen()
    source_set = set(SOURCES)
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(tree.parent))
    for listing in series:
        for line in listing.read_text().splitlines():
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            patch = (base / "kits/XnuPrelink" / line.split("/", 1)[1]
                     if line.startswith("component:XnuPrelink/") else listing.parent / line)
            if listing == DEVICE_SERIES and not line.startswith("component:"):
                touched = regen.parse_patch_touched_files(patch)
                if not any(p in source_set for p in touched):
                    continue
            subprocess.run(["/usr/bin/git", "apply",
                            *(f"--include={name}" for name in SOURCES), str(patch.resolve())],
                           cwd=tree, env=env, check=True)


def prepare(output):
    output.mkdir()
    for name in SOURCES:
        target = output / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(XNU / name, target)
    apply_series(output, SERIES)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    prepare(args.output.resolve())


if __name__ == "__main__":
    main()
