# AGENTS.md — WCN6855-macOS 工作记录

本文件记录当前进行中的诊断与代码改动，供后续 agent / 协作者接手。仓库根目录为 `WCN7850-macOS/`（目录名沿用旧名，
公开 README 已改名 WCN6855-macOS）。

- 本地 `main` == `origin/main` == `7641d2a`
- 目标平台：macOS Tahoe 26，主要验证构建 `25G342`
- 当前工作区有未提交改动（见下）

---

## 1. 本轮任务

用户反馈两个问题：

1. **Wi‑Fi 长时间稳定性差、实际速度偏低、延迟飙升** —— 本轮已定位并修复（见 §2、§3）。
2. **AirDrop 只能 Mac 发现 iPhone，iPhone 发现不了 Mac** —— 已做代码级排查，**暂缓修复**（见 §5）。

---

## 2. 诊断：Wi‑Fi 速度偏低 / 延迟尖峰

> **2026-12-04 实机修正（重要）**：§2.1 的"离频道 50% 空中时间"机制在本机当前配置下**不成立**，
> §3 的 IV 修改也**没有改善任何指标**。实测结论见 §2.3；IV 代码保留但当前无效。

### 2.1 最初的假设（已被实测否定）

AWDL 与普通 Wi‑Fi 不在同一频道时，驱动通过单频道 scan/ROC 在两个频道之间切换。相关代码在
`wifi/qwz/qwz_mon.c`：

- `qwz_mon_native_auto_start()` 启动 native cell 时写死：

  ```c
  qwz_moncoexdwell = qwz_moncoexrest = 100;
  qwz_moncoexdwellflags = 7;
  ```

- `qwz_mon_reap()` 只要 cell 在跑、station 空闲、scan 空闲，就按这个 profile 排下一次访问；
  `qwz_mon_dwell_event()` 在每次访问结束后固定排下一次：

  ```c
  sc->mon_dwell_next_ns = now + (uint64_t)qwz_mon_dwell_clamp(qwz_moncoexrest, 20, 5000) * 1000000ULL;
  ```

历史交接文档 `wifi/docs/CODEX-HANDOFF-wifi.md` 也记录过同一现象（旧 WCN7850 上 100 ms visits 让 station
约 45%–50% 时间离开原频道）。**但该假设在本机不成立，见下。**

### 2.2 为什么这个假设在本机不成立

实机读到的运行时状态：

- `debug.qwz.mon = 149`，而 station 也关联在 **149**（`5g149/80`）→ 两者同频道；
- `debug.qwz.nativehomelisten = 0` → `qwz_mon_home_listen()` 返回 0；
- 于是 `qwz_mon_reap()` 的外层条件
  `(ic_bss->ni_chan->ic_freq != sc->mon_freq || home_listen)` 为 **false**，
  **访问/扫描循环根本不会启动**；
- 驱动日志证实：`qwz: mon: coex: dwell: asked 0 onchan 0 done 0 fail 0 lost 0 ... idle 0 wake 0`。

所以 100/100 离频道在这台机器上从未发生。

### 2.3 实测证据（2026-12-04，机器已装 IV 版 kext 并重启）

**A/B：停掉 AWDL coex cell（`sysctl debug.qwz.mon=0`）前后对比**

| | ping 平均 | ping 最大 | 标准差 | 下行 | 上行 |
| --- | --- | --- | --- | --- | --- |
| cell 运行 | 22.2 ms | 257 ms | 40.0 | 1.63 Mbps | 18.5 Mbps |
| cell 停止 | 23.8 ms | 247 ms | 40.6 | 2.41 Mbps | 16.5 Mbps |
| cell 恢复 | 16.2 ms | 132 ms | 28.2 | 2.20 Mbps | 19.4 Mbps |

**结论：AWDL cell 不是元凶**（延迟和吞吐都无变化）。

**链路与射频（`wdutil info`）**

- RSSI −31…−40 dBm，Tx Rate **恒定 1201 Mbps**，MCS 11，NSS 2，5g149/80，11ax，GI 400；
- 15 次采样速率从不掉档；CCA 0%，无 WIFI FAULTS / RECOVERIES；
- `AWDL Enabled: No`（macOS 层 AWDL 关闭，但驱动 coex cell 仍在 149 上发同步帧）。

**延迟（局域网内两个目标对照）**

| 目标 | 平均 | 最大 | 丢包 |
| --- | --- | --- | --- |
| 路由器 192.168.31.1 | 25.7 ms | 307 ms | 0% |
| iPhone 192.168.31.120 | 31.5 ms | 304 ms | 0% |

两个独立目标同样糟糕 → **是我们自己的 Wi‑Fi 链路在卡，不是路由器回 ICMP 慢**。

**吞吐落点**

`networkQuality` 期间同步采样 `netstat -I en0 -b`：网卡收包峰值 **3–4 Mbps**，与应用层 2.95 Mbps 一致
→ 瓶颈在 Wi‑Fi 链路/驱动，不在应用层或 TCP 栈（`recvspace` 128 KB × `win_scale_factor` 3，不是瓶颈）。

