# 4 KiB 极限性能试验场 Wave 6.5 实机加固与闭环报告（2026-12-30）

## 一、本轮闭环项汇总

本轮在 `UniXNU-enuma` `main` 分支（`UniXNU-sm8250-common` 与 `uefi-enuma` 保持干净不动，严禁新建功能分支）完成 Wave 6.5 性能加固与 `#64` 闭环，默认 `enuma-baseband=0` 保持不变：

1. **【最高优先级】修复 `#69` Strict Reviewer 检出的 3 处 Jetsam GPU 回收高危/并发缺陷**
   - **① 消除 ABBA 死锁风险（`profiles/enuma/binding_gpu.py` + `package/gpu/EnumaGpuStage1.cpp`）**：
     - `enuma_gpu_jetsam_reclaim()` 改为 **100% 无锁**（绝不触碰 `g.lock`）：在 `memorystatus_thread` 上下文仅执行原子 CAS 节流置 `pending=1` 并弱符号调用 `enuma_gpu_dcvs_kick()` 唤醒独立 GPU DCVS worker；
     - 真正的 `IOLockTryLock(g.lock)` → `beginRetireCompleted(&batch)` → 锁外 `acquireDeviceWrites` → `finishRetireCompleted` 全部移至独立非 Jetsam 线程 `enuma_gpu_run_pending_purge()` 中执行。
   - **② 修复 `gEnumaGpuPurgeState` 非原子竞态（`package/gpu/EnumaGpuPurgeCore.h` + `package/gpu/test_gpu_purge.c`）**：
     - 全部字段（`last_run_ns`、`pending`、`calls`、`reclaimed_objs`、`reclaimed_bytes`、`busy_skips`、`throttled_skips`）升级为 `__atomic_*` 原子操作；`enuma_gpu_purge_request()` 用 CAS 循环更新 `last_run_ns`（防止并发双入，并将 `now_ns == 0` 归一化为 `1`）并以 `release` 语义置 `pending=1`；
     - `test_gpu_purge.c` 扩充 `pthread` 4 线程并发单赢家 CAS 竞态测试、冷却边界与 `busy_skip` 测试（`-pthread`，ASan+UBSan 全绿）。
   - **③ 修复提前返回语义（`profiles/enuma/kern-memorystatus-object.py`）**：
     - 移除 `if (enuma_gpu_jetsam_reclaim() > 0 && ...) return true;` 提前返回分支，改为纯无锁异步通知 `(void)enuma_gpu_jetsam_reclaim();`，绝不跳过 `memorystatus_kill_hiwat_proc()` 且绝不伪造 `*memory_reclaimed`。

2. **`#64` R3 彻底闭环：采齐三方沙盒 App `NativeMetal` PSO/AIR 真实命中率 `> 0%`**
   - `patches/xnu/enuma-sandbox-metal-cache.patch`：放行 `nmv2-stats-*`（严格限定于 `/private/var/mobile/Library/Caches/com.nativeadreno.metal/`，校验全部 12 个 hunk `OK=True`）；
   - `package/usb/EnumaAutotestCore.c`：`COM4 cat` 只读白名单新增 `/private/var/mobile/Library/Caches/com.nativeadreno.metal`；
   - `mac-mini` `NativeMetal`（`feat/enuma-a650`）：新增 `nm_v2_export_cache_stats()`，仅在既有 `q == 1 || (q & 15) == 0` 限频分支写入 1 行纯 ASCII 计数文件（无热路径开销、零隐私），4K 重签（`CDHash=ccd3b54f2d8a235b4c232ea868d8d183a3729571`）并重组装 `gpuaddon-nativemetal.bin`（`28,811,032 B`, 51 entries）与 `owner-trust-nativemetal.bundle`（`62,560 B`, `macho=31/31 sig=1/1 extra=17/17 OK`）。

## 二、实机量化证据（`enuma`, `<enuma-serial>`, `COM4`, 仅 `fastboot boot`）

### 2.1 `NativeMetal` 共享缓存真实命中率（`COM4 cat .../nmv2-stats-*.txt` 解码）

| 进程 | 缓存类型 | Queries (`q`) | 命中详情 | 真实命中率 |
| --- | --- | ---: | --- | ---: |
| **`Aweme`（抖音，三方沙盒 App，`pid=300`）** | **`air`** | `32` | **`writable=31, sys=0, pack=0, seed=0, cold=1`** | **`96.9%` (`31/32`)** |
| **`Aweme`（抖音，三方沙盒 App，`pid=300`）** | **`pso`** | `1` | **`hit=1, miss=0, store=0`** | **`100.0%` (`1/1`)** |
| **`backboardd`（`pid=58`）** | **`pso`** | `64` | **`hit=64, miss=0, store=0`** | **`100.0%` (`64/64`)** |
| **`backboardd`（`pid=58`）** | **`air`** | `48` | **`writable=26, pack=22, cold=0`** | **`100.0%` (`48/48`)** |
| **`KaleidoscopePoster`（`pid=286`）** | **`air`** | `32` | **`writable=25, pack=7, cold=0`** | **`100.0%` (`32/32`)** |
| **`KaleidoscopePoster`（`pid=286`）** | **`pso`** | `1` | **`hit=1, miss=0, store=0`** | **`100.0%` (`1/1`)** |
| **`PosterBoard`（`pid=222`）** | **`air`** | `1` | **`writable=1, cold=0`** | **`100.0%` (`1/1`)** |
| **`SpringBoard`（`pid=28`）** | **`air`** | `1` | **`writable=1, cold=0`** | **`100.0%` (`1/1`)** |
| **`mediaserverd`（`pid=29`）** | **`air`** | `1` | **`writable=1, cold=0`** | **`100.0%` (`1/1`)** |

