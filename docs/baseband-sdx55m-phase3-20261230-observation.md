# SDX55M 5G Baseband Phase 3 — 2026-12-30 Observation

- Device: Xiaomi Pad 5 Pro 5G (`enuma`, serial `<enuma-serial>`, `COM4`)
- Method: `fastboot boot out/current/bootimg-0.bin` only (zero `boot_a` flash, zero `nuwa` touch)
- Default state: `enuma-baseband=0` (opt-in disabled by default to preserve standby battery)
- Privacy audit: zero IMEI/MEID/ICCID/IMSI/phone/CellID/lat-lon/MAC/BSSID/SSID/serial/credentials recorded.
- Safety invariants: `Sdx55Rmtfs` 100% volatile RAM sandbox (`fsg` read-only, zero UFS writes); PMX55 reset strictly `PPID=0x0808` (`EE0`, `EnumaSpmiLock`) `HARD_RESET (0x07)`.

## Key Engineering Changes

1. **Sahara Auto-Retry & Early Async Bring-Up** (`package/baseband/EnumaBasebandDriver.cpp`, `package/baseband/Sdx55Mhi.c`):
   - Fixed `bb_wait_ufs_fw_ready()` inverted return-value check (`native_ufs_part_find()` returns non-zero when found).
   - Fixed DMA arena cursor leak on Sahara retry (`bb_init_ram_rmtfs()` initialized once at arena head, rewind `g_arena.cursor = arena_mhi_mark` after `sdx55_mhi_deinit()`).
   - Added `sm8250_pcie2_deinit(&g_pcie)` and removed duplicate PMX55 `HARD_RESET` on retry; narrowed `AppsSmmuLock` scope to SMMU/PCIe2 setup only.
2. **Coherent CB7 DMA Alignment (Root Cause of v3 Zeroed HELLO & v1/v2 TX Stall)**:
   - Matched `EnumaWifiDriver.cpp` CB6 proven coherent setup (`kIOMapDefaultCache`, `MAIR0=0x000044FF`, `tcr=0x00803520`, `bb_dma_sync()` using `dsb sy` instead of `dc civac`).
   - Result: **4 consecutive boots (v4–v7) reached `BB st=8 rc=0`, `simg=12`, `ee=2 (AMSS)`, `mst=2 (M0)` on the FIRST attempt with `retry=0`.**
3. **IPCR Event-Ring Split & MHI `IP_HW0` Data Plane**:
   - Split `IPCR_OUT` / `IPCR_IN` to separate event rings (`OUT=ER4`, `IN=ER2`) so `reclaim_outbound_tx()` can never swallow inbound QRTR packets (with an extra inbound-channel guard).
   - Updated `MHICFG` to `NER=9, NHWER=2` and `IP_HW0 (chan 100/101)` `BRSTMODE=3` matching `fdt-live.dts` (`mhi_event@7/8`, `mhi_chan@100/101`).
   - Implemented `coachz_modem_data_send()` QMAP framing (`g_ip_hw0_tx_lock`) and downlink QMAP/raw-IP callback.
   - Skipped QRTR `NEW_LOOKUP` end sentinel (`service=0, port=0`) and expanded `SDX55_QRTR_MAX_SERVERS` to `128`.
   - Latched first `g_dms_srv`/`g_loc_srv`/`g_nas_srv` without overwrite by secondary instances.
4. **GNSS QMI LOC Diagnostics & `DMS_SET_OPERATING_MODE(ONLINE=0)`**:
   - Added sanitized `tx`/`rx`/`last` counters to `sdx55_loc_fsm`, 3s `WAIT_REG` fallback to `REG_BASIC`, and `SDX55_DMS_MSG_SET_OP_MODE (0x002E)` (`COM4 bb online` / `set_op=<resp>/<err>`).
   - Upgraded MHI low-power wake (`mhi_ensure_m0()`) with `DEV_WAKE 0->1` pulse and `M1 -> M2 -> M0` transition, plus 1s `sdx55_mhi_poll_state()`.
   - Added live `st=`, `ch20=`, `dms=`, `loc=` diagnostics to `BB_DATA`.

## On-Device Verification Results (`enuma-bb=1`)

- **v4** (CB7 coherent fix, `IPCR` still shared `ER2`):
  - `BB st=8 rc=0 vid=0x030617cb bar0=0x1000 mhi=0x01000000 ee=2 mst=2 rdy=0 simg=12 retry=0`
  - `ch=0x00000184`, `fsr=0x240000` (`qrtr_ok=36, qrtr_bad=0`), `nas_reg=1/2/0 rssi=1/-128`.