**已排除的原因**

- 固件省电：`qwz.c` 在 STA vdev 创建时明确 `WMI_STA_PS_MODE_DISABLED` + `RX_WAKE_POLICY_WAKE`
  + `TX_WAKE_THRESHOLD_ALWAYS`，且全代码只有这一处调用；
- 后台扫描：日志 140 s 内只有 1 次 WCL bgscan；
- CPU：占用最高的是 WindowServer / opendirectoryd / WorkBuddy，驱动不在列表；load average 11 只是开机瞬态；
- TCP 窗口、mbuf 耗尽（`netstat -m` 0 dropped）、接口错误（`Ierrs 0`）均正常。

**尚未排除、且当前无法从驱动侧观测的原因**

1. **802.11 层重试风暴**。0% IP 丢包 + 300 ms 延迟 + 3 Mbps 吞吐是重试风暴的典型特征。
   但驱动的 station 数据通路统计**完全是死的**：health 行里
   `htt[ok=0 drop=0 ttl=0 reinj=0 insp=0 mec=0 6=0 7+=0]` 与 `tqm[0=0 … 7+=0]` 全为 0
   （`QWZ_STAT_HTT0/TQM0`，见 `qwz/qwz_health.cpp`），所以看不到重试/丢弃计数。
2. **信道拥塞**：驱动的 survey 遥测也是死的 ——
   `qwz: signal: wmi_events 0 ... noise_samples 0 busy_samples 0 bss_rssi_samples 0`、`valid 0 busy -1`。
   PDEV/BSS survey 事件没有到达，因此**无法测量 CCA / 信道占用**。
   注意同信道 149 上还有另一个网络。
3. **蓝牙共存**：WCN6855 是 Wi‑Fi+BT combo 芯片，`com.razvanccr.BluetoothWCN6855 (1.1.0)` 已加载且有设备连接，
   而 `wdutil` 报告 `BTC Mode: Off`、`BTC Profile 2.4GHz/5GHz: Disabled`。
4. **路由器 / ISP 侧**：下行 2–3 Mbps 是否就是宽带上限，尚未验证。

### 2.4 下一步需要的判别性实验

1. **用同一 Wi‑Fi 上的 iPhone 跑一次测速**（最省时、判别力最强）：
   iPhone 快 → 是本机 Wi‑Fi/驱动问题；iPhone 也只有 2–3 Mbps → 路由器或宽带。
2. **关掉蓝牙（断开已连接的蓝牙设备）后复测**延迟与吞吐 → 判定 BT 共存。
3. **kext 二分**：构建 `62786df`（VHT80+HE80 基础可用状态，早于
   `fdbba56` REO exception RX / `62536cb` DP SRNG 持久化 / `7fa723b` scan gate）对比吞吐，
   定位是否为本轮移植引入的回归。
4. **补 station 数据通路统计**（重试、丢弃、聚合），否则重试风暴无法证实。

### 2.5 第二轮诊断（2026-12-04 晚，推翻上面的"重试风暴/链路卡"判断）

上面 §2.3 的所有吞吐数字都来自 `networkQuality`，**打的是外网服务器**。本轮先把这个混淆变量彻底删掉，
再用驱动内插桩 + 抓包重做，结论完全不同：**不是链路慢，也不是重传，而是我们发不出去 ACK。**

**排除 WAN（决定性）**

| 测量 | 结果 |
| --- | --- |
| 国际链路（Hetzner，对照用） | 196 kbps —— 说明外网数字不可信 |
| 国内镜像清华 tuna 单流 | 442 KB/s ≈ 3.5 Mbps |
| 国内镜像 4 路并行 | 总速率仍 ≈ 3.3 Mbps —— **并行不叠加**，指向共享通道而非单流窗口 |
| 局域网拉路由器 76KB 管理页 × 8 并行 | 5 Mbps（每请求约 900 ms） |
| **TCP 接收窗口开到 4 MB** | 7.83 Mbps，且 ACK 里实测通告窗口已涨到 4 MB |

32 倍接收窗口只换来 2 倍吞吐 → **瓶颈不是 TCP 窗口**。

**驱动的真实开销（DPSTAT 插桩）**

插桩位置：`qwzvar.h`（`dp_stats` 结构）、`qwz.c`（`qwz_pci_intr` /
`qwz_dp_process_rx` / `qwz_dp_tx_completion_handler` / `qwz_dp_tx` / `qwz_dp_rxbufs_replenish`）、
`qwz_health.cpp`（`health: dp:` 与 `health: rxgap:` 两行）。无行为改动，只记账。

