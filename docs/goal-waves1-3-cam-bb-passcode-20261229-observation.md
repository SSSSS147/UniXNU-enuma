# 2026-12-29 Verification Observation — Waves 1–3 Progress (#22 Camera, #23 Baseband/GNSS, #45 Passcode/Touch ID)

Device: Xiaomi Pad 5 Pro 5G (`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB page)
Image: `out/current/bootimg-0.bin` (`182,546,432 B`, `174.09 MiB <= 176 MiB`, temporary `fastboot boot` only).
Battery at end of round: `m_soc=98%`, `m_ma=+391 mA` (net charging), `m_t=28°C` (safe to stay booted).

## Summary

| Wave / Item | Status | Evidence |
| --- | --- | --- |
| **Wave 1 / `#22` Camera hook telemetry & `CMCapture` fixes** | **Built, booted & ready for tap** | Disassembled `21H461` `CMCapture`/`AVFCapture` and added `parsed_diag[4]` (`EnumaCameraReport` slots `8..11`, `COM4 cam` `p0..3`), hooked `updateSourceInfoDictionariesWithEntriesByDeviceIDs:` and `_copyStreamsWithPositions:deviceTypes:allowsStreamControlLoss:forDevice:requestControl:error:`, and set `SourceType=@1`. Cross-compiled & 4K-signed `enuma_cam_hook.dylib` on `mac-mini`, reassembled `gpuaddon-nativemetal.bin` (`28,797,992 B`, 51 entries, `macho=31/31 sig=1/1 extra=17/17 OK`). Live boot: `CAM st=6 rc=0 front=0x885a rear=0x565043 rdy=1`, `CAM_CAP st=7 pkts=1234 ecc=0 crc=0 bytes=2466112 fsr=0`, `CAM_C5 svc=1 ops=0x01020003 r0..3=0x1f r4..7=0x87b p0..3=0x0`. Automated `COM4 tap` scan did not trigger `Camera.app` (`r4` stayed `0x87b`), so `p0..3` capture awaits one physical tap on the Camera icon. |
| **Wave 2 / `#23` SDX55M 5G baseband & on-demand QMI LOC GNSS** | **Offline code & C11 tests PASS** | Confirmed `enuma` `fdt-live.dts` has pure external PCIe2/MHI (`17CB:0306`, CB7, no on-chip MPSS PIL) and `modemr.jsn` hosts `gps_service`. Upgraded RMTFS volatile RAM sandbox to 2 MiB (`FSG` strictly read-only, zero UFS writes), added bidirectional `QRTR_TYPE_NEW_LOOKUP` and redacted DMS/UIM/NAS read-only probes in `EnumaBasebandDriver.cpp`. Added pure-C11 `package/baseband/Sdx55QmiLoc.{h,c}` (QMI LOC `0x10` encoders/decoders, strict on-demand lease FSM with TTL/display-off `STOP`, redacted diagnostics) + `test_gnss_loc.c` (`5/5 PASS`). Remains opt-in (`enuma-baseband=0` default). |
| **Wave 3 / `#45` Passcode escape & AKS/MiniACM core + side FP audit** | **Escape switches, core & C11 tests PASS** | Added `/private/var/keybags` creation and escape switch A `enuma-passcode-reset=1` in `EnumaFirstBootPrefs.c` (preserves `/private/var/Keychains/*`), and non-destructive escape switch B `enuma-aks-bypass=1` in `EnumaKeyStoreProbe.cpp`. Added pure-C11 `package/keystore/EnumaPasscodeCore.{h,c}` (salted SHA-256 keybag, 60s backoff cap, never wipes, `sls=7` `BioUnlocked`, MiniACM `DRCS` v2 `cmd 32/41/51`) + `test_passcode_aks.c` (`3/3 PASS`). OEM DTBO/devcfg audit confirmed side FP is `FPC1511` (`fpcenu`, L4C 1.8V) or `Goodix Milan-F` (`gfenu`, L10A 3.008V) on `AC_TZ`-exclusive `QUPv3_2 SE2 spi@888000` (RST GPIO 125, IRQ GPIO 23 / INTID 580) with `km41.mbn` RPMB gate risk; `21H461` DSC already bundles `libBKDM1.dylib` so `/usr/lib/libBKDM2.dylib` is required. |

## Verification Gates

- `bash scripts/run_host_c_tests.sh`: `PASS=27 FAIL=0` (new: `test_gnss_loc` 5/5, `test_passcode_aks` 3/3)
- `python3 scripts/tests/test_enuma_stage2_gates.py`: `3/3 PASS`
- `python3 -m unittest` (5 CI modules): `Ran 23 tests in 0.445s — OK`
- `porting-record.py check --device .`: `enuma: 14 structured areas checked — PASS`
- `bk check inputs --profile profiles/enuma/profile.json --deny-history`: `505 unique files, 0 failures, 0 historical dependencies`
- Zero `-Wno-*` added; zero firmware/credentials/photos staged.
