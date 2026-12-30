# 4 KiB 极限性能试验场 Wave 2 实机观测报告（2026-12-30）

## 一、构建与门禁

- **分支与镜像**：`UniXNU-enuma` `main`，`out/current/bootimg-0.bin` = **`182,534,144 B`（`174.08 MiB <= 176 MiB`）**。
- **`NativeMetal`（Adreno 650）overlay**：`mac-mini` 重编 4K 签名 `NativeAdrenoMetal.bundle`（`CDHash=d4240ed7ef5f932fca9857907a5e9f9f881b42ef`，保留 `#22` 相机 YCbCr `540/543` 与 `#53` 横屏 `useRotPhys` 修复），重打包 `gpuaddon-nativemetal.bin`（`28,807,832 B`, 51 entries）与 `owner-trust-nativemetal.bundle`（`62,560 B`）。
- **四项仓门禁**：
  - 主机 C11 ASan+UBSan 单测（`scripts/run_host_c_tests.sh`）：**`PASS=29 FAIL=0`**（新增 `test_ubwc_decode`）。
  - Python 单测（`unittest discover -s scripts/tests -p 'test_*.py'`）：**`Ran 95 tests, OK (skipped=2)`**。
  - 输入门禁（`bk check inputs --deny-history`）：**`510 unique files, 0 failures, 0 historical dependencies — PASS inputs`**。
  - 官方记录校验（`porting-record.py check`）：**`enuma: 14 structured areas checked`**。

## 二、Wave 2A–2D 落地清单

1. **Wave 2A（Wave 1 Reviewer R1–R4 + `#66` 热路径修复）**：
   - `R1` `patches/xnu/enuma-sandbox-metal-cache.patch`：统一 `enuma_path_prefix_match()` 严格 `/` 边界与 `enuma_is_allowed_shared_cache_vnode()`（覆盖 `com.nativeadreno.metal`、`pso-v2`、`pso-v1`、`air-v3`、`nircache`、`cs4k`、`fp-cache` 与相关后缀），补齐全部 10 个 VFS MAC 钩子（`open`/`create`/`lookup`/`access`/`stat`/`getattr`/`readdir`/`rename`/`unlink`/`truncate`）。
   - `#66` 热路径：`package/fairplay/hakios_fairplay.c` 将 `hakios_fp_dbg_entry()` 移入 `lck_rw_lock_shared(&g_fp_rwlock)` 与 `if (dbg_log)` 内部（正常热路径 0 `snprintf` / 0 UAF）；`profiles/enuma/vm-apple-protect-object.py` 切至 `--diag-level 0`。
   - `R2` `package/gpu/EnumaGpuStage1.cpp`：`enuma_rpmh_vote_ddr()` 先分配 `g_ddr_bw_lock` 再以 `__ATOMIC_RELEASE` 发布地址，读取端使用 `__ATOMIC_ACQUIRE`。
   - `R3` `package/video/VtHost.cpp`：`enuma_venus_dcache_sync_desc` 声明返回类型修正为 `int`。
   - `R4` `.github/workflows/ci.yml` 补入 `test_enuma_app_profiler.py` 并更新 C 单测计数（29）；修正 Wave 1 观察文档旧数值描述。
2. **Wave 2B（`#66` FairPlay 预读聚类 + `#64` ⑬a `cs_native4k` Data 卷持久化缓存）**：
   - `profiles/enuma/vm-apple-protect-object.py` 新增 `enuma-ap-cluster=131072`（128 KiB 顺序预读聚类）与无锁 `PROF_FP` 计数（`COM4 prof`）。
   - `profiles/enuma/ubc-object.py` 接线 `EnumaCs4kCache.h` 磁盘加载/写入（`enuma-cs4k-disk=1`），`package/EnumaFirstBootPrefs.c` 自动创建 `/private/var/db/cs4k`（`0755`）与 `/private/var/mobile/Library/Caches/com.nativeadreno.metal/{air-v3,pso-v1,pso-v2,nircache}`（`0777`），`package/usb/EnumaAutotestCore.c` 放行只读 `COM4 ls`。