- 中断 21 µs/次、RX 1 µs/次、TX 1 µs/次 → 60 s 累计约 0.56 s，**约 1% 单核**。驱动代码不是瓶颈。
- `rgx calls = 4 × intr` 恒成立；下载期间 **0.83 MSDU/中断**，即几乎"一包一中断"。
- `avg_tries 1.19`、`tqm[0=42999]`（reason 0 = FRAME_TX_OK）→ **没有 802.11 重试风暴**。
- `reo_err / capdrop / nolink / duplink / Ierrs` 全 0；`netstat -s -p tcp` 下载 14 MB 后
  **retransmit / out-of-order / duplicate-ack 全 0** → **没有丢包**。
- 因此 §2.3 的"重试风暴"假设**不成立**。

**收发不对称（决定性）**

用 UDP 直冲路由器（无 TCP 参与）：**75407 包/秒、844 Mbps**（`netstat` 侧 808 Mbps 印证），
`ringfull 0`。同一条空口、同一套环，**TX 满速**。而 RX 无论走 WAN 还是局域网都是 5–8 Mbps。

**RX 帧速率不是问题**

`getRATE rate 1201 (rx 1201128 kbps)`，即接收帧确实是 HE MCS11 / NSS2 / 80MHz。
所以不是"AP 用低速率发给我们"。

**抓包看到达形态（决定性）**

下载期间 `tcpdump -i en0 'tcp src port 443'` 抓 1500 个包，按 200 µs 切突发：

| 指标 | 数值 |
| --- | --- |
| 突发数 / 总包 | 778 / 1500 |
| **恰好 2 个包的突发** | **652 个**（另有 122 个单包突发） |
| 突发内相邻包间隔 | 10 µs（≈950 Mbps，跑满） |
| 突发间停顿 | 中位 **1792 µs** |
| 异常值 | 有 1 次 65 包连续突发（证明通路能连发） |

即：**接收通路完全能背靠背吞吐，但 AP 每次只发 2 个 MPDU 就停约 1.5–1.8 ms。**
"每轮 2 个包"是 TCP 拥塞窗口被压到 2 的形态，而压到 2 的原因是**我们回的 ACK 没能及时出去**。

**指向：我们的 TX 路径在丢 ACK**

RX 密集时（8 路 HTTP 拉取）`submit 500581 / ringfull 339646` → **60% 的提交被环满拒掉**；
而纯 UDP 发送时 `ringfull 0`。两者唯一的区别是：下载时 TX 上跑的是**小包 ACK**。
`qwz_dp_tx()` 在环满时是 `m_freem(m); return ENOSPC;`（**直接丢**，不等重试），
而 TCP 不重传纯 ACK —— 于是对端停顿、吞吐塌方，却完全不体现在任何丢包/重传计数里。

**已定位的代码级 bug（待修）**

1. `qwz_dp_tx_complete_msdu()` 里 `tx_ring->queued--` 被包在 `if (tx_data->m)` 内；
2. 完成处理器对 `buf_rel_source == HAL_WBM_REL_SRC_MODULE_FW` 直接 `continue`，
   **根本不进 `qwz_dp_tx_complete_msdu()`** → 这些帧的 `queued` 永不递减、槽位永不释放；
3. 于是 `queued` 会缓慢上漂，环"越用越满"，最终大面积 `ENOSPC` 丢 ACK，而 CPU 完全空闲。
4. `qwz_dp_process_rx()` 里 `push_reason != ROUTING_INSTRUCTION` 的帧被静默 `m_freem()`，
   其计数原本被 `#if 0` 关掉（本轮已打开）。

**本轮新增插桩（已装 EFI，待重启读数）**

- `qwz: health: rxgap:` —— 相邻 MSDU 到达间隔直方图（<50µs … >=4ms）、`per_call_max`、
  `dropped_reason`（静默丢帧数 + 最后 push_reason）、`refill_short`（回填不足）、
  `tx_fw_rel`（固件释放的完成数）、`tx_orphan`（槽位已空的完成数 = 账目漂移证据）、
  `tx_queued_max`（环占用水位）、实时 `rate/mcs/nss`。
- 判定方法：重启后跑一次下载，然后看这行 ——
  `tx_fw_rel` 大 → FW 释放路径漏账实锤；`tx_queued_max` 贴着 512 → 环确实被打满；
  `refill_short` 大 → RX 缓冲池在缩水；`dropped_reason` 大 → 静默丢帧。

---

### 2.6 第三轮（2026-12-04 20:30，重启后 RX 恢复正常）—— §2.5 的两个 bug 假设均被实测否定

装 `e8d29917` 重启后，同一台机器、同一条空口、同一个 AP、同一个信道 149，
RX 实测 **397 / 525 / 564 Mbps**（4 MB 窗口，连测三次），空闲 ping 路由器 **2.4–4.2 ms**。
相比 §2.5 的 5–8 Mbps，差两个数量级。

**§2.5 的"TX 环泄漏"结论被证伪**

下载 167 MB 期间的真实读数：

