#include <iostream>
#include <fstream>
#include <memory>
#include <string>
#include <atomic>
#include <thread>
#include <mutex>
#include <deque>
#include <clocale>
#include <array>
#include <vector>
#include <algorithm>
#include <chrono>
#include <ctime>
#include <cstring>
#include <csignal>
#include <argp.h>
#include <sys/resource.h>
#include <ncursesw/ncurses.h>    // wide-char 版本，支持 UTF-8 多字节字符
extern "C" {
#include <bpf/libbpf.h>
#include "anasche.skel.h"
}
#include "anasche.h"

// ─── 延迟分桶表 ───────────────────────────────────────────────────────────────
constexpr int NBUCKETS = 10;
constexpr const char *BUCKET_NAMES[NBUCKETS] = {
    "< 5 us", "5-10 us", "10-30 us", "30-50 us", "50-100 us",
    "100-300 us", "300-500 us", "500us-1ms", "1-5 ms", "> 5 ms"
};
static int categorize(uint64_t us) {
    if (us < 5)    return 0;
    if (us < 10)   return 1;
    if (us < 30)   return 2;
    if (us < 50)   return 3;
    if (us < 100)  return 4;
    if (us < 300)  return 5;
    if (us < 500)  return 6;
    if (us < 1000) return 7;
    if (us < 5000) return 8;
    return 9;
}

// ─── 生产者-消费者共享状态 ────────────────────────────────────────────────────
// 直方图用 atomic，fetch_add 无锁，poll 线程几乎零开销
static std::array<std::atomic<uint64_t>, NBUCKETS> g_buckets{};
static std::atomic<uint64_t> g_total{0};

struct RecentEvent { uint64_t wall_ns; uint32_t pid; char comm[16]; uint64_t delay_us; };
static std::deque<RecentEvent> g_recent;   // maxlen=15，访问频率低，用 mutex 保护
static std::mutex g_recent_mtx;

static std::string g_csv_filename;
static std::ofstream g_csv;
// 启动时计算一次：内核 CLOCK_MONOTONIC 与 CLOCK_REALTIME 的差值 (ns)
static int64_t g_ktime_offset_ns = 0;

// ─── 命令行参数 ───────────────────────────────────────────────────────────────
static struct {
    bool verbose = false;
    int  target_pid = 0;
    std::string target_comm;
    int  duration = 0;
} env;

const char *argp_program_version     = "anasche 2.0";
const char *argp_program_bug_address = "<ZY2502205@buaa.edu.cn>";
const char  argp_program_doc[]       =
    "进程调度性能检测工具\n\n"
    "追踪每个进程或指定进程的队列等待时间，内嵌 TUI 可视化，同时导出 CSV\n"
    "用法: sudo ./anasche [-d <秒>] [-v] [-p <pid>] [-n <进程名>]\n";

static const argp_option opts[] = {
    {"verbose",  'v', nullptr,        0, "详细日志（输出到 stderr）"},
    {"pid",      'p', "process_id",   0, "追踪特定进程 id"},
    {"name",     'n', "command_name", 0, "追踪特定进程名"},
    {"duration", 'd', "dura_time",    0, "运行指定秒数后自动退出"},
    {},
};
static error_t parse_arg(int key, char *arg, argp_state *state) {
    switch (key) {
    case 'p': env.target_pid  = std::stoi(arg); break;
    case 'n': env.target_comm = arg;             break;
    case 'd': env.duration    = std::stoi(arg);  break;
    case 'v': env.verbose     = true;            break;
    case ARGP_KEY_ARG: argp_usage(state);        break;
    default:  return ARGP_ERR_UNKNOWN;
    }
    return 0;
}
static const argp argp_cfg = {opts, parse_arg, nullptr, argp_program_doc};

static int libbpf_print_fn(libbpf_print_level level, const char *fmt, va_list args) {
    if (level == LIBBPF_DEBUG && !env.verbose) return 0;
    return vfprintf(stderr, fmt, args);
}

// ─── 信号处理 ─────────────────────────────────────────────────────────────────
static std::atomic<bool> exiting{false};
static void sig_handler(int) { exiting = true; }

