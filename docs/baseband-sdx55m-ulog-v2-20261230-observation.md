# enuma SDX55M 5G 基带全链路打通与 UEFI ULOG v2 实机验收记录（2026-12-30）

## 1. 测试镜像与环境门禁
- 机型：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`）
- 引导方式：`fastboot -s <enuma-serial> getvar product == enuma` 门禁 → `fastboot -s <enuma-serial> boot out/current/bootimg-0.bin`（未刷写 `boot_a`）
- 镜像体积：`out/current/bootimg-0.bin = 182,534,144 B`（**`174.08 MiB <= 176 MiB`**）
- `SILICIUM_UEFI.fd`（`ULOG v2`）：`3,145,728 B`, SHA-256 `1dd7c693b7a8a74a69f03ce57de8530e9183ba8d0e288320b35c0ddac831c1a8`
- 安全红线：
  - RMTFS 100% 运行于纯内存易失 RAM 沙盒（`fsg` 强制只读），零 UFS `modemst1`/`modemst2`/`fsg`/`fsc`/`persist` 写入；
  - PMX55 复位硬编码并双重断言 `PPID == 0x0808`（`USID == 0x08, PID == 0x08`）、`EE0` 所有权及 `PERPH_TYPE == 0x01 && SUBTYPE in {0x04, 0x05}`，全程持有 `EnumaSpmiLock`，未触碰主 PM8150（`0x008`）；
  - 全量 QMI/GNSS 日志严格脱敏，零 IMEI/MEID/ICCID/IMSI/手机号/CellID/经纬度输出；
  - 主线默认恢复 `enuma-baseband=0`（opt-in，日常待机零额外功耗）。

## 2. Wave 1：`#23` 外挂 SDX55M 5G 基带与按需 QMI LOC GNSS 全链路实机证据
### 根因定位与修复链
1. **热启 PCIe2 `0x50000103` 死链**：接入 PMX55 `PPID=0x0808` `qpnp_pon_modem_pwr_off()` 硬件复位（`0x63=0 -> 0x62=0x07 HARD_RESET -> 0x63=0x80 -> 0x64=0xA5`，`300ms`），同步补 `"xo.lvl"` ARC `0x3` 投票。
2. **PBL `SYS_ERR` 粘滞 & SBL `MHIDATABASE` 4 KiB 硬校验**（经 `Gemini Neon (High)` 反汇编本机 `sbl1.mbn` `BOOT.SBL.4.1-00168 @ 0x1482f878` 实证）：
   - `sdx55_bhi_load_image()` 敲 `BHI_IMGTXDB` 前预清粘滞 `SYS_ERR`；
   - `ctrl_limit |= 0xFFFULL; data_base = ctrl_limit + 1ULL; data_limit = 0xFFFFFFFFULL;`（精确 `0xB001E000` 4 KiB 对齐，完整覆盖 CB7 16 MiB DMA Arena）；
   - `MHICFG` 保留设备上报低 16 位 `[15:0]`（`NHWER=0, NER=9`）。
3. **Sahara v2 协议修复**：
   - `SDX55_SAHARA_MAX_BUF` 由 `64 KiB` 降至 `32 KiB`（匹配 `fdt-live.dts` `mhi,buffer-len = <0x8000>`，防溢出 TRE `dword0[15:0]`）；
   - 修正 `DONE_RESP` 极性（`0 = IMAGE_TX_PENDING`, `1 = COMPLETE`）；
   - 补齐 `image_id = 42 -> sec.elf` 映射；
   - 修正 `CMD_READY` (`0x0B`) / `SWITCH_MODE` (`0x0C`) 命令码偏移并在 `mode=COMMAND` 时回复 `SWITCH_MODE(0x0C, 0)`；
   - `SAHARA_OUT (ch 2)` 拆至独立 `ER3`（`SAHARA_IN` 留 `ER1`），消除 80 MiB `qdsp6sw.mbn` 流式传输队头阻塞，并补 `dma_sync_range()`。
