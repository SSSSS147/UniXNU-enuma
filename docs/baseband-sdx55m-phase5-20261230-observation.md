# SDX55M 5G Baseband / GNSS Phase 5 Observation (2026-12-30)

- Target device: Xiaomi Pad 5 Pro 5G (`enuma` / `<enuma-serial>` / SM8250-AC), iPadOS 17.7.11 (`21H461`, arm64, 4 KiB page)
- Repo state: `UniXNU-enuma` `main` (default `enuma-baseband=0` preserved; temporary `enuma-bb=1` used only for live verification and reverted before final build/commit)
- Image size gate: `out/current/bootimg-0.bin` = `182,534,144 B` (`174.08 MiB <= 176.00 MiB`, headroom `2,015,232 B` / `1.92 MiB`)
- Hard safety invariants upheld: RMTFS 100% RAM-only, Sahara EFS delivery **strictly READ-ONLY** (`native_ufs_part_read` only, ZERO UFS writes); zero IMEI/ICCID/IMSI/CellID/lat-lon/serials/MAC/SSID logged or committed.

## 1. Phase 5 Code Changes
1. **`package/baseband/Sdx55QmiLoc.{h,c}`**:
   - `sdx55_loc_parse_result_tlv()`: requires exact `l == 4u` for TLV `0x02` and checks the `result` halfword (`if (result != 0 && err == 0) err = result`).
   - `sdx55_probe_decode_dms_op_mode()`: requires TLV `0x01` present with exact `l == 1u` (`SDX55_LOC_ERR_TRUNC` if missing, `SDX55_LOC_ERR_PARAM` if wrong length); added optional TLV `0x10` (`dms_offline_reason`, `uint16_t`) and TLV `0x11` (`dms_hw_restricted`, `uint8_t`), formatted as `off=0x<hex>/<hw>`.
   - `sdx55_loc_encode_start()`: aligned TLV IDs to `libqmi` `qmi-service-loc.json` (`0x12` `intermediateReportState`, `0x13` `minInterval`).
   - `sdx55_loc_decode_position_ind()`: aligned TLV IDs to `libqmi` (`0x19` `speedHorizontal`, `0x1A`/`0x1B` altitude, `0x1C` `vertUnc`, `0x20` `heading`, `0x25` `timestampUtc`).
   - Added `sdx55_loc_fsm_on_start_resp()` to gate `SDX55_LOC_STATE_RUNNING` and `start_count++` strictly on `QMI_LOC_START` response `err == 0` (else cleanly returns to `SDX55_LOC_STATE_OFF`).
2. **`package/baseband/EnumaBasebandDriver.cpp` & `package/usb/EnumaUsbCdc.cpp`**:
   - Removed duplicate host QMI RMTFS (`0x0E`) advertisement (`bb_qrtr_announce_rmtfs()`) since `apps.mbn` owns `0x0E` locally (`ann=-1`, fixes `-Werror,-Wunused-function`).
   - Wired `SDX55_LOC_MSG_START` response to `sdx55_loc_fsm_on_start_resp()`.
   - Added `enuma_baseband_request_op_mode(uint8_t mode)` (`enuma_baseband_set_online()` wraps `mode=0`) and `COM4 bb lpm` (`mode=1`).
3. **`package/baseband/test_gnss_loc.c`**:
   - Extended unit tests covering result halfword error, missing/oversized DMS mode TLV, `offline_reason`/`hw_restricted` decode, `START` TLVs `0x12`/`0x13`, position TLVs `0x19`/`0x1A`/`0x1B`/`0x20`/`0x25`, and `on_start_resp()` gating.