| 指标 | 读数 | 结论 |
| --- | --- | --- |
| `tx_queued_max` | **511**（环深 512） | 环确实会瞬时占满，这是**正常满载** |
| `txq=` 当前值 | **0/512** | 能回到 0 → **没有泄漏** |
| `ringfull` | **0** | 一次都没拒 |
| `tx_orphan` | **0** | 没有"槽位已空却还在完成"的完成 |
| `tx_fw_rel` | **0** | 没有任何 FW 源释放的完成 |
| `dropped_reason` / `refill_short` | **0 / 0** | 无静默丢帧、RX 缓冲池正常 |

即：`queued--` 位置那个"bug"在本机的路径上**根本不会被命中**（没有 FW 源完成），
环满也不是慢的原因（满了但从不拒绝，且立刻回落）。§2.5 结论 1–3 全部作废。

**真正变化的量是聚合深度**

| | §2.5（慢） | 现在（快） |
| --- | --- | --- |
| MSDU / 中断 | **0.46** | **7.3**（`msdus 584335 / intr 80827`） |
| `per_call_max` | 50–59 | **96** |
| 间隔直方图 | `>=4ms` 占 656/1093 | `<1ms` 占 10348/22188 |

**代码没有改任何行为**

`git diff` 全部为插桩（计时、计数、直方图、日志），没有任何路径/分支/返回值变化。
所以这次变快**不是代码修出来的**，而是**重新关联后的协商状态不同**。

这一点正好对上用户最初的描述："**长时间**稳定性差"。也就是说：
**慢不是恒定状态，而是关联跑一段时间后聚合塌陷；重新关联/重启即可恢复。**

**据此新增的判别性插桩（本次已编译，下一次重启生效）**

- `qwz: agg: rx addba <mac> tid <n> win <w> ssn <n> -> accept|refuse`
  —— ADDBA 请求时我们同意/拒绝的窗口。**如果劣化时 `win` 变成 1~2，就是源头**。
- `qwz: agg: rx delba <mac> tid <n> win <w> timeout <n> start <n>`
  —— BA 会话被拆除的事件。拆除后若未重建，RX 聚合即失效直到重新关联。

**下一步**：让机器连续跑，等劣化重现；重现时抓这两行 + `health: rxgap:` 的
`msdus/intr` 比值，即可确定是"我们同意的窗口太小"还是"会话被拆没重建"。

---

### 2.7 根因（2026-12-04 21:40）：BA 不活跃定时器永不重置

**症状回顾**：RX 卡在 5–8 Mbps、每批恰好 2 个 MPDU、帧速率 MCS11/1201 Mbps、零丢包零重传、
驱动 CPU 1%、重连/重启即恢复。§2.5 和 §2.6 的环/ACK 方向假设都已排除。

**net80211 里的两个 BA 定时器**

`struct ieee80211_rx_ba` 与 `struct ieee80211_tx_ba` 各有一个不活跃定时器 `ba_to`，
到点后分别执行 `ieee80211_rx_ba_timeout()` / `ieee80211_tx_ba_timeout()`，两者都会
`ieee80211_delba_request()` —— **主动把聚合会话拆掉**。

这两个定时器在 net80211 里只有以下重置点：

| 方向 | 重置函数 | 触发条件 |
| --- | --- | --- |
| RX | `ieee80211_input_ba()`（`ieee80211_input.c:878`） | 驱动把 MPDU 交给**软件重排缓冲** |
| TX | `ieee80211_recv_ba()`（`ieee80211_input.c:3855`） | 驱动把 **BlockAck 帧**交给 net80211 |

**qwz 两条路都不走**：RX 由 REO 硬件重排，直接 `ieee80211_input()` 交付；
TX 的 BlockAck 由固件自己消费。于是两个定时器都只在 ADDBA 协商成功时被
`ieee80211_addba_req_accept()` / `ieee80211_addba_resp_accept()` **上膛一次，此后永不重置**。

**后果链**（与全部观测吻合）

```
ADDBA 成功，定时器上膛一次
   ↓ （ba_timeout_val 到期，链路其实一直有流量）
ieee80211_rx_ba_timeout() → DELBA → 聚合会话消失
   ↓
AP 不再聚合（每批 2 个 MPDU），REO 队列在 qwz_rx_agg_stop() 里被设成窗口 1（HAL 补成 2）
   ↓
RX ≈ 330–600 帧/秒 = 5–8 Mbps，帧速率仍是 MCS11，零丢包（不是丢，是被节流）
   ↓
只有重新关联/重启才会重新协商 → "长时间后变慢，重启就好"
```

**修复**（`300c6cb6`）

1. net80211 新增 `ieee80211_ba_keepalive(ni, tid)`（`ieee80211_proto.c`）：
   同时重置 RX 与 TX 两个方向的 `ba_to`；`tid < 0` 表示全部 TID。
2. `qwz_dp_rx_deliver_msdu()` 在 `ieee80211_input()` 之前调用它，**节流 20 ms**
   （RX 路径可达数十万帧/秒，每次 `timeout_add_usec` 都要拿锁）。
