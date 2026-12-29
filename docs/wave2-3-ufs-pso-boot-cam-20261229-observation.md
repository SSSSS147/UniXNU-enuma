# Wave 2 + Wave 3 Part 1 实机验证记录（2026-12-29）

- **设备**：Xiaomi Pad 5 Pro 5G（`enuma` / SM8250-AC / iPadOS 17.7.11 `21H461`, `arm64`, 4 KiB 页）
- **引导方式**：仅 `fastboot -s <serial> boot out/current/bootimg-0.bin`（`getvar product == enuma` 唯一命中；未刷写 `boot_a`）
- **镜像**：`out/current/bootimg-0.bin` = **`182,546,432 B`（`174.09 MiB <= 176 MiB`）**，`sha256=2188bafbccb37459ecbf72e5b2b6e221af9ae6159ad8d47bc094ac0cc6f2c93e`
- **NativeMetal**：`wh1stl3/NativeMetal` `feat/enuma-a650 @ edba70a`（`CDHash=4edfe7df3b2a71ff998025b5e49daca8bbd81775`，`air-cache.nmpack` 7,642 条 `fmt_ver=13, cabi_ver=6, chip_id=0x06050002`）
- **Overlay**：`gpuaddon-nativemetal.bin` (`28,791,696 B`, 51 entries)、`owner-trust-nativemetal.bundle` (`62,560 B`, 3 modules, `macho=31/31 sig=1/1 extra=17/17 OK`)，`enuma_cam_hook.dylib` `CDHash=f4cb9a8a382712e251f84899a753c479a024fd24`

## 1. `#46` UFS 3.1 完整闭环（实机 2/2 连续冷启 PASS）
- **根因（`UFS_LINK mask=0x0`）**：`profiles/enuma/store-ufs.py` 中 `enumaUfsDmeGet()` 误轮询偏移 `0x34`（`HCE`，bit 3 保留恒为 0）而非 `0x30`（`HCS.UCRDY` bit 3），导致每次 `DME_GET` 立即返回失败。
- **修复**：
  - 在 `package/storage/EnumaUfsQueueCore.h` 落地纯 C `enuma_ufs_dme_get()`（轮询 `HCS 0x30` `UCRDY`、发令前/读后 W1C 清 `IS.UCCS`）与 UFS 3.1 Query Read Flag `fWriteBoosterEn`；
  - 落地 31 槽非阻塞真异步读写引擎（`NativeUfsBlock` 与 `NativeRamBlock` `disk1` `userdata` 读写均经 `native_ufs_store_async_rw()` 提交 doorbell 后立即返回，由 `enumaUfsAsyncWorkerThread` 校验并释放 slot 后回调 `comp.action`）；保留 `enuma-ufs-ia=0` 默认避免 `UTRIACR` 中断放大；
  - `COM4 ufs` 新增 `UFS_ASYNC en/r/w/err/pk` 遥测；修复首启实测暴露的 31 槽 ISR-vs-worker 双认领竞态（`enumaUfsIsr` 不再提前清 `gUfsOutstanding`，`dbr`/`ocs==0x0f` 校验，doorbell 在 `gSlotLock` 内串行）。
- **主机单测**：`test_ufs_queue` 10/10 ASan+UBSan PASS（全套 `run_host_c_tests.sh` **25/25 PASS**）。
- **实机数据（连续 2 次冷启）**：
  - Boot #1：`UFS_LINK mask=0x1f txG=3 rxG=3 lanes=2 hs=2 wb=0 ia=0x0 ia_rst=0` | `UFS_ASYNC en=1 r=341560 w=33749 err=0 pk=31` | `sense=0x0` | 中断比 `354898 / 375309 = 0.946×/op <= 1.0×`
  - Boot #1 `UFS_BENCH ok=1`：`seq1=601.1 MB/s`（基线 `520.1`，**`+15.6%`**）、`seq8=626.3 MB/s`（基线 `678.0`）、`r4k1=9,787 IOPS (102 us)`（基线 `12,380 / 80 us`）、`r4k16=69,676 IOPS (272.1 MB/s)`（基线 `70,495 / 275.3 MB/s`）
  - Boot #2：`UFS_LINK mask=0x1f txG=3 rxG=3 lanes=2 hs=2 wb=0` | `UFS_ASYNC en=1 r=293084 w=8188 err=0 pk=31` | `sense=0x0` | 中断比 `277139 / 301272 = 0.920×/op <= 1.0×`