- **v5** (`IPCR` split `OUT=ER4, IN=ER2`):
  - `BB st=8 rc=0 vid=0x030617cb bar0=0x1000 mhi=0x01000000 ee=2 mst=2 rdy=1 simg=12 retry=0`
  - `BB_BHI off=0x100 vfs=-4 fat=0 st=0x80000001 err=0x00000000 fsr=0x440000` (`qrtr_ok=68, qrtr_bad=0`)
  - `BB_MHI ch=0x000001ff` (**9/9 core QMI services online**)
  - `BB_DATA ip_hw0=1/0 tx=0/0 rx=0/0 retry=0` (**`IP_HW0` chan 100/101 ready**)
  - `QMI_PROBE dms_rev=1/75 op=1/5 set_op=0/0 sim=1/0/2 nas_reg=1/2/0 rssi=1/-128` (no SIM installed).
- **v6** (`mhi_drain_state_events` + `M1->M0` wake on `send_chan`):
  - Same clean boot (`BB st=8 rc=0`, `ch=0x000001ff`, `ip_hw0=1/0`, `qrtr_ok=67/bad=0`, `retry=0`).
  - At `t=58s`, `COM4 bb online` incremented `tx` (`2636 -> 2637`) with `rx` unchanged (`139`).
- **v7** (`NHWER=2`, `BRSTMODE=3`, `mhi_ensure_m0()`, live `MHISTATUS` & `ch20` telemetry):
  - At `t=50.8s`: `BB st=8 rc=0 ... ee=2 mst=2 rdy=1 ... st=0x201 ch20=889125376/21 dms=3:50 loc=3:58`
  - At `t=59s` (after `COM4 bb online`): **`mst=255`, `st=0xffffffff` (PCIe2 BAR0 inaccessible / link loss)**, `tx=2636`, `rx=140`.

## Open Finding & Independent Codex Review (3+2 Stop-Loss)

Following the 3+2 escalation discipline (3 regular rounds + 2 `Gemini Neon (High)` deep reviews + local `codex exec` read-only review):
- **Confirmed**: `v4`–`v7` reach `AMSS M0`, `9/9 QMI`, `IP_HW0=1/0`, and initial `QMI_PROBE` responses reliably on attempt 0 (`retry=0`).
- **Open**: Between `t=50.8s` and `t=59s`, PCIe2 BAR0 `MHISTATUS` changes from `0x201` (`M0|READY`) to `0xFFFFFFFF`, preventing steady-state `COM4 bb online` and `COM4 gnss start` from receiving QMI responses. Also per Codex review:
  1. Separate BAR0 inaccessible (`0xFFFFFFFF`) from real `MHI SYSERR` (do not collapse both into `mst=255`).
  2. Propagate `bb_qrtr_send()` errors instead of setting `set_op_sent` unconditionally.
  3. Print raw 64-bit `ch_c[20]` `rbase`/`rlen`/`rp`/`wp` with bounds/alignment validation (the printed `889125376` / `0x34fefa00` is a truncated unsigned delta without upper-bound check).
  4. Capture a timestamped first-error snapshot (BAR0 status, EP cfg VID/CMD/BAR0, RC ELBI link bits, PARF LTSSM, `MDM2AP_STATUS`/`ERRFATAL` GPIOs, EP/RC Link Control & L1SS readback, `ER4` completion & `ER2` RX indices) before attributing the drop to ASPM vs. AMSS reset/shutdown.

## v8 & v9 Codex-Guided Diagnostics & Timeline Verification

Following two read-only `codex exec` reviews, we implemented:
1. Separated `BAR0 == 0xFFFFFFFF` (`bar0_inaccessible=1`) from real `MHI SYSERR` (never collapsing both into `mst=255`).
2. Propagated `bb_qrtr_send_rc()` errors (`set_op_sent` and `g_loc_fsm.tx_cnt` only advance on `SDX55_OK`).
3. Fixed `mhi_ensure_m0()` false success on 50 ms timeout (`SDX55_ERR_TIMEOUT` instead of `SDX55_OK`).
4. Added compile-time `offsetof` assertions for `struct sdx55_mhi_chan_ctxt` (`rbase=0x0c`, `rlen=0x14`, `rp=0x1c`, `wp=0x24`, `size=44`).
5. Validated `SDX55_QMI_TYPE_RESP` + `Result TLV 0x02 == 0` before setting `dms_op_mode_valid = 1`.
6. Announced RMTFS only when `g_rmtfs_inited` is true and tracked `rmt_lkp_cnt`/`rmt_ann_rc`.
7. Added timestamped `BB_SNAP_OK` / `BB_SNAP_ERR` snapshots including raw 64-bit `ch_c[20]` fields, `AP2MDM_STATUS` (GPIO 56), `m1`/`m2@ts`/`m0to`, `dmst`, and `rmt`.