// ─── ncurses TUI 渲染（仅由渲染线程调用）────────────────────────────────────
// ncurses 颜色对 ID 约定：1=绿 2=黄 3=红 4=白字蓝底（标题）
static void render_tui() {
    int rows, cols;
    getmaxyx(stdscr, rows, cols);  // 获取当前终端尺寸，存入 rows/cols
    erase();                       // 清除上一帧（不立即刷屏，等 refresh()）

    // 标题栏：用 COLOR_PAIR(4) 填满整行背景，mvhline 画水平空格
    attron(COLOR_PAIR(4) | A_BOLD);
    mvhline(0, 0, ' ', cols);
    mvprintw(0, 2, "正在记录至: %s  |  总数: %llu",
             g_csv_filename.c_str(), (unsigned long long)g_total.load());
    attroff(COLOR_PAIR(4) | A_BOLD);

    // 水平分割线，ACS_HLINE 是 ncurses 内置的线段字符（适配各终端）
    mvhline(1, 0, ACS_HLINE, cols);

    int mid = cols / 2;

    // ── 左半：直方图 ──────────────────────────────────────────────────────
    mvprintw(2, 2, "调度延迟分布");

    uint64_t counts[NBUCKETS];
    uint64_t max_val = 1;
    for (int i = 0; i < NBUCKETS; i++) {
        counts[i] = g_buckets[i].load();
        // 排除长尾桶 (">5ms") 防止它压扁其他柱
        if (i < NBUCKETS - 1) max_val = std::max(max_val, counts[i]);
    }
    uint64_t total   = g_total.load();
    int      bar_max = mid - 33;  // 14(标签起点)+bar+1(间距)+17(百分比文本) < mid

    for (int i = 0; i < NBUCKETS; i++) {
        int y       = 3 + i;
        int bar_len = bar_max > 0
                    ? (int)((double)counts[i] / max_val * bar_max)
                    : 0;
        // 绿色(<50us) 黄色(50us-1ms) 红色(>1ms)
        int pair = (i < 4) ? 1 : (i < 8) ? 2 : 3;

        mvprintw(y, 2, "%-12s", BUCKET_NAMES[i]);
        attron(COLOR_PAIR(pair));
        // ACS_BLOCK 在多数终端实际渲染为 '#'，直接用 UTF-8 方块字符
        for (int j = 0; j < bar_len; j++) mvaddstr(y, 14 + j, "█");
        attroff(COLOR_PAIR(pair));

        double pct = total > 0 ? (double)counts[i] / total * 100.0 : 0.0;
        mvprintw(y, 14 + bar_max + 1, "%5llu (%.1f%%)", (unsigned long long)counts[i], pct);
    }

    // 垂直分割线
    for (int y = 1; y < rows; y++) mvaddch(y, mid, ACS_VLINE);

    // ── 右半：实时日志 ────────────────────────────────────────────────────
    mvprintw(2, mid + 2, "实时日志");
    attron(A_BOLD);
    mvprintw(3, mid + 2, "%-10s %-7s %-15s %s", "时间", "PID", "进程名", "延迟(us)");
    attroff(A_BOLD);
    mvhline(4, mid + 2, ACS_HLINE, cols - mid - 2);

    // 快照：持锁复制后立刻释放，减少锁持有时间
    std::vector<RecentEvent> snap;
    {
        std::lock_guard<std::mutex> lk(g_recent_mtx);
        snap = {g_recent.rbegin(), g_recent.rend()};
    }

    int log_row = 5;
    for (const auto &ev : snap) {
        if (log_row >= rows) break;
        char tbuf[12];
        struct tm tm_info;
        time_t ts = (time_t)(ev.wall_ns / 1000000000ULL);
        localtime_r(&ts, &tm_info);
        strftime(tbuf, sizeof(tbuf), "%H:%M:%S", &tm_info);

        int pair = (ev.delay_us > 5000) ? 3 : (ev.delay_us > 1000) ? 2 : 1;
        mvprintw(log_row, mid + 2, "%-10s %-7u %-15s ", tbuf, ev.pid, ev.comm);
        attron(COLOR_PAIR(pair) | A_BOLD);
        printw("%llu", (unsigned long long)ev.delay_us);
        attroff(COLOR_PAIR(pair) | A_BOLD);
        log_row++;
    }

    refresh();  // 将内存缓冲一次性刷到屏幕（ncurses 的双缓冲机制）
}