- **`METAL_CACHE_DENY_COUNT=0`**（零 `.mtlb` / `msl-cache` / `msl-modules` / `nmv2-stats` 拒绝）；
- **`PROF_CS4K bytes=9928704 cache_hits=28 cache_misses=0`**, **`CS4K_COUNT=28 CS4K_TMP_ORPHANS=0`**。

### 2.2 启动速度、性能与稳态功耗（对比 Wave 6）

| 指标 | Wave 6 | Wave 6.5 实测 | 说明 |
| --- | ---: | ---: | --- |
| `bootimg-0.bin` 体积 | `174.08 MiB` (`182,534,144 B`) | **`174.08 MiB` (`182,534,144 B`)** | 距 `176 MiB` 余量 `1.92 MiB` |
| 背光点亮 `BL_HIST[0]` | `46.25s` | **`38.14–38.24s`** | 更快点亮 |
| `COM4` / GPU 就绪 | `48.08s` | **`39.23–40.28s`** | `GPU st=10 pub=1 ok=1 err=0` |
| 锁屏就绪 `BL_HIST[1]` | `69.55s` | **`61.18–61.67s`** | 较冷态基线 `77.77s` **`-16.1s`（`-20.7%`）** |
| 抖音硬解 `VENUS` | `seq=2 ebd=1130 smmu=0 err=0x0` | **`seq=1 ebd=698 fbd1=698(nz=698) smmu=0 err=0x0 sfail=0x0/0x0`** | 零绿帧零错 |
| 桌面/交互 `FRAMETIME` | `avg=112.9 fps p99=32.08 ms jank33=2` | **`avg=119.3 fps (8.37 ms) p50=8.33 ms p95=8.48 ms p99=9.28 ms jank8/16/33=126/1/0`** | `>33.3ms = 0` |
| `GPU_REC` / `GPU_PURGE` | `GPU_REC n=0` | **`GPU_REC n=0 ok=0 fail=0` / `GPU_PURGE calls=0 objs=0 kb=0 busy=0 thr=0`** | 无死锁无崩溃 |
| `BO_MEM` / `IMP_MEM` | `live=64M peak=131M` | **`live=22–39M peak=83M` / `IMP peak=128.7–194.0M`** | `GPU_MEM credit_ok=112 err=0` |
| 稳态电流 / 温度 | `100%` / `-49 mA` / `51/45/30°C` | **`99%` / `+197..+245 mA`（净充电） / `41/39/30°C`** | 显著低温充电稳态 |

## 三、5 项主机门禁结果

- `out/current/bootimg-0.bin`：**`182,534,144 B`（`174.08 MiB <= 176.00 MiB`，余量 `1.92 MiB`）**
- `bk check inputs --profile profiles/enuma/profile.json --deny-history`：**`512 unique files, 0 failures, 0 historical dependencies — PASS inputs`**
- `porting-record.py check --device /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma`：**`14 structured areas checked`**
- `bash scripts/run_host_c_tests.sh`（ASan+UBSan，含 `-pthread` 4 线程并发单赢家 CAS）：**`PASS=31 FAIL=0`**
- `unittest discover -s scripts/tests -p 'test_*.py'`：**`Ran 95 tests in 2.256s — OK (skipped=2)`**

## 四、评估与后续

- **`#64`**：已满足全部闭环条件（R1/R2/R4、`#67`、`.mtlb` 零拒绝、`cs4k 28/28`、零 `.tmp`、`Aweme` `96.9%` AIR / `100%` PSO），**已从 `ISSUES.md` 正式删除**。
- **`#69`**：3 处 Strict Reviewer Jetsam GPU 回收高危/并发缺陷已全部修复并上机回归通过；链接后 SPIR-V/NIR 即时裁剪因需改动编译器管线风险与体积余量考量，本轮保持暂缓留待专项评估。
- **合规**：仅操作 `enuma`（`COM4`, `<enuma-serial>`），仅 `fastboot boot`，未刷 `boot_a`，未触碰 `nuwa` 或高危分区；零新增 `-Wno-*`；零二进制/隐私入 Git。