## 2. `#47` Adreno 650 `NativeMetal` `pso-v2` 磁盘缓存（实机 2/2 连续冷启 PASS）
- **根因**：A650 在 SDS PM4 流中额外发出 `CP_LOAD_STATE6_GEOM`（op 50）/ `CP_LOAD_STATE6_FRAG`（op 52）间接着色器 icache 加载包（内嵌 `pl.vs_va`/`pl.fs_va`）。旧 `NativeMetalPsoCache.hpp` 仅清零/重定位 `CP_CONTEXT_REG_BUNCH`，热重载时 `CP_LOAD_STATE6_*` 仍指向未映射冷启 VA，触发 `rbbm=0xe71015` hang。
- **修复**（`wh1stl3/NativeMetal` `feat/enuma-a650 @ edba70a`）：
  - `kFormatVersion` `1u -> 2u`（自动失效旧 v1 脏缓存）；
  - `SdsRelocs` 新增 `vs_ls6_lo/hi` 与 `fs_ls6_lo/hi`，`extract_sds_template()` 清零并校验，`patch_sds_template()` 重定位并 fail-closed 拦截未知间接 LS6；
  - 解除 A650 默认关闭规避，`test_pso_sds_roundtrip` 新增真实 A650 emitter 落盘往返 + 逐字节 `memcmp`（ASan+UBSan PASS）。
- **实机数据（连续 2 次冷启）**：
  - Boot #1：`GPU_REC n=0`、`rbbm=0x1`、`GPU_JOB n=1096 long=0 max=5678`
  - Boot #2（热缓存 + `key home` 解锁 + 8 次桌面滑动）：`GPU_REC n=0`、`rbbm=0x1 rptr=0xfc8 wptr=0xfc8`、`GPU_JOB n=230 long=0 max=6794`、`DPU_DIRECT flips=205 map=6 mfail=0 slow=0 maxus=8743 fb=0 boot=1`、`VIG0=0xcc014000`、`fmt0/fmt1=0xfa0000`、`SpringBoard`/`backboardd` 零崩溃

## 3. `#48` 开机时间 Phase 1（18 个里程碑全通，29/29 系统 App 保留）
- **落地项**：
  - `profiles/enuma/arkv-objects.py`：`NGPUADD2` FNV-1a64 摘要快路径（命中时校验 `NativeAdrenoMetal` + `air-cache.nmpack` 存在后跳过 51 个文件 `79.88 MiB` 重复解压与 `memcmp`）；
  - `package/EnumaFirstBootPrefs.c`：跳过内容一致的 skip-setup plists/`hakios_sapd` 重复 `O_TRUNC`+`fsync()` 及已存在目录的 `fchown`/`fchmod`（保留 `ls_opt=1`）；
  - 接通 `PE_INIT..FLIP_4` 18 个 `EnumaBootTiming` 里程碑。
- **实机数据（Boot #2）**：
  - `PE_INIT (42.9s) -> BSD_INIT (45.6s) -> DATA_MOUNT (46.1s) -> NGPU_INSTALL (47.2s, 1.1s!) -> FIRSTBOOT_PREFS (47.2s, 0.0s!) -> launchd (47.3s)`
  - 剩余 Apple Logo 阶段精确拆解：**`launchd (47.3s) -> SpringBoard (75.8s) = 28.5s`**（Boot #1 亦为 `497.5s -> 526.0s = 28.5s`）、`SpringBoard -> FLIP_1 (88.5s) -> FLIP_4 (89.8s) = 14.0s`。
  - `/Applications` 实测完整保留 **29/29** 个 `.app`。

