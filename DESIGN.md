# anasche C++ 重构设计文档

## 一、架构对比

### 原版架构
```
内核 eBPF 程序
    │ ring buffer
    ▼
anasche（C 用户态）  ──stdout CSV──▶  dash.py（Python TUI）
```

原版依赖一条 shell 管道，Python 进程持续消费 stdin 并渲染 TUI，整个监控链路跨越两个进程。

### 新版架构
```
内核 eBPF 程序
    │ ring buffer
    ▼
┌────────────────────────────────┐
│         anasche（C++）         │
│                                │
│  主线程（生产者）               │
│  ring_buffer__poll()           │
│    │ atomic/mutex 更新共享数据  │
│    ▼                           │
│  渲染线程（消费者）             │
│  ncurses TUI  100ms/帧         │
│    │                           │
│    ▼ 同时写入                   │
│  CSV 文件（主线程直接写）       │
└────────────────────────────────┘
```

整个程序是单一二进制，运行只需 `sudo ./anasche`，无需管道和 Python。

---

## 二、生产者-消费者模型

程序的数据流天然符合生产者-消费者模型：

| 角色 | 线程 | 职责 |
|------|------|------|
| 生产者 | 主线程 | 调用 `ring_buffer__poll()` 从内核收取 `event`，更新共享统计数据，写 CSV |
| 消费者 | 渲染线程 | 每 100ms 读取共享统计数据，用 ncurses 刷新 TUI |

两个线程之间通过两类共享数据通信：

```
┌──────────────────────────────────────────┐
│           共享数据结构                    │
│                                          │
│  g_buckets[10]  ← std::atomic<uint64_t> │  直方图计数，无锁
│  g_total        ← std::atomic<uint64_t> │  总事件数，无锁
│                                          │
│  g_recent       ← std::deque<Event>     │  最近15条记录
│  g_recent_mtx   ← std::mutex            │  保护 g_recent
└──────────────────────────────────────────┘
```

---

## 三、并发设计细节

### 为什么直方图用 atomic 而不是 mutex

直方图更新发生在每个 BPF 事件到来时（高频），渲染读取发生在 100ms 一次（低频）。
`std::atomic` 的 `fetch_add` 在 x86 上编译为单条 `LOCK XADD` 指令，没有系统调用开销，而 `mutex` 需要在竞争时陷入内核，代价高得多。
对于计数器类数据，允许渲染线程读到"瞬间快照"不一致（比如某一帧漏了 1 个 event）是完全可接受的。

```cpp
// 生产者（主线程）：一条原子指令，不阻塞
g_buckets[categorize(delay_us)].fetch_add(1, std::memory_order_relaxed);

// 消费者（渲染线程）：读出当前值，即使不是原子一致的全量快照也无妨
counts[i] = g_buckets[i].load();
```

### 为什么 recent_events 用 mutex

`g_recent` 是 `std::deque`，每次 `push_back` + `pop_front` 涉及指针修改，多线程并发读写 STL 容器会导致数据结构损坏（UB）。
渲染线程访问它的频率（10Hz）和主线程写入频率（取决于调度事件）都不高，mutex 锁争用概率极低，加锁是合理的选择。

渲染时用"快照"方式持锁复制后立刻释放，避免在持锁状态下执行 ncurses 绘制（绘制耗时不可控）：

```cpp
std::vector<RecentEvent> snap;
{
    std::lock_guard<std::mutex> lk(g_recent_mtx);
    snap = {g_recent.rbegin(), g_recent.rend()};  // 复制，立刻解锁
}
// 在锁外用 snap 渲染，不阻塞生产者
```

### CSV 写入为什么不需要锁

`g_csv` 的写入（`<<`）只发生在主线程的 `handle_event` 回调里，`ring_buffer__poll()` 是单线程顺序执行的，不存在并发写入，无需加锁。

`flush()` 从 `handle_event` 移出，改在渲染线程每 100ms 执行一次。原因：在每个事件回调中 `flush()` 会触发系统调用，阻塞主线程，导致内核 ring buffer 溢出丢事件；将 flush 移到低频的渲染线程可以彻底消除这个瓶颈。

---

## 四、事件时间戳校准

### 问题根源

`bpf_ktime_get_ns()` 使用的是 `CLOCK_MONOTONIC`（系统启动后的单调纳秒数），与现实的 Unix 时间戳（`CLOCK_REALTIME`）没有直接关系，不能直接用于 CSV 记录。

### 解决方案

程序启动时**同时**读取两个时钟，计算固定偏移量：

```cpp
struct timespec ts_mono, ts_real;
clock_gettime(CLOCK_MONOTONIC, &ts_mono);
clock_gettime(CLOCK_REALTIME,  &ts_real);
g_ktime_offset_ns = (ts_real 转 ns) - (ts_mono 转 ns);
```