## 2. Live Verification (`enuma-bb=1`)
```text
M0_READY T+36s:
BB st=8 rc=0 vid=0x030617cb bar0=0x1000 mhi=0x01000000 ee=2 mst=2 rdy=1
BB_MHI pbl_st=0x00000000 cfg0=0x00800080 dbase=0xb011e000 rst=0x1 ch=0x000001ff cc=0x00000000 h=1 rx=144 tx=2826
BB_DATA ip_hw0=1/0 tx=0/0 rx=0/0 retry=0 st=0x201 bar0_bad=0 last_tx=0 sw20=14/19 dms=3:71 loc=3:82
BB_RMTFS seed=2097152/2097152/2097152/1048576 req=0 open=0 alloc=0 r=0 w=0 err=0 last_err=0 sync=0 lkp=0 ann=-1
BB_SAH_EFS id16=1:65:2097152:2096680 id17=1:65:2097152:2096680 id20=1:65:2097152:2096680
QMI_PROBE dms_rev=1/75 op=1/5 off=0x0000/0 set_op=0/0 sim=1/1/1 nas_reg=1/2/0 rssi=1/-128

POST_LPM (after COM4 bb lpm -> rc=0):
QMI_PROBE dms_rev=1/75 op=1/3 off=0x0000/0 set_op=1/60 sim=1/1/1 nas_reg=1/0/0 rssi=1/-128

POST_ONLINE (after COM4 bb online -> rc=0):
QMI_PROBE dms_rev=1/75 op=1/3 off=0x0000/0 set_op=1/52 sim=1/1/1 nas_reg=1/0/0 rssi=1/-128

GNSS_RUN_6S (after COM4 gnss start -> rc=0):
GNSS st=0 lease=1 disp=1 fix=0 sv=0/0/0 snr=0 hacc=0m ttff=0ms run=0/0 tx=9 rx=14/6 last=0x0024/3

GNSS_AFTER_STOP (after COM4 gnss stop -> rc=0):
GNSS st=0 lease=0 disp=1 fix=0 sv=0/0/0 snr=0 hacc=0m ttff=0ms run=0/0 tx=9 rx=14/6 last=0x0024/3

FINAL_BATT: m_ok=1 m_mv=4450 m_ma=155 m_soc=98 m_t=26
```
- **Keep-alive & safety**: `AMSS M0` stayed alive throughout (`bar0_bad=0`, `st=0x201`, zero `BB_SNAP_ERR`, `m_ma=+155 mA` charging). Removing duplicate host RMTFS `0x0E` (`ann=-1`) caused zero regression.
- **DMS operating mode findings**: `off=0x0000/0` proves **neither** `offline_reason` **nor** `hw_restricted` is set. `OFFLINE(3) -> LPM(1)` returns `set_op=1/60` (`INVALID_TRANSITION`), and `OFFLINE(3) -> ONLINE(0)` returns `set_op=1/52` (`DEVICE_NOT_READY`).
- **Honest GNSS `START` gating**: Earlier Phase 4 `st=3 RUNNING` occurred *before* `QMI_LOC_START` response completed. With Phase 5 gating enabled, `tx=9 rx=14/6` (14 real responses, 6 real indications including `0x0024`) were received, and `last_qmi_err=3` (`INTERNAL`) cleanly reset `fsm->state` to `st=0` instead of falsely reporting `RUNNING`. `COM4 gnss stop` cleanly dropped `lease=1 -> 0`.

## 3. Phase 6 Follow-Ups
1. Investigate why `SDX55M` transitions `op=5 -> op=3 (OFFLINE)` with `off=0x0000/0` (likely runtime NV sync via MHI EFS channels 10/11, full 8 MiB `mdm1m9kefs1/2/3`, or `DMS` modem-reset/online sequencing after `OFFLINE`), and test with a real SIM card inserted (`sim=1/1/1`).
2. Capture `QMI_LOC_START` (`0x0022`) exact response error separately from `last_msg_id` (overwritten by `0x0024` indications) to resolve `qmi_err=3` and achieve genuine `st=3 RUNNING` -> `gnss stop` -> `st=0` + outdoor `fix=1`.
3. Clean up unused `bb_init_ram_rmtfs()` preload buffer once Phase 6 decides on MHI EFS channels 10/11.