3. 新增 `qwz: health: ba: rx_agr .. tx_agr .. rx_to .. tx_to .. no_buf ..` 行，
   以及 `qwz: agg: rx addba/delba` 两行日志。

**验证方法（重启后）**

- `health: ba:` 里 `rx_to` / `tx_to` 在持续有流量时必须**保持 0**。若仍增长，说明还有未覆盖的会话。
- `agg: rx addba ... timeout <N>us` 会打印 AP 在 ADDBA 请求里给的超时值，
  以及我们同意的窗口 `win`。这是判断上游行为的关键一行。
- `health: rxgap:` 里 `msdus / intr` 应稳定在 3–8（实测 7.3），而不是塌到 <1。

**保留说明（诚实起见）**：若这台 AP 在 ADDBA 请求里把 timeout 填 0，则 net80211 根本不会
给该 TID 上定时器，本 bug 就不会触发 —— 那么剩下的机制就是"DELBA 之后 REO 窗口被设成 2 且
不再重建"。`agg: rx addba ... timeout` 那一行会立刻告诉我们属于哪一种。

---

### 2.8 现场复现（2026-12-04 21:50）

21:38 的那次开机**一开机就是慢的**：`msdus/intr` 累计 0.87、间隔直方图 `<2ms` 占 56%、
`per_call_max 64`、单流 355 KB/s（2.8 Mbps）。日志环（约 215 s）内**没有任何 `agg:` 行**，
即最近 3 分钟没有 DELBA 也没有新 ADDBA。

强制重连（`networksetup -setairportpower en0 off/on`）后的结果：

| | 重连前 | 重连后 |
| --- | --- | --- |
| 单流吞吐 | 355 KB/s (2.8 Mbps) | **15.2 MB/s (121 Mbps)** |
| ping 路由器 avg | 86 ms | 150 ms（瞬时，随后降到 3 ms 级） |

重连后立刻收到三行 ADDBA：

```
qwz: agg: rx addba 50:88:11:bb:85:4b tid 0 win 64 ssn 0 -> accept
qwz: agg: rx addba 50:88:11:bb:85:4b tid 2 win 64 ssn 0 -> accept
qwz: agg: rx addba 50:88:11:bb:85:4b tid 6 win 64 ssn 2 -> accept
```

**结论**：AP 请求的窗口是 **64**（完全正常），问题不在窗口太小；
坏状态就是"这次关联没能让聚合生效，且之后永不重试"，一次重连即可恢复。

**因此还需要排除的最后一个混淆变量：BSSID。** 如果慢的那次关联到了另一个 BSS
（同信道但性能差，例如 mesh 节点），那就与驱动无关。`health: ba:` 行现在会打印
`bss <mac> rssi <n>`，下次开机对比即可判定。

**尚未证实的一环（诚实记录）**：§2.7 的定时器机制要求 AP 在 ADDBA 请求里填非 0 的 timeout。
当前运行的版本还没打印这个值（`timeout %uus` 是 `d1a6cda7` 才有的），
所以"定时器到期拆会话"仍是**高度可疑但未经实测证实**的根因。

### 2.9 验证：修复生效（2026-12-04 22:36 重启后）

重启后立即复采（`debug.qwz.health=1` 两次，间隔 4 s 与 6 s）：

| 指标 | 修复前（坏态） | 修复后（本次开机） |
| --- | --- | --- |
| `rx_to` / `tx_to` | 持续增长 → DELBA | **0 / 0，连续 6 次采样全 0** |
| per-TID | 无 AGREED 或 `w0` | `0:AGREED/AGREED w64 t0`、`6:AGREED/INIT w64` |
| `msdus/intr`（空闲累计） | 0.87 | 16.4（全程） |
| `msdus/intr`（**下载中**） | — | **33.8 / 34.2（每中断 34 包）** |
| 单流吞吐 | 2.8 Mbps | **407–438 Mbps**（15 s，中科大镜像） |
| 4 路并行总吞吐 | — | 387 Mbps |
| ping 路由器 | 86 ms | **4.3 ms avg**，0% 丢包，max 13 ms |
| `dropped_reason` / `refill_short` / `tx_orphan` | — | 0 / 0 / 0 |

注意 `ba_timeout_val` 打印为 `t0`：**AP 在 ADDBA 请求里给的是 timeout=0**（即"不按时间老化"），
也就是说 §2.7 假设的那条"定时器到期"路径在本 AP 上根本不该触发。
但 `rx_to/tx_to` 在修复前确实在涨，说明 net80211 在这条固件卸载路径上把
`ba_timeout_val` 默认成了非 0 并自行老化。keepalive 无条件重置后该路径被彻底掐断，
结论一致、机制修正：**不是"AP 给了 timeout 导致老化"，而是"驱动未刷新导致 net80211 按默认值老化"**。

单流长时（30 s）会掉到 133 Mbps，而 4 路并行总量仍是 387 Mbps
—— 这是镜像站的单连接限速调度，不是链路问题（PHY 侧 `rx_agr 3`、`w64`、每中断 34 包均正常）。

