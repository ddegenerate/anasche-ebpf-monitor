# anasche: eBPF-based Process Scheduling Latency Monitor（C++ 版）

`anasche` 是基于 libbpf (CO-RE) 的进程调度延迟（排队时间）监控与分析工具。

C++ 重构版将原版的 C 用户态程序 + Python 可视化管道合并为**单一二进制**，内嵌 ncurses TUI 渲染线程，无需 Python 环境，直接 `sudo ./anasche` 即可运行。

适用于：

- 多核调度算法的性能评估
- 高并发场景下的延迟抖动分析
- 自定义调度策略的底层数据采集
- 特定进程的调度性能诊断

**核心特性：**

- 基于 Raw Tracepoint 的低开销监控
- 支持按 PID 或进程名过滤（内核态过滤，零开销）
- 内嵌 ncurses 实时 TUI + CSV 数据导出（微秒精度时间戳）
- CO-RE 技术支持跨内核版本运行
- 单一二进制，无 Python 依赖

---

## 与 C/Python 版的架构对比

![架构演进对比图](images/arch_evolution.png)

| 方面 | C/Python 版 | C++ 版 |
|------|-------------|--------|
| 运行方式 | `sudo ./anasche \| python3 dash.py` | `sudo ./anasche` |
| 可视化 | Python rich TUI（独立进程） | ncurses TUI（内嵌渲染线程） |
| 并发 | 无（单线程 + 管道） | 主线程（BPF poll）+ 渲染线程 |
| CSV 时间戳精度 | 秒级（`time()`） | 微秒级（`bpf_ktime_get_ns` + 偏移校准） |
| CSV 列名 | `timestamp` | `timestamp_us` |
| 资源管理 | `goto cleanup` 手动释放 | `unique_ptr` RAII 自动释放 |
| Python 依赖 | 需要 `rich` 库 | 无 |

---

## 调度延迟测量原理

**调度延迟（Scheduling Latency）**：进程从具备运行条件（进入就绪队列）到真正被 CPU 调度执行之间的等待时间。

### 进程状态机与探针挂载点

```
             sched_wakeup /                    sched_switch
             sched_wakeup_new                  (next == 本进程)
             (或 prev 被抢占)                   记录时间戳 T2
             记录时间戳 T1
                  │                                  │
                  ▼                                  ▼
   Sleeping ──────●──────────────────────────────────●──────▶ Running
   (阻塞/睡眠)    入队就绪队列                      CPU 调度执行
                  │◄──────── 调度延迟 Δt = T2 - T1 ──────────►│
```

### 时间轴示意

```
                  T1                              T2
                  │                               │
时间 ─────────────●───────────────────────────────●──────────▶
                  │                               │
               入队就绪队列                    CPU 调度执行
          ┌────────────────┐             ┌────────────────────┐
          │ sched_wakeup   │             │    sched_switch    │
          │ sched_wakeup_new             │  (next == 本进程)  │
          │ (prev 被抢占)  │             └────────────────────┘
          └────────────────┘
                  │◄──────────── Δt (调度延迟) ──────────────►│
```

### 三种入队场景

| 场景 | 触发探针 | 说明 |
|------|----------|------|
| 主动唤醒 | `raw_tp/sched_wakeup` | 进程从睡眠/阻塞被唤醒 |
| 新进程创建 | `raw_tp/sched_wakeup_new` | fork/exec 后新进程就绪 |
| 被高优先级进程抢占 | `raw_tp/sched_switch`（prev.state == TASK_RUNNING） | 被抢占的进程重新入队 |

eBPF 程序在 T1 时刻将 `{PID → T1}` 写入 BPF Hash Map；在 T2 时刻（`sched_switch` 触发）查找对应 PID 的 T1，计算 `Δt = T2 - T1`，通过 Ring Buffer 上报用户态。

---

## 环境要求

- **内核版本**：Linux 5.8+（推荐 5.14+ 以获得更好的 CO-RE 支持）
- **libbpf**：需要安装 libbpf 开发库（参考 <https://github.com/libbpf/libbpf>）
- **编译工具**：gcc, make, clang, llvm, bpftool
- **ncurses**：libncursesw-dev（宽字符版，支持 UTF-8）

  ```bash
  # Ubuntu/Debian
  sudo apt install libncursesw5-dev libbpf-dev clang llvm
  ```

- **权限**：需要 root 权限运行（加载 eBPF 程序需要 CAP_BPF 或 CAP_SYS_ADMIN）

