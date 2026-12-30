# SDX55M 5G Baseband / True GNSS — Phase 6 Observation (2026-12-30)

- **Device**: Xiaomi Pad 5 Pro 5G (`enuma`, `<enuma-serial>`, SM8250-AC)
- **Image**: `out/current/bootimg-0.bin` (`182,534,144` B / `174.08 MiB`, limit `<= 176 MiB`)
- **Default Boot Switch**: `enuma-baseband=0` (opt-in; live test used short alias `enuma-bb=1` inside `profiles/enuma/boot_args.json` to stay under the 1000 B cmdline limit)
- **Safety / Privacy**: 100% read-only UFS / volatile RAM sandbox (`modem*`/`mdm1m9kefs*`/`modemst*`/`fsg`/`fsc`/`persist` strictly untouched). Zero IMEI/ICCID/IMSI/CellID/coordinates/serials included.

## 1. Key Code Changes

1. **Zero-Error `QMI_LOC` State Machine (`package/baseband/Sdx55QmiLoc.{h,c}`, `test_gnss_loc.c`)**
   - Fixed `sdx55_loc_encode_reg_events()` TLV `0x11` (`clientType = AFW`) from 1 byte to **4-byte LE `uint32_t = 1`**. Previously, `qdsp6sw.mbn` rejected the 1-byte client type and forced fallback to `REG_BASIC`, causing `START` to fail.
   - Added `start_step` idempotency guard (`0=idle`, `1=wait_op_mode`, `2=wait_inj_time`, `3=wait_start_resp`) and split per-message error telemetry (`reg_err`/`op_err`/`inj_err`/`start_err`/`stop_err`/`last_ind_id`).
   - Added `sdx55_loc_fsm_on_stop_resp()` and `sdx55_loc_fsm_on_ind()`; removed `IND`-driven duplicate calls to `on_op_mode_resp`/`on_inj_time_resp` in `EnumaBasebandDriver.cpp`.

2. **`UIM` Card Status Parser Fix (`package/baseband/Sdx55QmiLoc.c`)**
   - Updated `sdx55_probe_decode_uim_card_status()` to iterate `app[0..num_app-1]` (stride `14 + aid_len`), read real `pin1_state` at `a + 8 + aid_len`, and prefer `USIM(2)` / `SIM(1)`.

3. **Early `DMS` Timeline & Redundant RMTFS Removal (`package/baseband/EnumaBasebandDriver.cpp`)**
   - Added early 5 s `BB_DMS_HIST` polling (`10` polls × `500 ms` once `g_dms_srv.active`).
   - Removed the redundant `bb_init_ram_rmtfs()` call (saving **8 MiB heap**, **1 MiB CB7 DMA**, and **7 MiB redundant UFS reads**).
   - Converted all `g_rmtfs.*` reads in `enuma_baseband_get_snap_lines()` to `__atomic_load_n(..., __ATOMIC_RELAXED)`.
   - Bumped `snap_buf` in `package/usb/EnumaUsbCdc.cpp` to `1536` bytes.

4. **Read-Only / Volatile-RAM QRTR TFTP Server (`package/baseband/Sdx55Tftp.h`, BSD-2-Clause)**
   - Added minimal QRTR TFTP (`0x1000`, v3 `0x4004` & v1 `0x4003`, `BLKSIZE=2048`, `wsize=1`): `/readonly/` reads `modem_a` FAT16 strictly read-only, `/readwrite/` lives purely in volatile RAM (**zero UFS writes**).
   - Wired into `EnumaBasebandDriver.cpp` and `profiles/enuma/binding_board.py` with `BB_TFTP` and `BB_QRTR_LKP` telemetry.

## 2. Live Verification Results (`COM4`, `enuma-bb=1`)

### Round 1 (Diagnostic — proved 1B TLV `0x11` root cause, `m_ma=+13 mA`)
- `BB_DMS_HIST 601:3 1109:3 1625:3 2134:3 2638:3 3143:3 3650:3 4190:3 4698:3 7202:3 14667:3`
  - SDX55M boots **straight into `op=3 (OFFLINE)`**; it does not pass through `LPM`/`ONLINE` first.
- `GNSS st=0 lease=1 tx=5 rx=6/3 last=0x0022/3 ind=0x0024 errs=0/0/0/46/-`
  - Split telemetry immediately isolated `START err=46` under the fallback path caused by the 1-byte `AFW` TLV `0x11`.

### Round 2 (Post-fix — zero-error true `GNSS st=3 RUNNING`, parked in `fastboot` after `m_ma=-126 mA`, `m_soc=100%`)
- **`GNSS_RUN_10S`**:
  `GNSS st=3 lease=1 disp=1 fix=0 sv=0/0/0 snr=0 hacc=0m ttff=0ms run=1/0 tx=4 rx=4/14 last=0x0022/0 ind=0x0024 errs=0/0/0/0/-`
- **`GNSS_AFTER_STOP`**:
  `GNSS st=0 lease=0 disp=1 fix=0 sv=0/0/0 snr=0 hacc=0m ttff=0ms run=1/1 tx=5 rx=5/16 last=0x0023/0 ind=0x0024 errs=0/0/0/0/0`
- **`UIM`**: `sim=1/1/1 app=2/1/0` (`USIM(2)`, `DETECTED(1)`, `pin1=0 UNKNOWN`).
- **`BB_RMTFS`**: `seed=0/0/0/0 ... ann=-1` (8 MiB heap + 1 MiB CB7 DMA cleanly freed).
- **`BB_TFTP`**: `req=0 r=0 w=0 miss=0 ref=0 blk=0 err=0` (no `NEW_LOOKUP` for `0x1000` arrived during `AMSS M0`).
- **`DMS`**: Remains `op=1/3 off=0x0000/0 set_op=1/52` (`LPM -> 60`).

## 3. Conclusions & Remaining Work for Phase 7

- **Closed in Phase 6**:
  - True zero-error `GNSS st=3 RUNNING` → `COM4 gnss stop` → `st=0 OFF` (`errs=0/0/0/0/0`, `lease=1->0`).
  - `UIM` `app[]` offset fix (`USIM` `app=2/1/0`).
  - Redundant `bb_init_ram_rmtfs()` removed (saving 9 MiB total RAM/DMA).
  - Atomic `g_rmtfs.*` snapshot reads.
  - Early `BB_DMS_HIST` timeline confirming boot straight into `op=3 (OFFLINE)`.
- **Open for Phase 7**:
  - `SDX55M` did not query QRTR TFTP `0x1000` (`BB_TFTP req=0`), and `DMS` remains `op=3 (OFFLINE)` with `off=0x0000/0` (`LPM=60`, `ONLINE=52`). Next candidates: `SERVREG_LOC` (`0x40`) / `modemr.jsn`, real SIM card / RF calibration check, or DIAG EFS inspection.
  - Outdoor `fix=1` / `sv>0` telemetry capture once tested with clear sky view.
