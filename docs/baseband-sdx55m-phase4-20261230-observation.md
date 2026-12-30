# SDX55M 5G Baseband / GNSS Phase 4 Observation (2026-12-30)

- Target device: Xiaomi Pad 5 Pro 5G (`enuma` / `<enuma-serial>` / SM8250-AC), iPadOS 17.7.11 (`21H461`, arm64, 4 KiB page)
- Repo state: `UniXNU-enuma` `main` (default `enuma-baseband=0` preserved; temporary `enuma-bb=1` used only for live verification and reverted before final build/commit)
- Image size gate: `out/current/bootimg-0.bin` = `182,534,144 B` (`174.08 MiB <= 176.00 MiB`, headroom `2,015,232 B` / `1.92 MiB`)
- Hard safety invariants upheld: RMTFS 100% RAM-only, Sahara EFS delivery **strictly READ-ONLY** (`native_ufs_part_read` only, ZERO UFS writes to `modem*`/`modemst*`/`fsg`/`fsc`/`persist`/`xbl*`/`abl*`/`tz`/`hyp`/RPMB); zero IMEI/ICCID/IMSI/CellID/lat-lon/serials/MAC/SSID logged or committed.

## 1. Phase 3 Strict Reviewer Concurrency Fixes
1. **Shared `g_mhi_lock`** (`package/baseband/EnumaBasebandDriver.cpp`):
   - Lock order: `g_ip_hw0_tx_lock` (outer) -> `g_mhi_lock` (inner).
   - Added `bb_mhi_send_locked()`, `bb_mhi_poll_state_locked()`, and `bb_mhi_poll_rx_locked()`.
   - Final audit (Codex + Gemini Neon High) caught 5 remaining post-Sahara QRTR `sdx55_mhi_send_chan(&g_mhi, SDX55_MHI_CHAN_IPCR_OUT, ...)` sites bypassing `bb_mhi_send_locked()`; all 5 were routed through `bb_mhi_send_locked()` before final build/commit.
2. **2-state atomic snapshot publication** (`package/baseband/EnumaBasebandDriver.cpp`):
   - Upgraded `g_snap_ok_latched` / `g_snap_err_latched` to CAS `0 -> 1` (writing) -> `__ATOMIC_RELEASE` `s->valid = 1u` & `latched = 2u` (published); readers check `__ATOMIC_ACQUIRE == 2u`.
   - Clamped `snprintf` return length in `enuma_baseband_get_snap_lines()`.

## 2. Live Root-Cause Progression (`enuma-bb=1`)

### Round 1 — Boot-arg & `IPCR_OUT` timeout diagnostic
- Discovered `configs/enuma_ufs_boot.toml` does not feed the build pipeline; real `KERNEL_ARGS` lives in `profiles/enuma/package.py` (1000-byte cmdline limit; `"enuma-baseband=1"` was 1001 bytes, short alias `"enuma-bb=1"` is 995 bytes).
- Round 1 reached `BB st=8`, `simg=12`, `ee=2 (AMSS)`, `mst=2 (M0)`, `BB_RMTFS seed=2097152/2097152/2097152/1048576`, then hit a transient `sdx55_mhi_start_channel(IPCR_OUT)` timeout (`rc=-2`, `ch=0x00000003`). Added `bb_maybe_latch_err_snap(99u, rc)` on that error exit.