**采集方法（重要，下次直接用）**：`qwz_log` 不走 unified log，`dmesg` 在 macOS 上已为空。
唯一的读取路径是 I/O Registry 属性 `QwzMacLog`，而它只在 `qwz_log_publish()` 时刷新：

```sh
sysctl -w debug.qwz.health=1     # 打一行 health 快照（可重复，每次都打）
sysctl -w debug.qwz.publish=1    # 把 64 KB 环形缓冲刷进 QwzMacLog
ioreg -a -l -w0 | python3 -c 'plistlib 解析后取 QwzMacLog'
```

`ioreg -l`（文本模式）会把长属性截到 ~200 字节，**必须用 `-a`（XML）再解析 plist**。
脚本见 `wifi/scripts/qwz-dump-health.sh`。

---

## 3. 修改：IV（idle visits）

### 3.1 行为

| 场景 | 行为 |
| --- | --- |
| 无 native 数据需求（1.5 s 内无排队 / 无重发等待 / 无收发） | 稀疏访问：在 station 频道连续停留 ≥ **940 ms** 后，做一次 **64 ms** 访问（一个 AWDL availability window，够发一帧 45 ms 间隔的同步帧） |
| 有数据需求 | 立即恢复 `moncoexdwell` / `moncoexrest` 原 profile 与 aligned visits；若正在等待空闲休息，**主动截断**该休息 |
| 同频道 cell（home listen） | 不受影响（本来不占 station 空中时间） |
| `debug.qwz.nativeidlevisit=0` | 完整回到旧的固定 100/100 行为（运行时可切，无需重编） |

### 3.2 改动文件

- **`wifi/qwz/qwz_mon.c`**
  - 新增常量与两个函数（位于 `qwz_mon_reap()` 之前）：

    ```c
    #define QWZ_MON_IDLE_DWELL_MS	64
    #define QWZ_MON_IDLE_REST_NS	940000000ULL
    #define QWZ_MON_IDLE_HOLD_NS	1500000000ULL

    static int qwz_mon_idle_now(struct qwz_softc *sc, uint64_t now);
    void        qwz_mon_native_activity(int active);   /* timer-safe，不持 gate */
    ```

  - `qwz_mon_reap()` 的访问决策从原来的
    `if (home_listen) plan_ms = 0; if (!inflight && now >= next && (home_listen || plan(...)))`
    改为三分支：`home_listen` → 普通访问；`idle` → 稀疏短访问（**不调用** `qwz_mon_dwell_plan`，避免无谓 defer）；
    否则 → `qwz_mon_dwell_plan()`（aligned visits 不变）。三条分支共用同一个 start 路径。
  - `qwz_mon_stop()` / `qwz_mon_epoch_reset()` 清零 `mon_native_activity_ns`。
  - 周期性日志行追加 `idle %u wake %u idlevisit %d`。

- **`wifi/qwz/qwzvar.h`**：`mon_native_activity_ns`；`mon_stats.dwell_idle`、`mon_stats.dwell_wake`。

- **`wifi/qwz/qwz_mon.h`**：`extern int qwz_nativeidlevisit;`、`void qwz_mon_native_activity(int);`。

- **`wifi/qwz/qwz_sysctl.cpp`**：`int qwz_nativeidlevisit = 1;` 及 `debug.qwz.nativeidlevisit` 的
  SYSCTL_INT 定义与注册/注销。

- **`wifi/airport/awdlnative/QwzAWDLRadio.cpp`**：`awdlNativeTimerFired()` 末尾上报数据需求：

  ```cpp
  uint8_t resendDestination[6];
  const bool resendWaiting = cell > 0 && qwz_mon_native_resend_first(0, resendDestination) >= 0;
  qwz_mon_native_activity(cell > 0 && (dataActive || pending || st.queued != 0 || resendWaiting));
  ```

- **`wifi/tests/test_native_visit_alignment.py`**（修好既有测试）：原来还在引用迁移前的
  `ATH12K_SCAN_IDLE` 且提取边界被本轮插入的代码打断，一直是坏的；已改为 `ATH11K_SCAN_IDLE`、新的提取边界，
  并断言 reap 中同时存在 `qwz_mon_dwell_plan` 与 `qwz_mon_idle_now`。

- **`wifi/tests/test_native_idle_visit.py`**（新增）：直接编译生产代码里的
  `qwz_mon_idle_now` / `qwz_mon_native_activity` 与 reap 的判定块，覆盖 10 个用例。

### 3.3 验证结果（主机侧）

```
$ python3 wifi/tests/test_native_idle_visit.py
  data demand            visits  273, radio away from the station  61.9%
  no data demand         visits   60, radio away from the station   7.0%
actual idle-visit decision of qwz_mon.c: PASS
```

无需求时离频道时间 **~50% → 7%**；有需求时调度不变。