4. **SBL → AMSS 重入保环**：`sdx55_mhi_reenter_amss()` 在 `ER0` 排空期间保持实时 `M0` 上下文/环不变（仅 `SYS_ERR`/非 `M0` 时复位）。
5. **QRTR v2 协议（`version=3`, 16B 头）**：实机捕获 AMSS `IPCR_IN` 首包头 `0x02030014`（`qrtr_bad=109`），实现 `sdx55_qrtr_encode_v2()` + 双栈 v2/v1 `sdx55_qrtr_decode()`，处理 `QRTR_TYPE_HELLO` 双向重广播，并按服务发现即发脱敏 QMI 探针。

### 实机铁证（`COM4 bb` / `COM4 gnss`）
```text
BB st=8 rc=0 vid=0x030617cb bar0=0x1000 mhi=0x01000000 ee=2 mst=2 rdy=1
BB_BHI off=0x100 vfs=-4 fat=0 st=0x80000001 err=0x00000000 fsr=0x540000 simg=12 rid=65538
BB_MHI pbl_st=0x00000000 cfg0=0x00800080 dbase=0xb001e000 rst=0x1 ch=0x000001ff cc=0x00000000 h=1 rx=156 tx=2644
QMI_PROBE dms_rev=1/75 op=1/5 sim=1/0/2 nas_reg=1/2/0 rssi=1/-128
GNSS_CMD start rc=0
GNSS st=1 lease=1 disp=1 fix=0 sv=0/0/0 snr=0 hacc=0m ttff=0ms run=0/0
GNSS_CMD stop rc=0
```
- **12/12 Sahara 镜像全量传输完成**（含 `qdsp6sw.mbn` + `apps.mbn`），进入 `AMSS (ee=2) / MHI M0 (mst=2)`；
- **`qrtr_ok=84, qrtr_bad=0`**，**`ch=0x000001ff`（9/9 全部 QMI 服务上线：`WDS|DMS|NAS|UIM|WDA|DPM|WMS|RMTFS|LOC`）**；
- **脱敏 QMI 探针全通**：`DMS` 修订版本响应（len=75）、`op_mode=5`、`UIM` 卡状态（`qmi_err=0, slots=2`）、`NAS` 注册态（`reg=2` 搜索/无卡）、信号强度（`rssi=-128 dBm`）；
- **QMI LOC 按需状态机**：`COM4 gnss start` 推进至 `st=1 lease=1 disp=1`（向真实 `LOC 0x10` 发出 `REG_EVENTS`），`gnss stop rc=0`。

## 3. Wave 2A：`#21` UEFI `ULOG v2` 跨双启验证
- `RamoopsLogLib.c` 升级至 `ULOG v2`（24 B 头含 `boot_generation` / `reset_cause`，空/无效旧控制台时清零旧 `ULOG` 防回放，故障回落等待由 `8s` 缩短至 `2s`）；
- `EnumaUsbCdc.cpp` 兼容 v1/v2 读取并输出 `gen=`、`cause=`；
- 实机连续双启铁证：
  - Boot 1：`UEFI_LOG magic=ULOG ver=2 gen=1 cause=0 len=15827 crc=0xa9017d7f`
  - Boot 2：`UEFI_LOG magic=ULOG ver=2 gen=2 cause=0 len=15732 crc=0x104af98b`

## 4. Wave 2B：`#45` `ACM_IO` `inBuf[4]` 遥测与句柄透传
- 修复 `NativeKeyStoreEvents.cpp` 中 `acm_cmd` 误读 `'DRCS'` magic (`inBuf[0..3]`) → 改读 `inBuf[4..7]`，并为 `kSelDeviceState`/`kSelExtendedDeviceState` 补齐 `in[0]` keybag 句柄透传；
- 实机铁证：`ACM_IO cmds=77 miss=0(r=0) sys=1 last=c2/dt0/ct0/rc0 mask=0x8001006080004`、`AKS init=1 has_pw=0 locked=0 sls=3 bypass=0 gen=2`；
- `#45` 剩余 Phase 2 `/usr/lib/libBKDM2.dylib` 2D 面容解锁留待独立专项推进。
