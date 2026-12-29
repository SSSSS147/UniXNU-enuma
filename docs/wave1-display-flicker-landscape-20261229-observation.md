# Wave 1 Observation — `#52` 锁屏/亮屏 Apple Logo 闪烁修复与 `#53` 横屏背景/圆角回归修复（2026-12-29）

## 1. `#52` 反复锁屏/亮屏后滑动桌面在桌面与 Apple Logo 之间 120 Hz 闪烁（已实机闭环）

### 根因
- 短时间连续锁屏/亮屏重建 DPU 直扫槽位时，三缓冲 `gEnumaScanoutSlotPa` / `enumaUbwcEntries` 发生非幂等槽位覆盖与驱逐残留：第 3 槽（`0xca000000`）丢失 `+0x14000` UBWC 4.0 偏移，退化回指向开机旧线性/Apple Logo 缓冲，滑动桌面翻页轮播三缓冲时即以 120 Hz 在桌面与 Apple Logo 之间交替闪烁。

### 修复与离线单测
- `UniXNU-enuma/profiles/enuma/binding_display.py`：
  - 将 `enumaUbwcStore` 改为幂等更新；
  - 新增 `native_adreno_ensure_ubwc_companion` 确保 UBWC companion 映射就绪；
  - 槽位驱逐时同步清理对应条目，防止悬空旧线性槽位复用；
  - 新增 `clearBootFramebufferOnce` 在首个有效合成帧上屏后清黑旧 boot framebuffer。
- `UniXNU-enuma/profiles/enuma/binding_gpu.py`：
  - 在 UBWC 处理路径中始终确保 companion 映射有效。
- `UniXNU-enuma/package/display/test_ubwc_slots.c`（已接入 `scripts/run_host_c_tests.sh`）：
  - 覆盖 UBWC 槽位幂等写入、驱逐清理与偏移保持测试；主机 C 单测 **`25/25 PASS`（ASan + UBSan）**。

### 实机验收（PASS）
- 设备：`enuma`（`out/current/bootimg-0.bin` = `174.09 MiB <= 176 MiB`）
- 复现压测：17.6 s 内连续 5× 锁屏/亮屏 + 12 次桌面左右滑动翻页：
  - `flips`: `411 -> 1457`
  - `DPU_DIRECT map=6`（全程不变，无异常重映射膨胀）、`boot=2`（全程不变）
  - 三缓冲全部保持 `+0x14000` UBWC 4.0 偏移：`0xca014000` / `0xcc014000` / `0xce014000`
  - `fmt0/fmt1=0xfa0000`、`mfail=0`
  - `GPU_REC n=0`、`CRASH=2`（零新增运行时崩溃）
  - 电量 `100%`、`0 mA`

---

## 2. `#53` 横屏控制中心/负一屏/App 资源库背景呈竖屏压缩态与圆角错误回归（遥测 PASS，待人工实眼复核）

### 根因
- `wh1stl3/NativeMetal` (`feat/enuma-a650`) 近期合入变更中，`_packA740Descriptor:...` 丢失了 `useRotPhys` 描述符打包路径，同时 `rotWritable` UBWC4 剥离/驱逐、只读场景下 `nm_v2_init_gpu_rot_logical_from_phys` 自拷贝以及 `needRotFlush` 刷新条件存在回归，导致横屏旋转采样背景（`CABackdropLayer`）与连续圆角渲染异常。

### 修复、单测与镜像构建
- `wh1stl3/NativeMetal`（`mac-mini:~/nm-enuma-build`，分支 `feat/enuma-a650`，commit **`4f24e00`** / `4f24e00e9b11bf3b84764c0fb8761920fb445132`）：
  - `objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm`：恢复 `_packA740Descriptor:...` 中的 `useRotPhys`、对 `rotWritable` UBWC4 strip/evict 加门控、保护 `nm_v2_init_gpu_rot_logical_from_phys` 中的只读自拷贝、放宽 `needRotFlush`。
  - 离线单测：`cpp/pm4-a650/tests/test_pso_sds_roundtrip.cpp`（ASan + UBSan）**PASS**。
- 产物打包与签名：
  - `NativeAdrenoMetal.bundle` 4 KiB 页签名 `CDHash=6eae9ecacfeb0e45a5fed55197031e5d86e0a2a8`（7,642 条预编译 shader，`fmt_ver=13`, `cabi_ver=6`）。
  - `assemble_rootfs_overlay.py --stage-nm-bundle`：`ASSEMBLE OK`（`macho=31/31 sig=1/1 extra=17/17 OK`）。
  - `out/current/bootimg-0.bin`：**`174.09 MiB <= 176 MiB`**。

### 实机遥测（PASS，目视像素复核待确认）
- `orient 3`（横屏）遥测：
  - `VIG0=0xca014000`、`map=6`、`mfail=0`、`fmt0/fmt1=0xfa0000`
  - `GPU_REC n=0`、`CRASH=2`（零新增崩溃）
- **说明**：由于 `COM4 snap` 不解码 UBWC 4.0 帧缓冲，横屏控制中心/负一屏/App 资源库背景比例与 Spotlight/卡片圆角的实图像素验收**待人工在平板物理屏幕目视确认**后最终闭环 `#53`。