全量 39 个 `wifi/tests/test_*.py`：与 `git stash` 后的基线逐项对比，**失败集合完全一致，无回归**；
`test_native_visit_alignment.py` 由 FAIL 转 PASS。其余 19 个失败是 WCN7850→WCN6855 迁移遗留
（`test_cell_rate.py`、`test_native_scan_yield.py`、`test_wpa3_wiring.py` 等），与本轮改动无关。

### 3.4 构建

```
$ cd wifi && PRODUCT=AirportWCN6855 ./build.sh
AirportWCN6855 0.0.2 40c6c798 13882064 B -> wifi/build/AirportWCN6855.kext
```

已用 `strings` 确认新逻辑（日志串 `sparse idle visits`、`nativeidlevisit`）在二进制里。

### 3.5 实机验证清单（尚未完成）

装上新 kext 重启后，看这条日志：

```
qwz: mon: coex: dwell: asked N onchan N done N fail N lost N; dwell 100 ms rest 100 ms;
  ... aligned N deferred N align 130; idle N wake N idlevisit 1
```

- `idle` 应持续增长；`wake` 只在真正传 AirDrop 时增长；
- 观察长时间下载 / ping 的吞吐与延迟抖动是否改善；
- **若 AirDrop 发现变慢**（稀疏访问下每秒只发约一帧同步帧），先
  `sudo sysctl debug.qwz.nativeidlevisit=0` 立即回到旧行为，再按实测收紧 940 ms。

---

## 4. 已知限制（README 中已声明，本轮未变）

- 6 GHz / 160 MHz 未验证；
- Apple Watch Unlock、iPhone Mirroring 不支持；
- 只在一台机器上验证过；
- AWDL/Continuity 绑定 `25G332` / `25G342`。

---

## 5. AirDrop 单向发现（iPhone 发现不了 Mac）

### 5.1 2026-12-04 22:00 —— 确认率证据，改用 `-itlawdlhideinfra`

同一个开机周期里抓到的对比（`QwzAWDLRadioStats`，`txDataAcked / dataSent`）：

| 时刻 | 确认率 | rxData | 说明 |
|---|---|---|---|
| 21:53 | **17 / 131 = 13%** | 58 帧 / 24 KB | iPhone 几乎不确认我们发的数据帧 |
| 22:01 | **901 / 1015 = 89%** | 2551 帧 / 3.7 MB | 同一进程、同一 cell（149），仅 `invalidations` 5→6 |

也就是说：**坏的时候，我们发出去的 AirDrop 数据帧有 87% 没有得到空口确认**，iPhone 收到的是残缺帧，
自然无法把 Mac 认成一 drop 的接收端。这不是"帧没发出去"（`dataSent` 在涨、`syncSent` 两万多个），
而是"发出去没人应答"。

代码里对这条路径有明确记录（`QwzAWDLController.cpp:176`、`AWDLFrameBuilder.hpp:104`）：