### Round 2 — Ruled out RMTFS EFS empty & `AP2MDM_ERRFATAL` (GPIO 57); captured raw `ch_c[20]`
```text
BB st=8 rc=0 vid=0x030617cb bar0=0x1000 mhi=0x01000000 ee=2 mst=2 rdy=1
BB_MHI pbl_st=0x00000000 cfg0=0x00800080 dbase=0xb011e000 rst=0x1 ch=0x000001ff cc=0x00000000 h=1 rx=140 tx=2636
BB_DATA ip_hw0=1/0 tx=0/0 rx=0/0 retry=0 st=0xffffffff bar0_bad=1 last_tx=0 sw20=19/21 dms=3:50 loc=3:58
BB_SNAP_OK  trig=0 t=239234 st=0x201 ctrl=0x200 vid=0x30617cb cmd=0x100406 bar=0x64300004 elbi=0x11401 ltssm=0x111 g_st=1 g_ef=0 ap2m=0x3c0/3 ap2ef=0x3c0/0 rclk=0x30210008 eplk=0x10210000 l1ss=0x0 er=0/0 txrc=0 m1=0 m2=0@0 m0to=0 dmst=0 rmt=0/0 rbase=0xb0106000 rlen=0x400 rp=0x400000001 wp=0xb0106080 sw=0/8
BB_SNAP_OK_CH20  00000002 00000001 00000004 b0106000 00000000 00000400 00000000 00000001 00000004 b0106080 00000000
BB_SNAP_ERR trig=1 t=255499 st=0xffffffff ctrl=0xffffffff vid=0xffffffff cmd=0xffffffff bar=0xffffffff elbi=0x5101 ltssm=0x905 g_st=0 g_ef=0 ap2m=0x3c0/3 ap2ef=0x3c0/0 rclk=0x10110008 eplk=0x0 l1ss=0x0 er=19/4 txrc=0 m1=0 m2=0@0 m0to=0 dmst=239341 rmt=0/0 rbase=0xb0106000 rlen=0x400 rp=0x400000001 wp=0xb0106150 sw=19/21
BB_RMTFS seed=2097152/2097152/2097152/1048576 req=0 open=0 alloc=0 r=0 w=0 err=0 last_err=0 sync=0 lkp=0 ann=0
QMI_PROBE dms_rev=1/75 op=1/5 set_op=0/0 sim=1/0/2 nas_reg=1/2/0 rssi=1/-128
```
- **Dir A (RMTFS empty) ruled out**: Even with real EFS partitions preloaded into RAM RMTFS (`2097152/2097152/2097152/1048576`), `AMSS` sent `lkp=0 req=0` and still reported `op=1/5 (SHUTTING_DOWN)` at `dmst=239341` (`+107 ms`).
- **Dir B (`AP2MDM_ERRFATAL` GPIO 57) ruled out**: `ap2m=0x3c0/3` (HIGH), `ap2ef=0x3c0/0` (LOW), `g_ef=0`.
- **Dir C (`ch_c[20]` raw 44B)**: Verified via independent dual deep review!

### Dual Deep Review (`Codex gpt-6.3-astra high` + `Gemini Neon High`) — Independent 100% Convergence
1. **Root cause of `DMS_OP_MODE=5` & 14–16 s clean power-off (P0)**:
   - `bb_sahara_vfs_read()` served Sahara image IDs `16/17/20` from `.cache/firmware/sdx55m/efs{1,2,3}.bin`, which are **512-byte `IMGEFS- DUMMY-1/2/3` stubs with `image_size=0`**, completely bypassing `g_rmtfs_ram_parts`.
   - `sbl1.mbn` zeroed three 2 MiB DDR windows (`0x80000000`, `0x80200000`, `0x80400000`).
   - `MPSS` (`qdsp6sw.mbn`) saw blank EFS and signaled `SMP2P` bit 4/5 (`SYSM:FWD:SHUTDOWN/POWEROFF`) to `apps.mbn` `sys_m` (`sig 0x1000`), which sent `QMI SSCTL_SHUTDOWN` (`DMS_OP_MODE=5`) and armed a **`9,500 ms` timer** followed by ~4–6 s shutdown callbacks (total **14–16 s**) before dropping `MDM2AP_STATUS` `1->0`.
   - `apps.mbn` itself hosts `remotefs_qmi_server.c` (`0x0E`), explaining why host `BB_RMTFS` always sees `lkp=0 req=0`.
2. **Root cause of `ch_c[20]` anomaly (P1)**:
   - Our 44-byte `struct sdx55_mhi_chan_ctxt` ABI is **100% exact** (`apps.mbn` `mhi_core_fetch_ctx` DMA-reads 44 bytes).
   - `rp=0x0000000400000001` (`[7]=0x1, [8]=0x4`) is a firmware bug in `apps.mbn` `mhi_core_flush_ctx` (`0xe09fc–0xe0a7a`): the source pointer only advances on dirty words (`{0, 7, 8}`), copying `chtype=1` and `erindex=4` into `rp_lo`/`rp_hi`. Harmless to our driver (do not change the 44B ABI).

