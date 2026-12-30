# `buildkit` Incremental Build Granularity & 7-Gate Wrapper — `#71` Observation (2026-12-30)

- **Scope**: Purely inside `UniXNU-enuma/profiles/enuma/` (zero edits to `../buildkit/` or `../UniXNU/`, zero `-Wno-*` added).
- **Image**: `out/current/bootimg-0.bin` (`182,534,144` B / `174.08 MiB`, limit `<= 176 MiB`, headroom `2,015,232` B / `1.92 MiB`).
- **Default Boot Switch**: `enuma-baseband=0` (verified in `profiles/enuma/boot_args.json`).

## 1. Changes Implemented

1. **XNU Incremental Parallelism (`profiles/enuma/xnu-objects.py`)**
   - Bumped build parallelism from `-j8` to `-j{min(os.cpu_count() or 8, 16)}`.
   - Verified existing `preserve_generated_times()` / `restore_unchanged_times()` already use `os.utime()` + `rsync --checksum` so unchanged sources keep prior `mtime`.
2. **Board Driver `ccache` Wrapper (`profiles/enuma/bindings_common.py`)**
   - Added `_ccache_wrap()` storing cache in `../.bk-cache/ccache` (`ext4` bind mount), with `ENUMA_DISABLE_CCACHE=1` opt-out and assembly (`.s`/`.S`) skip.
   - Matched `"clang" in exe` so `bk-ccache-cross-clang` invocations are cached properly.
3. **Decoupled `boot-args` (`profiles/enuma/boot_args.json`, `package.py`, `profile.json`)**
   - Extracted `KERNEL_ARGS` / `PERF_OMIT_KERNEL_ARGS` into `profiles/enuma/boot_args.json` and referenced it **only** under `payload` inputs.
4. **Deterministic Archives Audit**
   - Audited all `ar` / `llvm-ar` invocations across `profiles/enuma/*.py`; all already use `rcsD` or `rD`.
5. **7-Gate Automated Entry (`profiles/enuma/run-build.sh`)**
   - Added `--verify` and `--gates-only` modes (preserving legacy `<out-dir> <cmd>` mode):
     1. `.bk-cache` / `.bk-work` `ext4` bind-mount check
     2. `bk check inputs --profile profiles/enuma/profile.json --deny-history`
     3. `buildkit` build via `profiles/enuma/build.py`
     4. Hard size gate `out/current/bootimg-0.bin <= 176 MiB`
     5. Default `enuma-baseband=0` guard
     6. `UniXNU/scripts/porting-record.py check --device .`
     7. `bash scripts/run_host_c_tests.sh` (ASan+UBSan) + Python `unittest` (`PYTHONPATH=/mnt/d/Code/PortingiOS/buildkit`)

## 2. Empirical Incremental Timing Results

| Case | Description | Wall Time | Nodes Executed / Reused | `ccache` Stats |
| --- | --- | --- | --- | --- |
| Warmup | First build after enabling `ccache` matcher | `139s` | 10 executed / 59 reused | `0 / 101` (`0.00%`, populated) |
| **Case ①** | 1-line comment in `patches/xnu/enuma-sandbox-metal-cache.patch` | `500s` | 67 executed / 2 reused | — |
| **Case ②** | 1-line comment in `package/baseband/EnumaBasebandDriver.cpp` | **`73s`** (`-47.5%` vs warmup) | 6 executed / 63 reused | **`52 / 52` (`100.0%`, 51 direct + 1 preprocessed)** |
| **Case ③** | `profiles/enuma/boot_args.json` only | **`60s`** (prior ~81–119s) | 3 executed (`payload`, `ramdisk`, `bootimg`) / 66 reused | — |

### Key Finding from Case ①
- Even with `os.utime()` + `-j16` inside `xnu-objects.py`, modifying any single file inside `patches/xnu/` still invalidates `headers` and `sdk-headers` because both nodes declare `patches/xnu` in their `inputs`. That cascades through `xnu-objects`, `bootstrap-*`, `board-drivers`, `final-*`, and `bootimg`.
- Future follow-up (if further Case ① speedup is desired): split non-header `.c` patches out of `headers` / `sdk-headers` inputs.
