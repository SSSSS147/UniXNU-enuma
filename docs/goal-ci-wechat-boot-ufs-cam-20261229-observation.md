# 2026-12-29 Verification Observation — CI, WeChat, Boot Time, UFS 3.1, Camera Bridge

Device: Xiaomi Pad 5 Pro 5G (`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB page)
Image: `out/current/bootimg-0.bin` (`182,546,432 B`, `174.09 MiB <= 176 MiB`, temporary `fastboot boot` only).

## Summary

| Item | Result | Key Evidence |
| --- | --- | --- |
| `#56` Layer 1 CI Python tests | **Closed** | `profile.json` reordered (`bootimg` last), binding script `sha256` pins cleaned, `ci.yml` updated to `25` C tests + `test_enuma_net_log_objects.py`. Verified locally and standalone: `stage2_gates 3/3`, `unittest 32/32 OK`, TOML/hygiene PASS. |
| `#51` WeChat `xfile.framework` forensics & race fix | **Closed** | Read-only `stat`/`macho` proved `WeChat.app/Frameworks/xfile.framework/xfile` intact (`13,609,584 B`, `cryptid=1`, `SC_Info` 6/6 files). Added `enuma-rb-async=0/1` switch and `waitOverlappingWriteRanges()` in `store-ramblock.py`. `redwood_fpdec.log` decrypted `5/5` bundles (`118/118` binaries, `0` errors). Live Boot #2 tap opened WeChat cleanly to the "WeChat for iPad" screen (`appsync=21`, `CRASH total=3`, `GPU_REC n=0`, `DPU drops=0`, `UFS err=0`). |
| `#48` Boot time (8-core parallel `cs_native4k_pass`) | **Closed** | Ported 8-core parallel `cs_native4k_pass` with `sub0_ctx` reuse to `profiles/enuma/ubc-object.py`, staggered SLPI probe, and enabled `pri=31` boot boost on Prime 7. 4/4 cold boots: `PE_INIT->FLIP_4` = **`+39.6s / +35.4s / +35.2s / +35.6s`** (vs `+47.1s` baseline), host wall **`52.1s / 49.6s`** (vs `69.0–72.9s` baseline), `launchd->SpringBoard` = **`16.5–16.8s`** (vs `28.5s`), 29/29 `.app` preserved. |
| `#46` UFS 3.1 latency recovery & WriteBooster | **Closed** | Tuned `EnumaUfsQueueCore.h` / `store-ufs.py` (batch take/free, `gSyncWaitMask`, `yield` spin budget, lockless doorbell MMIO). Hardware `PA_MAXRXHSGEAR` confirmed max `3/3`; enabled WriteBooster (`enuma-ufs-wb=1`). Live Boot #2: `UFS_LINK txG=3 rxG=3 lanes=2 hs=2 wb=1`, `UFS_EXT maxG=3/3 wb_t=0 wb_a=6144 wb_l=3 wb_p=1`, `r4k1=13,377 IOPS (74 us)` (idle follow-up `11,099 IOPS`), `seq8=679.0 MB/s`, `r4k16=69,555–69,935 IOPS`, `err=0`, `sense=0x0`, `irq/op=0.905–0.967x`. |
| `#22` Camera.app live preview | **Progressed (Open)** | Bypassed `BWFigCaptureDeviceVendor init` nil bail, added `Info.plist` section to `enuma-camerad`, remapped source to `DeviceType=@2, Position=@1`, added `420v/420f` twin pairing, and fixed `hook_copyDeviceWithID` `int *errOut` signature. Boot #4 opened `Camera.app` with zero crashes (`CRASH total=3`): `CAM_C5 svc=1 ops=0x01020003 st=0 seq=0 r0..3=0x1f,0x0,0x0,0x0 r4..7=0x8bff,0x1,0x10110101,0x13` (`0x8000` `FigCaptureSessionParsedConfiguration` entered, `0x10000` `parsedCameraSourceConfigurations.count > 0` still `0`). |

## Delivery Gates

- `bash scripts/run_host_c_tests.sh`: `PASS=25 FAIL=0`
- `python3 scripts/tests/test_enuma_stage2_gates.py`: `3/3 PASS`
- CI Python unittest (8 modules): `32/32 OK`
- TOML syntax & repo hygiene (zero `-Wno-*`, zero forbidden binaries): `PASS`
- `porting-record.py check --device .`: `14/14 PASS`
- `bk check inputs --profile profiles/enuma/profile.json --deny-history`: `505 unique files, 0 failures, 0 historical dependencies`