## 4. `#22` 摄像头步幅修复与 C7 钩子诊断
- 修复 `ENUMA_CAMERA_FRONT_STRIDE`：`2048u -> 2112u`（对齐 `SM8250_CAMSS_DMA_ALIGN=64u` 的 `sm8250_raw10_stride_bytes(1640)`），`EnumaCameraDriver.cpp` 改为动态计算，`test_camera` 6/6 PASS（新增 `1640×1232` 回归）。
- `enuma_cam_hook.m`（`CDHash=f4cb9a8a382712e251f84899a753c479a024fd24`）放宽 `MediaType`/ID 匹配并新增入口位与日志。
- 实机 `CAM_C5`：`svc=1 ops=0x01020002 st=0 seq=0 r0..3=0x1f,0x0,0x0,0x0 r4..7=0x7f3,0x0,0x0,0x1`（新增 `0x80|0x100|0x200|0x400`，确认全部 4 个 `FigCaptureSourceBackings` 入口均已命中；但 `0x04` 仍为 0、`r5=0`，`/private/var/log/enuma-cam-hook.log` 因沙盒未生成）。

## 5. 电源状态
- Boot #2 测试后 `BATT_FG m_ok=1 m_mv=4422 m_ma=-307 m_soc=99`（净放电 `> 100 mA`），已立即安全重启回 `fastboot` 保电。

## 6. 补充实机取证（Boot #3–#5：`#53` / `#51` / `#48` / `#22`）
- **`#53` 横屏渲染回归（4/4 实拍通过，已从 `ISSUES.md` 移除）**：
  - 通过 `OsmoAction5pro` 实拍完成横屏 `orient 3` 全部 4 个视图复核：App 资源库（`land_lib3.jpg`）、负一屏（`land_today4.jpg`）、Spotlight（`land_spot.jpg`）、控制中心（`land_cc_final.jpg`，修正 `2560×1600` 坐标系后 `swipe 2550 1550 1800 1550 300` 拉出）；背景壁纸均呈完整横屏比例、无竖屏压缩，卡片与模块连续圆角正常。
- **`#51` 微信前台点击与闪退取证**：
  - Boot #3 点击 `(1310, 864)`：`UFS_ASYNC r +657 / w +905 err=0 pk=31`、`GPU_JOB +196 long +1 max=14274`、`DPU_DIRECT +193 maxus=9532`、`GPU_REC n=0`；黑屏后触发 `CRASH #4`：`WeChat pid=239` `Library not loaded: @rpath/xfile.framework/xfile`（当前平板安装的 `WeChat.app` 缺失该框架）。
- **`#48` 开机时间 Phase 2 早启 `klog` 精确拆解（Boot #4/#5，保留 29/29 系统 App）**：
  - `early_klog.txt`：`35.48s → 36.89s`（内核挂载、`NGPUADD2` 摘要快路径、overlay、firstboot prefs、GPU/HID bringup）全部仅 **`1.41s`**。
  - `klog_50s.txt` / `klog_65s.txt`：`launchd` `36.9s` 启动 → 并行 PIL（`adsp 41.6–43.0s`、`wifi 46.9–47.7s`、`slpi 49.4–49.8s`）→ **`49.8–61.7s` 静默 `11.9s`** → **`enuma-sr: call=1 size=0xc45ed000 slide=1 kr=0`（`61.68s`, `+24.8s`）** → `keybagd/exclaves-boot/MSUEarlyBootTask (63.6–64.6s)` → `SpringBoard (65.9s)` → `FLIP_1 (78.8s)` → `FLIP_4 (79.6s)`。
- **`#22` 摄像头 `enuma_cam_hook.dylib` `r6`/`r7` 标量取证（Boot #5，`CDHash=e51b7b6a6c307dcbc9c59ca10134169af69c471a`）**：
  - `CAM st=6 rc=0 front=0x885a camss=0x00040800 ldo=0x53 rdy=1`、`CAM_CAP st=7 pkts=1234 ecc=0x0 crc=0 bytes=2465856 fsr=0x0`；
  - `CAM_C5 svc=1 ops=0x02020003 st=0 seq=0 r0..3=0x1f,0x0,0x0,0x0 r4..7=0x7f3,0x0,0x0,0x1010801`——证实 `FigCaptureSourceBackings` 共调用 **11 次**（`init=1, add=1, infos=8, shared=1`），**全部返回空数组（`r6=0`）**，且 `handleCMIOChanged`（`r4&0x08`）从未触发。