此后每个事件：

```
wall_ns = e->ts_ns + g_ktime_offset_ns   // 精确的挂钟纳秒时间戳
CSV 输出：wall_ns / 1000                  // 微秒精度的 Unix 时间戳
```

相比原版 `time(nullptr)` 只有秒级精度，新版 CSV 的 `timestamp_us` 列精度到微秒，可以区分同一秒内多个事件的先后顺序。`struct event` 因此新增 `ts_ns` 字段，内核侧直接复用已计算好的 `now_pro_time`，不额外调用 `bpf_ktime_get_ns()`。



ncurses 是一个终端控制库，核心思路是**双缓冲**：所有绘制操作先写到内存缓冲，调用 `refresh()` 时再差量刷新到屏幕，避免闪烁。

### 初始化与清理

```cpp
initscr();           // 接管终端，初始化内部数据结构
start_color();       // 开启颜色支持
use_default_colors();// 允许 -1 作为背景色（保留终端原有背景）
noecho();            // 按键不回显到屏幕
cbreak();            // 关闭行缓冲，输入立即可用
curs_set(0);         // 隐藏光标

// ... 程序运行 ...

endwin();            // 还原终端所有设置（必须调用）
```

### 坐标系统

ncurses 坐标是 **(行, 列)**，左上角为 `(0, 0)`，与数学坐标系 y 轴方向相反：

```
(0,0) ──列──▶
  │
 行
  ▼
```

`getmaxyx(stdscr, rows, cols)` 获取终端当前尺寸，`mvprintw(y, x, fmt, ...)` 在 `(y,x)` 处打印。

### 颜色系统

颜色以"颜色对"为单位定义，每对指定前景色和背景色：

```cpp
init_pair(1, COLOR_GREEN,  -1);   // 1 号对：绿字，默认背景
init_pair(2, COLOR_YELLOW, -1);   // 2 号对：黄字
init_pair(3, COLOR_RED,    -1);   // 3 号对：红字
init_pair(4, COLOR_WHITE,  COLOR_BLUE);  // 4 号对：白字蓝底

// 使用时用属性开关包裹：
attron(COLOR_PAIR(1) | A_BOLD);
mvprintw(y, x, "some text");
attroff(COLOR_PAIR(1) | A_BOLD);
```

### 伪图形字符

ncurses 提供一组与终端无关的线段/方块字符常量（`ACS_*`），在不同终端下自动映射到正确字形：

| 常量 | 含义 |
|------|------|
| `ACS_HLINE` | 水平线 `─` |
| `ACS_VLINE` | 垂直线 `│` |

> `ACS_BLOCK` 在多数终端实际渲染为 `#` 而非实心方块，因此直方图柱子改为直接输出 UTF-8 字符 `█`（U+2588），需链接 `libncursesw`（宽字符版）并在 `initscr()` 前调用 `setlocale(LC_ALL, "")` 激活 UTF-8 模式。

---

## 五、与原版的主要改动

| 方面 | 原版（C） | 新版（C++） |
|------|-----------|-------------|
| 运行方式 | `sudo ./anasche \| python3 dash.py` | `sudo ./anasche` |
| 可视化 | Python rich TUI（独立进程） | ncurses TUI（内嵌渲染线程） |
| 并发 | 无（单线程 + 管道） | 主线程（BPF poll）+ 渲染线程 |
| 共享状态 | 无 | `atomic` 直方图 + `mutex` 事件队列 |
| CSV 时间戳 | `time()` 秒级精度 | `bpf_ktime_get_ns` + 偏移校准，微秒精度 |
| CSV 格式 | `timestamp,pid,comm,delay_us` | `timestamp_us,pid,comm,delay_us` |
| CSV flush | 每个事件阻塞 flush | 渲染线程每 100ms flush |
| 资源管理 | `goto cleanup` 手动释放 | `unique_ptr` RAII 自动释放 |
| 目标进程名 | `char[16]` 手动边界管理 | `std::string` |
| 信号标志 | `volatile bool` | `std::atomic<bool>` |
| eBPF 内核程序 | C（不变） | C（eBPF 只支持 C） |

---

## 六、构建与运行

```bash
# 编译（需要 clang、bpftool、libbpf-dev、libncursesw-dev）
# libncursesw-dev 是宽字符版，支持 UTF-8，普通 libncurses 会导致中文乱码
make

# 运行（需要 root 权限加载 eBPF 程序）
sudo ./anasche              # 监控所有进程
sudo ./anasche -p 1234      # 只监控 PID 1234
sudo ./anasche -n nginx     # 只监控进程名 nginx
sudo ./anasche -d 30        # 运行 30 秒后自动退出

# Ctrl+C 退出，数据自动保存到当前目录的 CSV 文件（timestamp_us 列为微秒级 Unix 时间戳）
```