// 渲染线程：每 100ms 刷新一次，顺带 flush CSV（避免在高频回调中做阻塞 I/O）
static void render_loop() {
    while (!exiting) {
        render_tui();
        g_csv.flush();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    render_tui();
    g_csv.flush();
}

// ─── ring buffer 回调（生产者，在主线程中调用）───────────────────────────────
static int handle_event(void *, void *data, size_t) {
    auto    *e        = static_cast<const event *>(data);
    uint64_t delay_us = e->que_time / 1000;

    g_buckets[categorize(delay_us)].fetch_add(1, std::memory_order_relaxed);
    g_total.fetch_add(1, std::memory_order_relaxed);

    // 用内核时间戳 + 启动偏移量换算为挂钟时间，精度到 ns，避免用户态 time() 的秒级截断
    int64_t wall_ns = (int64_t)e->ts_ns + g_ktime_offset_ns;
    {
        std::lock_guard<std::mutex> lk(g_recent_mtx);
        RecentEvent ev{};
        ev.wall_ns = (uint64_t)wall_ns; ev.pid = e->pid; ev.delay_us = delay_us;
        std::memcpy(ev.comm, e->comm, 16);
        g_recent.push_back(ev);
        if (g_recent.size() > 15) g_recent.pop_front();
    }

    // CSV 写入只在主线程，无竞争，不需要加锁；flush 交给渲染线程每 100ms 做一次
    g_csv << (wall_ns / 1000) << ',' << e->pid << ',' << e->comm << ',' << delay_us << '\n';
    return 0;
}

// ─── main ─────────────────────────────────────────────────────────────────────
int main(int argc, char **argv) {
    if (int err = argp_parse(&argp_cfg, argc, argv, 0, nullptr, nullptr))
        return err;

    // 生成带时间戳的 CSV 文件名
    {
        char buf[64];
        time_t t = std::time(nullptr);
        struct tm tm_info;
        localtime_r(&t, &tm_info);
        strftime(buf, sizeof(buf), "anasche_data_%Y%m%d_%H%M%S.csv", &tm_info);
        g_csv_filename = buf;
    }
    g_csv.open(g_csv_filename);
    if (!g_csv) {
        std::cerr << "无法创建 CSV 文件: " << g_csv_filename << '\n';
        return 1;
    }
    g_csv << "timestamp_us,pid,comm,delay_us\n";

    // 计算内核 CLOCK_MONOTONIC 与 CLOCK_REALTIME 的差值，后续用于换算事件时间戳
    {
        struct timespec ts_mono, ts_real;
        clock_gettime(CLOCK_MONOTONIC, &ts_mono);
        clock_gettime(CLOCK_REALTIME,  &ts_real);
        g_ktime_offset_ns = ((int64_t)ts_real.tv_sec  * 1000000000LL + ts_real.tv_nsec)
                          - ((int64_t)ts_mono.tv_sec  * 1000000000LL + ts_mono.tv_nsec);
    }

    libbpf_set_print(libbpf_print_fn);

    // 早期内核需解锁 RLIMIT_MEMLOCK 才能 mmap BPF map；5.11+ 已不需要但保留兼容
    const rlimit rlim{RLIM_INFINITY, RLIM_INFINITY};
    setrlimit(RLIMIT_MEMLOCK, &rlim);

    signal(SIGINT,  sig_handler);
    signal(SIGTERM, sig_handler);
    if (env.duration > 0) {
        signal(SIGALRM, sig_handler);
        alarm(static_cast<unsigned>(env.duration));
    }

    std::unique_ptr<anasche_bpf, void(*)(anasche_bpf *)> skel{
        anasche_bpf__open(), anasche_bpf__destroy};
    if (!skel) { std::cerr << "无法打开 BPF skeleton\n"; return 1; }

    skel->rodata->targ_pid = env.target_pid;
    if (!env.target_comm.empty()) skel->rodata->filter_by_comm = true;

    if (anasche_bpf__load(skel.get())) {
        std::cerr << "无法加载并验证 BPF skeleton\n"; return 1;
    }

    if (!env.target_comm.empty()) {
        char comm[16] = {};
        env.target_comm.copy(comm, sizeof(comm) - 1);
        __u8 val = 1;
        if (bpf_map__update_elem(skel->maps.target_comms, comm, sizeof(comm),
                                 &val, sizeof(val), BPF_ANY)) {
            std::cerr << "无法设置进程名过滤\n"; return 1;
        }
    }

    if (anasche_bpf__attach(skel.get())) {
        std::cerr << "无法挂载 BPF skeleton\n"; return 1;
    }

    std::unique_ptr<ring_buffer, void(*)(ring_buffer *)> rb{
        ring_buffer__new(bpf_map__fd(skel->maps.ring), handle_event, nullptr, nullptr),
        ring_buffer__free};
    if (!rb) { std::cerr << "无法创建环形缓冲区\n"; return 1; }

    // BPF 全部就绪后再接管终端，避免初始化错误被 ncurses 吞掉
    // setlocale 必须在 initscr() 之前调用，否则 ncurses 不会启用 UTF-8，中文会乱码
    setlocale(LC_ALL, "");
    initscr();
    start_color();
    use_default_colors();  // 允许 -1 作为背景色（使用终端默认背景，不强制覆盖）
    noecho();              // 按键不回显
    cbreak();              // 输入不缓冲（否则要按回车才触发）
    curs_set(0);           // 隐藏光标

    // 定义颜色对：init_pair(编号, 前景色, 背景色)，-1 表示终端默认色
    init_pair(1, COLOR_GREEN,  -1);
    init_pair(2, COLOR_YELLOW, -1);
    init_pair(3, COLOR_RED,    -1);
    init_pair(4, COLOR_WHITE,  COLOR_BLUE);

    std::thread render_thread(render_loop);

    while (!exiting) {
        int err = ring_buffer__poll(rb.get(), 100);
        if (err == -EINTR) break;
        if (err < 0)       break;
    }
    exiting = true;
    render_thread.join();

    endwin();  // 还原终端状态（必须调用，否则终端会残留 ncurses 模式）

    std::cout << "数据已保存至: " << g_csv_filename << '\n';
    return 0;
}