---

## 快速开始

### 1. 编译

```bash
make
```

编译过程会：

- 使用 `clang` 编译 eBPF 内核态代码（`anasche.bpf.c` → `anasche.bpf.o`）
- 使用 `bpftool` 生成 skeleton 头文件（`anasche.skel.h`）
- 使用 `g++` 编译用户态程序（`anasche.cpp` → `anasche`）

### 2. 运行

```bash
sudo ./anasche
```

程序启动后直接进入 ncurses TUI 界面，按 `Ctrl+C` 退出，数据自动保存到 CSV 文件。

### 3. 带参数运行示例

```bash
# 只追踪指定进程，运行 60 秒
sudo ./anasche -n nginx -d 60

# 只追踪 PID 为 1234 的进程
sudo ./anasche -p 1234

# 运行 30 秒后自动退出
sudo ./anasche -d 30

# 开启 libbpf 详细日志
sudo ./anasche -v
```

---

## 命令行参数

| 参数 | 说明 |
|------|------|
| `-h, --help` | 显示帮助信息 |
| `-p, --pid <pid>` | 只追踪指定 PID 的进程（内核态过滤） |
| `-n, --name <name>` | 只追踪指定名称的进程（最多 15 字符，内核态过滤） |
| `-d, --duration <seconds>` | 设置程序运行时间（秒），超时后自动退出 |
| `-v, --verbose` | 显示详细的 libbpf 调试日志 |

---

## TUI 界面说明

- **左侧**：调度延迟分布直方图（10 个区间，< 5 µs 到 > 5 ms），显示绝对计数和百分比
- **右侧**：最近 15 条调度事件实时日志（时间、PID、进程名、延迟）
- 刷新频率：100ms/帧（渲染线程独立运行，不影响 BPF 数据采集）

---

## 运行结果

![运行结果截图](images/screenshot.png)

---

## 输出格式

CSV 文件自动保存到当前目录（`anasche_data_YYYYMMDD_HHMMSS.csv`），格式：

```csv
timestamp_us,pid,comm,delay_us
1734567890123456,1234,myproc,125
```

- `timestamp_us`：微秒级 Unix 时间戳（由 `bpf_ktime_get_ns` + 启动时偏移量校准得出）
- `pid`：进程 ID
- `comm`：进程名称（最多 15 字符）
- `delay_us`：调度队列等待时间（微秒）

---

## 项目结构

```text
anasche-ebpf-monitor/
├── anasche.bpf.c       # eBPF 内核态代码（探针逻辑，与原版相同）
├── anasche.cpp         # 用户态 C++ 程序（TUI 渲染线程 + BPF poll）
├── anasche.h           # 内核态与用户态共享的数据结构定义
├── anasche.skel.h      # bpftool 生成的 BPF skeleton
├── vmlinux.h           # 内核数据结构定义（bpftool 生成）
├── Makefile            # 编译脚本
└── README.md           # 项目文档
```

---

## 并发设计简介

程序使用生产者-消费者模型：

- **主线程（生产者）**：调用 `ring_buffer__poll()` 收取 BPF 事件，用 `std::atomic` 更新直方图计数，用 `std::mutex` 保护最近事件队列，直接写 CSV
- **渲染线程（消费者）**：每 100ms 读取共享数据，刷新 ncurses TUI，执行 CSV `flush()`

直方图用 `std::atomic<uint64_t>` 实现无锁更新；事件队列用 `std::mutex` + 快照方式保护，渲染时复制后立即解锁，不在持锁状态下执行 ncurses 绘制。

---

## 常见问题

**Q: 为什么需要 root 权限？**

A: 加载 eBPF 程序需要 `CAP_BPF` 或 `CAP_SYS_ADMIN` 权限。

**Q: 支持哪些内核版本？**

A: 理论上支持 Linux 5.8+，推荐 5.14+。工具会自动适配不同内核版本的 `task_struct` 结构体差异。

**Q: 和 C/Python 版相比，CSV 格式有什么变化？**

A: 时间戳列从 `timestamp`（秒级）改为 `timestamp_us`（微秒级），可以区分同一秒内多个事件的先后顺序。

**Q: 如何减少性能开销？**

A: 使用 `-p` 或 `-n` 参数进行内核态过滤，只追踪关心的进程。

---

## 许可证

Dual BSD/GPL

---

## 联系方式

- 邮箱：<ZY2502205@buaa.edu.cn>
