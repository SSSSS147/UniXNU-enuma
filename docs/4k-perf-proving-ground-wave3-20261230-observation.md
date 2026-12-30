# 4 KiB 极限性能试验场 Wave 3 实机观测报告（2026-12-30）

## 一、构建与门禁

- **分支与镜像**：`UniXNU-enuma` `main`，`out/current/bootimg-0.bin` = **`182,534,144 B`（`174.08 MiB <= 176 MiB`）**。
- **四项仓门禁**：
  - 主机 C11 ASan+UBSan 单测（`scripts/run_host_c_tests.sh`）：**`PASS=30 FAIL=0`**（新增 `test_fairplay_aes`）。
  - Python 单测（`unittest discover -s scripts/tests -p 'test_*.py'`）：**`Ran 95 tests, OK (skipped=2)`**。
  - 输入门禁（`bk check inputs --deny-history`）：**`511 unique files, 0 failures, 0 historical dependencies — PASS inputs`**。
  - 官方记录校验（`porting-record.py check`）：**`enuma: 14 structured areas checked`**。

## 二、Wave 3 落地内容（100% 通用，零 App 硬编码）

1. **Wave 3A — ARMv8.2-A 硬件 AES 加速 FairPlay 页解密**：
   - 新增纯 ARM64 汇编 `package/fairplay/HakiosAesArm64.S`（按 XNU EL1 `BUILDKERNEL=1` 规范完整保存/恢复 `v0..v15`，退出前清零密钥与明文寄存器，使用 Equivalent Inverse Cipher `aesd`/`aesimc` 流水线解密 4 KiB CBC 页）。
   - `package/fairplay/HakiosFairPlayCore.h` 新增可选钩子 `g_hakios_fp_aes_hw_fn`；`package/fairplay/hakios_fairplay.c` 启动时读取 `enuma-fp-hwaes`（默认 `1`），通过 64B 向量原地/分离双模式与纯 C 软件 AES 逐字节自检后启用。
   - `profiles/enuma/keystore.py` 单独以 `-x assembler-with-cpp -march=armv8.2-a+crypto` 编译 `HakiosAesArm64.S`，不影响 C 文件 `-mno-implicit-float`；新增 `package/fairplay/test_fairplay_aes.c` 覆盖 FIPS-197 ECB/CBC 4 KiB 往返。
2. **Wave 3B — `apple_protect_pager` 32 KiB 批量多页预填**：
   - `profiles/enuma/vm-apple-protect-object.py` 新增 `enuma-ap-prefill=32768`（8 × 4 KiB 页，最大 `65536`，`0` 禁用），夹紧在 `[offset, pager->crypto_end)` 内扩展 `upl_size` 并将循环与 `pl_count` 严格绑定到实际 `upl->u_size`。
3. **Wave 3D — 冷启窗口 Prime 3.18 GHz + L3/DDR 满频持续保持**：
   - `package/power/EnumaCpuFreq.cpp` 弱符号读取 `enuma_fp_dec_pages` 与 `cs_native4k_bytes`；当 `fp_dec_delta >= 8 || cs4k_delta >= 262144` 时持续续期 `1.5s` `launch_boost`（不再被 3 秒触控超时截断），加载结束即回落低功耗档。
4. **顺手根治 Wave 2C 遗留：`NativeMetal` 共享缓存二级分片沙盒拦截**：
   - 在实机 `klog` 捕获 `Sandbox: backboardd(58) deny(1) file-write-create .../air-v3/01/3b` 与 `.../pso-v1/fe/3b`。
   - `patches/xnu/enuma-sandbox-metal-cache.patch` O(1) `v_name` 预过滤补齐 2 位十六进制分片目录名（`00`..`ff`）与 `.nmpso`/`.nmir3` 后缀，路径缓冲扩至 `256 B`。

## 三、实机量化结果

| 指标 | 冷态 `cs4k` 基线 | Wave 2（二启） | Wave 3 实测 | 累计变化 |
| --- | --- | --- | --- | --- |
| 背光点亮 `BL_HIST[0]` | `42,755 ms` | `42,959 ms` | **`35,214 ms`** | **`-7.54 s`（`-17.6%`）** |
| 锁屏就绪 `BL_HIST[1]` | `77,772 ms` | `63,936 ms` | **`59,371 ms`** | **`-18.40 s`（`-23.7%`）** |
| `PROF_CS4K` 命中 | `0 / 28`（`3.29 GB`） | `28 / 28`（`9.93 MB`） | **`28 / 28`（`9.93 MB`）** | **`-99.7%` 读取** |
| 共享着色器缓存真实落盘 | 二级分片被拒、目录为空 | 二级分片仍被拒 | **`pso-v1/fe/4e/*.nmpso` & `air-v3/67/ee/*.nmir3` 真实落盘** | **零沙盒拒绝，彻底打通** |
| 桌面静置功耗与温度 | `GPU lvl=1` | `GPU lvl=1`, `BATT +223 mA` | **`CPU=883/1056/1075 L3=825`, `GPU lvl=1 busy=0`, `T=48/41/29°C`, `BATT 100% 0 mA`** | **完全达标** |

## 四、抖音冷启动 Wave 1 vs Wave 2 vs Wave 3 实机 A/B 对比

（满电 `100%`、UBWC 桌面 `VIG0=0xca014000`、`tap 1945 1500` 启动 `AwemeCore` `1.05 GB` + 3 次上滑切流，55s 连续采证）

| 指标 | Wave 1 (`425fc69`) | Wave 2 (`306b78b`) | Wave 3 (`0d54753`) 实测 | 变化 |
| --- | --- | --- | --- | --- |
| 抖音冷启 → `VMEDIA seq=1`（Venus 启播） | `~34–37 s` | `~34–39 s` | **`25.8 s`** | **`-8 ~ -13 s`** |
| 抖音冷启 → 首帧视频播放（`ebd > 0`） | `~37–40 s` | `~39 s` | **`26.6–28.4 s`**（`t=28.4s` 已 `ebd=53`） | **`~11 s` 提速** |
| FairPlay 缺页请求次数（至首帧） | `~40,730` | `35,925` | **`9,648`**（预填 `51,693` 页） | **`-73.1%`（`3.72×`）** |
| FairPlay AES 解密总耗时（至首帧） | 未拆分 | `5.90 s`（`164 µs/页`） | **`0.134 s`（`2.60 µs/页`）** | **`44×` 提速（`-5.77 s`）** |
| 全程 55s `PROF_FP dec_pg` / `dec_us` | — | `44,709 页` / `12.24 s` | **`90,721 页` / `0.302 s`** | **2× 页量仅 1/40 耗时** |
| Venus 4 视频连切 | `ebd=831 smmu=0` | `ebd=669 smmu=0` | **`seq=4 ebd=677 fbd1=691(nz=677) err=0x0`** | **零绿帧零错误** |
| `com.nativeadreno.metal` 分片增长 | 无 | 二级分片被拒 | **`pso-v1`: 80→94， `air-v3`: 116→132** | **随三方冷启真实增长** |

> 另注：采证期间 `klog` 抓到 1 条可后续顺手静默的日志 `Sandbox: backboardd(58) deny(1) file-write-mode .../pso-v1/75/ac/.xxx.tmp`（`fchmod` 触发 `mac_vnode_check_setmode`，不影响 `.nmpso`/`.nmir3` 落盘与重命名，留待 Wave 4 顺手放行 `setmode` 钩子）。

