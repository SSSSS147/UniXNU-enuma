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

| Case | Phase 0 (Orig) | Phase 1 (Patch Decouple) | **Phase 2 (P0 `payload-base` + P1 `xnu-compile-flags`)** |
| --- | --- | --- | --- |
| Warmup | — | `139s` (`10/69`, `ccache 0/101`) | — |
| **Case ①** (1-line pure `.c` XNU patch) | `500s` (`67/69` exec) | `196s` (`20/69` exec, `-60.8%`) | **`169s` (`13/70` exec, `57` reused, `-66.2%` / `2.96×`)** |
| **Case ②** (1-line `EnumaBasebandDriver.cpp`) | `139s` | `73s` (`6/69` exec, `ccache 52/52`) | **`68s` (`5/70` exec, `65` reused, `ccache 52/52 = 100.0%`)** |
| **Case ③** (`boot_args.json` only) | `~81–119s` | `60s` (`3/69` exec) | **`56s` (`2/70` exec: `payload` + `bootimg`, `68` reused)** |

### Phase 2 Implementation Details
- **P0 (`payload-base` + direct `bootimg` input)**:
  - Added cacheable `payload-base` node in `profiles/enuma/package.py` / `build.py` / `profile.json` excluding `boot_args.json`, `adt-random.bin`, and `final-prelink`.
  - `payload` copies `payload-base.img` once, generates only `kernel.macho`, `kernel.macho.adt` (fresh 256B `adt-random.bin` preserved), and `unixnu.toml`, runs full 6-check `scripts/validate_enuma_adt_gate.py`, checks FAT32 headroom, and updates those 3 files in-place via `mcopy -o -m -i` (`TZ=UTC`, `EPOCH=315532800`).
  - `bootimg` consumes `{node:payload}` directly (bypassing redundant `ramdisk` copy); `ramdisk_step` prefers `os.link()`.
  - *Honest bottleneck note*: Even with only 2 nodes (`payload`, `bootimg`) executing, Case ③ still spends **`56s`** (vs `<= 20s` goal) because `buildkit` caches/hashes/copies the `174 MiB` `payload.img` & `boot.img` across node boundaries and `/mnt/d` (9p) plus `mkbootimg` overhead.
- **P1 (`xnu-compile-flags` + 6 decoupled nodes + fail-closed drift gate)**:
  - Added `profiles/enuma/xnu-compile-flags.py` (depends only on the 7 header/meta patches, zero pure `.c` patches), invoking real `clang -MJ` to emit byte-identical `compile-records/*.json` for `IOPlatformExpert.cpo`, `kern_exec.o`, `vfs_conf.o`, and `bsd_init.o`.
  - Switched `arm-drivers`, `mockfs`, `verified-root`, `direct-board`, `gpu-binding`, and `board-drivers` from `{node:xnu-objects}` to `{node:xnu-compile-flags}` (leaving `corecrypto`, `pthread-kernel`, `pmgr-binding`, `display-binding`, `hid-binding` untouched).
  - Wired fail-closed `verify_compile_flags_match()` into `profiles/enuma/final-link.py` (`final-native`), aborting immediately on any compiler flag drift.
  - Added `scripts/tests/test_enuma_phase2_incremental.py` (`3` unit tests) and extended `test_enuma_patch_classification.py` (`xnu-compile-flags` parity guard).
