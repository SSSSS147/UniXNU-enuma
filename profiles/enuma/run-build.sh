#!/usr/bin/env bash
# Legacy launcher mode: run-build.sh <new-output-directory> <command> [args...]
# One-shot gate mode:   run-build.sh [--verify | --gates-only]
set -u

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_DIR=$(cd -- "$SCRIPT_DIR/../.." && pwd)
ENUMA_DIR=$(cd -- "$REPO_DIR/.." && pwd)
BUILDKIT_DIR="${BUILDKIT_DIR:-$ENUMA_DIR/../buildkit}"
UNIXNU_DIR="${UNIXNU_DIR:-$ENUMA_DIR/../UniXNU}"
CACHE_ROOT="${ENUMA_CACHE_ROOT:-$ENUMA_DIR/.bk-cache}"
WORK_ROOT="${ENUMA_WORK_ROOT:-$ENUMA_DIR/.bk-work}"
LIMIT_BYTES=$((176 * 1024 * 1024))

run_verify_gates() {
    local gates_only=$1
    set -euo pipefail
    cd -- "$REPO_DIR"

    echo "=== [1/7] EXT4 BIND MOUNTS ==="
    for dir in "$CACHE_ROOT" "$WORK_ROOT"; do
        fstype=$(findmnt -n -o FSTYPE --target "$dir" 2>/dev/null || echo "MISSING")
        echo "  $dir -> $fstype"
        if [ "$fstype" != "ext4" ]; then
            echo "FAIL: $dir must be mounted on ext4 (got: $fstype)" >&2
            exit 1
        fi
    done

    echo "=== [2/7] BK CHECK INPUTS ==="
    PYTHONPATH="$BUILDKIT_DIR" python3 -m bk check inputs \
        --profile profiles/enuma/profile.json --deny-history

    if [ "$gates_only" -eq 0 ]; then
        echo "=== [3/7] BUILD (buildkit) ==="
        t0=$(date +%s)
        ENUMA_METAL_BACKEND=native PYTHONPATH="$BUILDKIT_DIR" python3 profiles/enuma/build.py \
            --cache-root "$CACHE_ROOT" --work-root "$WORK_ROOT" --perf
        t1=$(date +%s)
        echo "  BUILD_ELAPSED_SEC=$((t1 - t0))"
    else
        echo "=== [3/7] BUILD (skipped via --gates-only) ==="
    fi

    echo "=== [4/7] BOOTIMG SIZE <= 176 MiB ==="
    BOOTIMG="$REPO_DIR/out/current/bootimg-0.bin"
    if [ ! -f "$BOOTIMG" ]; then
        echo "FAIL: missing $BOOTIMG" >&2
        exit 1
    fi
    sz=$(stat -c %s "$BOOTIMG")
    echo "  SIZE=${sz} B ($((sz / 1048576)) MiB) LIMIT=${LIMIT_BYTES} B (176 MiB) HEADROOM=$((LIMIT_BYTES - sz)) B"
    if [ "$sz" -gt "$LIMIT_BYTES" ]; then
        echo "FAIL: bootimg-0.bin exceeds 176 MiB!" >&2
        exit 1
    fi

    echo "=== [5/7] DEFAULT enuma-baseband=0 ==="
    python3 - <<'PY'
import json
from pathlib import Path
repo = Path.cwd()
ba = json.loads((repo / "profiles/enuma/boot_args.json").read_text())
bad = [a for a in ba.get("kernel_args", []) if a in ("enuma-baseband=1", "enuma-bb=1")]
if bad:
    raise SystemExit(f"FAIL: non-default baseband arg in profiles/enuma/boot_args.json: {bad}")
toml_txt = (repo / "configs/enuma_ufs_boot.toml").read_text()
if "enuma-baseband=1" in toml_txt or "enuma-bb=1" in toml_txt:
    raise SystemExit("FAIL: non-default baseband arg in configs/enuma_ufs_boot.toml")
print("  OK: default enuma-baseband=0")
PY

    echo "=== [6/7] PORTING RECORD ==="
    python3 "$UNIXNU_DIR/scripts/porting-record.py" check --device "$REPO_DIR"

    echo "=== [7/7] HOST C TESTS + PYTHON UNITTESTS ==="
    bash scripts/run_host_c_tests.sh | tail -n 10
    PYTHONPATH="$BUILDKIT_DIR" python3 -m unittest discover -s scripts/tests -p 'test_*.py'

    echo "=== ALL_ENUMA_GATES_PASS ==="
}

if [ "$#" -eq 0 ] || [ "$1" = "--verify" ]; then
    run_verify_gates 0
    exit $?
fi
if [ "$1" = "--gates-only" ]; then
    run_verify_gates 1
    exit $?
fi
if [ "$#" -lt 2 ]; then
    printf 'usage: %s [--verify | --gates-only | <new-output-directory> <command> [args...]]\n' "$0" >&2
    exit 2
fi

output=$1
shift
mkdir -- "$output" || exit 1
cd -- "$output" || exit 1
printf '%s\n' "$$" > launcher.pid || exit 1

set +e
"$@" > build.log 2>&1
rc=$?
printf '%s\n' "$rc" > exit-code || exit 1
exit "$rc"