### Real-Hardware Timeline Results (`enuma-bb=1`)

- **v8 (idle, no `bb online` / `gnss start`)**:
  - `BB_SNAP_OK  trig=0 t=41471 st=0x201 ctrl=0x200 vid=0x30617cb cmd=0x100406 bar=0x64300004 elbi=0x11401 ltssm=0x111 g_st=1 g_ef=0 l1ss=0x0 rbase=0xb0106000 rlen=0x400 rp=0x400000001 wp=0xb0106080`
  - `BB_SNAP_ERR trig=1 t=57716 st=0xffffffff vid=0xffffffff elbi=0x5101 ltssm=0x905 g_st=0 g_ef=0`
- **v9 Attempt 2 (completely idle)**:
  - `BB_SNAP_OK  trig=0 t=41552 st=0x201 ... g_st=1 g_ef=0 ap2m=0x3c0/3 ... m1=0 m2=0@0 m0to=0 dmst=0     rmt=0/0`
  - `BB_SNAP_ERR trig=1 t=57784 st=0xffffffff ... g_st=0 g_ef=0 ap2m=0x3c0/3 ... m1=0 m2=0@0 m0to=0 dmst=41669 rmt=0/0`
  - `QMI_PROBE dms_rev=1/75 op=1/5 set_op=0/0 sim=1/0/2 nas_reg=1/2/0 rssi=1/-128`
- **v9 Attempt 3 (early `bb online` + `gnss start` inside the live window at `t=52.6s`)**:
  - At `t=52.6s`: `st=0x201 bar0_bad=0 last_tx=0 sw20=21/22` — `ER4` `TX_COMP` advanced `sw_rp` (`19 -> 21 -> 22`, proving SDX55M consumed the outbound TREs).
  - Yet `dmst=41616` (`+115 ms` after `AMSS M0`) already reported valid `op=5 (SHUTTING_DOWN)`; no QMI response arrived (`rx=140`, `set_op=0/0`, `GNSS rx=0/0`).
  - Clean power-down occurred at `t=55784` (`+14.28 s`): `g_st=0`, `g_ef=0`, `elbi=0x5101`, `ltssm=0x905`, `BAR0 -> 0xffffffff`.

### Narrowed Root Cause & Next Investigation

1. **Ruled out**: MHI `M1`/`M2` transitions (`m1=0 m2=0@0 m0to=0`), `AP2MDM_STATUS` drop (`ap2m=0x3c0/3` held high throughout), and outbound `IPCR_OUT` stall (`er=22/4 sw=22/23` confirms `TX_COMP` completion).
2. **Confirmed**: SDX55M `AMSS` already reports `DMS_OP_MODE=5 (SHUTTING_DOWN)` within **115–117 ms** of entering `AMSS M0`, and completes clean shutdown ~14–16 s later (`MDM2AP_STATUS: 1->0`, `ERRFATAL=0`, `ELBI=0x5101`, `LTSSM=0x905`). Neither `bb online` nor `gnss start` prevents it.
3. **Next**: Investigate why SDX55M boots straight into `DMS_OP_MODE=5` (empty RAM `RMTFS` / missing `NEW_LOOKUP(0x0E)` / `modemst` / `AP2MDM_ERRFATAL` / shutdown timer), and capture raw 44-byte `ch_c[20]` context at init vs. START to explain `rp=0x400000001`.

## Host Unit Tests

- `test_baseband` (ASan+UBSan, `-Wall -Wextra -Werror`): 13/13 PASS (including Sahara retry FSM, QMAP encode/decode, `IP_HW0` ring backpressure, `ER0` `M1` `DEV_WAKE`, `NHWER=2`, `offsetof`).
- `test_gnss_loc` (ASan+UBSan, `-Wall -Wextra -Werror`): 6/6 PASS (including `WAIT_REG` 3s fallback, `DMS_GET_OP_MODE` Result TLV validation, and `DMS_SET_OP_MODE` encode/decode).