3. **Wave 2C（`NativeMetal` 共享缓存权限与配额）**：
   - `NativeAdrenoMetalV2.mm`、`NativeMetalPsoCache.hpp`、`air_cache.cpp` 优先选用内核放行的 `/private/var/mobile/Library/Caches/com.nativeadreno.metal/<subName>`，新目录与条目文件改为 `0777`/`0666`（且 `mkdir_p` 绝不 `chmod` 已存在的祖先目录），默认配额由 `384 MiB` 升至 `1024/1536 MiB`。
   - 预编译 `air-cache.nmpack`（7,642 条，30.01 MiB，`fmt_ver=13, cabi_ver=6, chip_id=0x06050002`）。
4. **Wave 2D（`#65` 纯只读、零干扰 `COM4 snap`）**：
   - 彻底删除 `binding_display.py` 与 `EnumaUsbCdc.cpp` 中 `gEnumaSnapLinearHold`、`enuma_dpu_set_snap_linear_hold`、`gEnumaLinearMem` 与 `(1,1)` 触控注入。
   - 新增纯 C11 只读 Adreno A650 UBWC 4.0（4bpp `16×4` macrotile）解码核 `package/usb/EnumaUbwcDecode.h` 与主机 ASan+UBSan 单测 `package/usb/test_ubwc_decode.c`。

## 三、Wave 1 vs Wave 2 实机量化对比

| 指标 | Wave 1 / 冷态基线 | Wave 2 实测 | 变化 |
| --- | --- | --- | --- |
| `cs_native4k` 同步读取字节（冷启 → 二启） | `3,294,543,872 B`（`cache_hits=0, misses=28`） | `9,928,704 B`（`cache_hits=28, misses=0`） | **`-99.7%`（`331.8×`）** |
| `cs_native4k` `read_ticks` | `1,635,370,190` | `1,661,852` | **`-99.90%`（`984×`）** |
| `cs_native4k` `hash_ticks` | `74,880,131` | `213,065` | **`-99.72%`（`351×`）** |
| 锁屏就绪时间 `BL_HIST[1]`（首启写缓存 → 二启命中） | `77,772 ms` | `63,936 ms` | **`-13.84 s`（`-17.8%`）** |
| 抖音冷启 `AwemeCore` FairPlay 读盘（Wave 2A+2B 实测） | `+40,730` 次 4K 串行读 | `128 KiB` 预读后 `fault_us=1.94 s`（35,925 页）；软件解密 `dec_us=5.90 s` | **I/O 约 `6×` 收窄；锁定下一阶段硬件 AES 加速靶点** |
| `COM4 snap preview`（UBWC 4.0 活跃期） | 迫使 `DPU VIG0` 退回线性并闪烁、CRC 卡旧帧 | `DPU VIG0` 全程保持 `+0x14000`（`0xce014000`→`0xcc014000`），`SNAP_DBG ubwc=1 ro=1 dec=1`，切屏 CRC32 `0xb74450d2`→`0x280aae0e` | **零干扰、零线性回退、零闪烁（`#65` 闭环）** |
| 共享着色器缓存目录（跨重启保留） | 无法跨进程共享 | `pso-v1` 79 分片目录、`air-v3` 115 分片目录，`klog` 零 `nativeadreno` 沙盒拒绝 | **目录打通（子目录条目写入/二次命中待下一轮专项核验）** |
| 桌面静置功耗门禁 | `GPU lvl=1` | `GPU lvl=1 busy=0`，`BATT 99% m_ma=+223 mA`，`AKS has_pw=0` | **达标（正充电）** |

## 四、后续 Wave 3（通用大包冷启 4K 页税优化，零 App 硬编码）

基于 `PROF_FP` 精确拆解，对所有三方应用通用的 4 项下一阶段优化：
1. **Wave 3A**：ARMv8.2-A 硬件 AES（`aese`/`aesd`/`aesmc`/`aesimc`）加速 `hakios_fp_page_decrypt()`（将软件解密 `~5.90 s` 压至 `< 0.6 s`）。
2. **Wave 3B**：`apple_protect_pager` 单次缺页批量解密并预填 4～8 个 4 KiB 页（砍掉 75%～87% 4K 缺页陷阱）。
3. **Wave 3C**：核查并打通 `dyld4` Launch Closure 在 4 KiB 页下的持久化复用。
4. **Wave 3D**：冷启窗口 Prime 超大核（3.18 GHz）+ L3 + DDR 满频突发保持（启动完成即回落）。