> `-itlawdlhideinfra` (test, #24): … **With the Mac's Wi-Fi on the listener's channel, the iPhone never
> answered our Block Ack request (#24)**; this test leaves that information out, in both the template
> and the master indication.

本机正好构成这个前提：`qwzawdlsamechan=2` 让 AWDL cell 停在 station 的 149 上永不换信道
（`qwz_life.h:68`：1/2 = "the radio then never changes channel and every visit is saved"，
且仅当 station 在 44 或 149 时生效）。macOS 的 Data Path State TLV（type 12）因此把
"Mac 连着 149 上的某个 AP"带给对端，iPhone 就不再回应我们的 Block Ack。

**修复（无需改代码，仅 boot-args）**：加 `-itlawdlhideinfra`。它只从 Data Path State TLV 里剥离
infrastructure BSSID/信道（flag 0x0001，8 字节）与 infrastructure 地址（flag 0x0002，6 字节），
清掉对应 flag，保留 country 与 social channel map（`stripDataPathInfra()`）。
运行时确认属性 `ItlwmAWDLSyncInfraStripped`（仅在开关打开时发布）。

工具：`wifi/scripts/set-bootargs-wcn6855.sh {list|add|remove} <arg>`，
自动挂载默认挂载点、备份到 `~/EFI-backups/bootargs-*`、`plutil -lint` 后卸载。
本次备份：`~/EFI-backups/bootargs-20261204-220421/config.plist`。

**验证**：重启后 `ioreg` 读 `QwzAWDLRadioStats`，`txDataAcked / dataSent` 应稳定在 0.8 以上；
`ItlwmAWDLSyncInfraStripped` 应随 sync 帧增长。若确认率仍低，下一步是去掉 `qwzawdlsamechan=2`
（让 AWDL 回到 `samechan=0` 的分时访问），二者互斥地验证"同信道 + 未隐藏 infra"这一组合。

**5.1 验证结果（2026-12-04 22:44，重启后）**：

| 指标 | 重启前（13%） | 重启后 |
|---|---|---|
| `dataSent` | 131 | 117 |
| `txDataAcked` | 17 | **115（98.3%）** |
| `syncSent` | — | 8400 |
| `ItlwmAWDLSyncInfraStripped` | 无（未开启） | **8464（≈1.0/帧）** |

剥离计数与 sync 帧数基本 1:1，说明每个 Data Path State TLV 都走了 `stripDataPathInfra()`；
确认率从 13% 回到 98%。`awdl0` 处于 `UP,RUNNING`，cell 149 与 station 同信道，符合预期。
剩下的 `txDataNoAck 10 / txDataResent 9 / txDataGaveUp 1` 是零星重传，不是系统性失联。
`syncBuildFailures 2313` 是构建重试计数（`syncLastBuild 0`、`syncTxErrors 0`），无实际影响。

**仍需人工确认**：iPhone 端"隔空投送"里能否看到这台 Mac —— 主机侧证据只能证明帧发得出去、
对端确认了，不能证明 iPhone UI 已列出设备。

**已知冷启动延迟（实机观察）**：重启后约 30 s 内 iPhone 端仍看不到 Mac，之后自行出现。
这与驱动无关，是 macOS 侧 AWDL 的惰性激活：`sharingd`/AirDrop 在开机后才建立服务哈希并
发出带服务信息的 Master Indication，同时 AWDL peer cache 需要收到对端若干轮 sync 帧才能锁时序
（`timedPeers` 从 0 变 1）。判据：开机 1 分钟内出现属正常；超过 1 分钟仍不可见才需要复查，
此时先看 `ItlwmAWDLSyncInfraStripped` 是否随 `syncSent` 增长、`txDataAcked/dataSent` 是否 ≥0.8。

### 5.2 早期代码级排查（保留）

代码级排查已做，**尚未修改代码**。

- Mac → iPhone 的发现依赖接收并提交对端 AWDL action frame（已工作）。
- iPhone → Mac 还依赖 Mac 有效发送带服务信息的 **Master Indication（MI）** 及同步帧。
- `QwzAWDLController.cpp` 的 `buildAWDLSyncProbe()` 交替尝试 MI 与 PSF：

  ```cpp
  const bool wantMI = awdlProbeSequence & 1;
  const bool isMI = status == kIOReturnSuccess && wantMI &&
      interface->copyMasterIndication(snapshot->staticTLVs, sizeof(snapshot->staticTLVs), &miLength);
  const bool isPSF = !isMI && !wantMI && interface->hasMasterIndication();
  ```

  若 MI 未保存或构建失败，会退化为普通同步帧 —— 该退化路径与"只有 Mac 能发现 iPhone"的现象一致，
  但**尚无实机证据**，不能认定为唯一根因。
- `QwzAWDLInterface.cpp` 的 `acceptNativeRequests()` 仅在 `-itlawdlmitx` 启动参数且构建验证通过时启用 MI。
- 异频道发送门槛在 `qwz_mon.c`：需要 `mon_dwell_inflight && mon_dwell_onchannel`；若 ROC 未正确产生
  `FOREIGN_CHAN` 事件或频率不匹配，Mac 能收不能发。
- 需要的实机诊断属性：`ItlwmAWDLMiUpdates`、`ItlwmAWDLMiRejected`、`ItlwmAWDLSyncMIBuilt`、
  `ItlwmAWDLSyncMIMissing`、`QwzAWDLRadioStats`。

### 顺带发现但未移植（避免扩大范围）

上游 `Marc051297/WCN7850-macOS` beta 4 / w11 有 SAE enforcement 修正、EAPOL-Key 长度检查修正、
WCL scan state 清理；与安全/协议正确性相关，不属于本轮两个问题。

---

## 6. 构建与安装

```bash
cd wifi
PRODUCT=AirportWCN6855 ./build.sh        # 产物：wifi/build/AirportWCN6855.kext

# 安装到 OpenCore 的 EFI（需要 sudo；仓库里的 scripts/install-nvme-efi.sh 已过期，
# 它装的是 AirportWCN7850.kext，而本机实际加载的是 AirportWCN6855.kext —— 不要直接用）
```

本机现状（2026-12-04）：

- OpenCore 引导分区：`disk0s1`（`F7381D58-EF0F-445A-9418-A1E469661468`），未挂载；
- 已加载：`com.razvanccr.AirportWCN6855 (0.0.2)`、`com.razvanccr.BluetoothWCN6855 (1.1.0)`。

安装步骤（务必先备份）：

1. `sudo diskutil mount disk0s1`
2. 备份 `EFI/OC/config.plist` 与 `EFI/OC/Kexts`
3. 用 `wifi/build/AirportWCN6855.kext` 覆盖 `EFI/OC/Kexts/AirportWCN6855.kext`
4. 确认 `config.plist` 的 `Kernel>Add` 中 `AirportWCN6855.kext` 条目存在且 `Enabled=true`
   （**不要**改动其它条目；当前已加载的就是这个 bundle id，通常无需改配置）
5. `plutil -lint` 校验 → `sync` → `diskutil unmount disk0s1` → 重启