### Round 3 — BREAKTHROUGH: Sahara ID `16/17/20` strictly read-only from real `mdm1m9kefs1/2/3`
- Single functional variable: intercepted Sahara IDs `16/17/20` in `bb_sahara_vfs_read()` (`package/baseband/EnumaBasebandDriver.cpp`) to stream real `mdm1m9kefs1/2/3` (`<= 8 MiB` GPT bounds check, strictly read-only `native_ufs_part_read()`, ZERO UFS writes) + added `BB_SAH_EFS` telemetry.
- Live hardware result (`enuma-bb=1`, **`>= 142 s` continuous uptime in `AMSS M0`**, **zero shutdown**):
```text
BB st=8 rc=0 vid=0x030617cb bar0=0x1000 mhi=0x01000000 ee=2 mst=2 rdy=1
BB_MHI pbl_st=0x00000000 cfg0=0x00800080 dbase=0xb011e000 rst=0x1 ch=0x000001ff cc=0x00000000 h=1 rx=164 tx=2840
BB_DATA ip_hw0=1/0 tx=0/0 rx=0/0 retry=0 st=0x201 bar0_bad=0 last_tx=0 sw20=31/33 dms=3:71 loc=3:82
BB_SNAP_OK trig=0 t=1132976 st=0x201 ctrl=0x200 vid=0x30617cb cmd=0x100406 bar=0x64300004 elbi=0x11401 ltssm=0x111 g_st=1 g_ef=0 ap2m=0x3c0/3 ap2ef=0x3c0/0 rclk=0x30210008 eplk=0x10210000 l1ss=0x0 er=0/0 txrc=0 m1=0 m2=0@0 m0to=0 dmst=0 rmt=0/0 rbase=0xb0106000 rlen=0x400 rp=0x400000001 wp=0xb0106080 sw=0/8
BB_SAH_EFS id16=1:65:2097152:2096680 id17=1:65:2097152:2096680 id20=1:65:2097152:2096680
QMI_PROBE dms_rev=1/75 op=1/3 set_op=1/52 sim=1/1/1 nas_reg=1/0/0 rssi=1/-128
GNSS st=3 lease=1 disp=1 fix=0 sv=0/0/0 snr=0 hacc=0m ttff=0ms run=1/0 tx=6 rx=8/3 last=0x0024/3
```
- **No `BB_SNAP_ERR` ever latched** (`bar0_bad=0`, `st=0x201`, `ch=0x000001ff`, `ip_hw0=1/0`).
- **All 3 real EFS partitions read over Sahara** (`65` chunks, `2,096,680 B` up to offset `2,097,152 B` each).
- **`DMS_OP_MODE` left `5 (SHUTTING_DOWN)`** -> `op=1/3` (`OFFLINE`); `COM4 bb online` received live QMI response `set_op=1/52` (`qmi_err=52`).
- **`QMI LOC` GNSS reached `st=3 (RUNNING)` for the first time ever**: `run=1/0 tx=6 rx=8/3 last=0x0024/3` (redacted, zero lat/lon).

## 3. Known Follow-Ups (Phase 5)
1. Diagnose `op=1/3 (OFFLINE)` + `set_op=1/52` (`DMS_SET_OPERATING_MODE(ONLINE)`) and verify `sim=1/1/1` with/without SIM card inserted.
2. Fix `Sdx55QmiLoc.c` TLV IDs flagged by Codex (`START` intermediate-report/min-interval TLVs `0x12`/`0x13`; altitude/heading/UTC decode `0x1A/0x1B`, `0x20`, `0x25`; gate `RUNNING` state on successful `START` response) and test `gnss stop` transition back to `st=0`.
3. Investigate whether `mdm1m9kefs1/2/3` tail beyond 2 MiB (8 MiB partitions) or dedicated MHI EFS channels 10/11 are needed for runtime NV sync (strictly RAM-backed if enabled).
4. Stop advertising duplicate host QMI RMTFS (`0x0E`) since `apps.mbn` owns it; tighten `DMS_GET_OP_MODE` response validation (result halfword + exact 1-byte mode TLV + txn/endpoint match).
5. Note: `bb_init_ram_rmtfs()` still preloads 2 MiB/2 MiB/2 MiB/1 MiB into RAM RMTFS (`g_rmtfs_seed_bytes`); clean up once Phase 5 decides whether host RMTFS is removed.
