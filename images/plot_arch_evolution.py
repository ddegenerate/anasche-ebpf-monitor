#!/usr/bin/env python3
"""
plot_arch_evolution.py — 系统架构演进对比图：多进程管道 vs 单一二进制多线程
高精度、无重叠、特黑加粗渲染版
"""

import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch
import matplotlib.font_manager as fm
import matplotlib.patheffects as pe

# ==================== 中文字体自动适配 ====================
def setup_chinese_font():
    for _f in fm.fontManager.ttflist:
        _n = _f.name.lower()
        if any(k in _n for k in ['microsoft yahei', 'pingfang sc', 'noto sans sc',
                                 'simhei', 'source han sans', 'wqy-microhei']):
            plt.rcParams['font.sans-serif'] = [_f.name]
            plt.rcParams['axes.unicode_minus'] = False
            print(f'[OK] 已加载中文字体: {_f.name}')
            return
    print("[Warn] 未找到优质中文字体，可能出现乱码")

setup_chinese_font()
plt.rcParams['font.weight'] = 'bold'

# ==================== 强制加粗描边特效 ====================
def get_stroke(color, lw=0.7):
    return [pe.withStroke(linewidth=lw, foreground=color)]

# ==================== 核心配色 (Tailwind) ====================
C_KERN_BG, C_KERN_BD = '#F0FDF4', '#10B981' # 翠绿色 (内核)
C_OLD1_BG, C_OLD1_BD = '#EFF6FF', '#3B82F6' # 蓝色 (C 程序)
C_OLD2_BG, C_OLD2_BD = '#FFF1F2', '#F43F5E' # 玫瑰红 (Python 程序)

C_NEW_BG,  C_NEW_BD  = '#F8FAFC', '#475569' # Slate (C++ 大框)
C_THR1_BG, C_THR1_BD = '#FEF3C7', '#F59E0B' # 琥珀色 (主线程)
C_THR2_BG, C_THR2_BD = '#F5F3FF', '#A855F7' # 紫色 (渲染线程)
C_CSV_BG,  C_CSV_BD  = '#ECFEFF', '#0EA5E9' # 亮青色 (CSV文件)

C_TEXT = '#0F172A'
C_DESC = '#64748B'

# ==================== 绘制带精准对齐的方块 ====================
def draw_box(ax, x, y, w, h, bg_color, bd_color, text="", title="", fs=15, ls='-', z=2):
    pad = 0.2
    r_size = 0.2

    ax_x, ax_y, ax_w, ax_h = x + pad, y + pad, w - 2 * pad, h - 2 * pad

    # 阴影
    ax.add_patch(FancyBboxPatch((ax_x+0.2, ax_y-0.2), ax_w, ax_h,
                                boxstyle=f'round,pad={pad},rounding_size={r_size}',
                                facecolor='black', alpha=0.1, edgecolor='none', zorder=z-1))
    # 主框
    ax.add_patch(FancyBboxPatch((ax_x, ax_y), ax_w, ax_h,
                                boxstyle=f'round,pad={pad},rounding_size={r_size}',
                                facecolor=bg_color, edgecolor=bd_color, linewidth=2.5,
                                linestyle=ls, zorder=z))

    if title:
        ax.text(x + w/2, y + h - 1.5, title, ha='center', va='top',
                fontsize=16, color=bd_color, fontweight='bold',
                path_effects=get_stroke(bd_color, 0.4), zorder=z+1)
        ax.plot([x + 1, x + w - 1], [y + h - 4, y + h - 4], color=bd_color, alpha=0.3, lw=2, zorder=z+1)

    if text:
        ax.text(x + w/2, y + h/2 if not title else y + (h-4)/2, text, ha='center', va='center',
                fontsize=fs, color=bd_color, fontweight='bold', linespacing=1.5,
                path_effects=get_stroke(bd_color, 0.4), zorder=z+1)

# ==================== 绘制带文字的箭头 ====================
def draw_arrow(ax, p1, p2, text, color, offset_x=1.5):
    ax.annotate('', xy=p2, xytext=p1,
                arrowprops=dict(arrowstyle='-|>', color=color, lw=3, mutation_scale=20), zorder=1)
    if text:
        mid_x = (p1[0] + p2[0]) / 2 + offset_x
        mid_y = (p1[1] + p2[1]) / 2
        ax.text(mid_x, mid_y, text, ha='left', va='center', fontsize=14,
                color=color, fontweight='bold', linespacing=1.5,
                path_effects=get_stroke(color, 0.5), zorder=4)

# ==================== 画布初始化 ====================
fig, ax = plt.subplots(figsize=(18, 10), dpi=300)
fig.patch.set_facecolor('white')
ax.set_xlim(0, 100)
ax.set_ylim(0, 100)
ax.axis('off')

ax.plot([50, 50], [5, 88], color='#CBD5E1', linestyle='--', lw=3, zorder=0)

# ==================== 标题区域 ====================
ax.text(50, 95, '系统观测架构演进：从 多进程管道 到 单一二进制多线程', ha='center', va='center',
        fontsize=24, color=C_TEXT, fontweight='bold', path_effects=get_stroke(C_TEXT, 1.0))

ax.text(25, 87, '【原版】C + Python 管道流', ha='center', va='center', fontsize=18, color=C_OLD2_BD, fontweight='bold', path_effects=get_stroke(C_OLD2_BD, 0.5))
ax.text(75, 87, '【新版】C++ 单一二进制', ha='center', va='center', fontsize=18, color=C_NEW_BD, fontweight='bold', path_effects=get_stroke(C_NEW_BD, 0.5))

# ============================================================
# 左半部分 (旧版架构)
# ============================================================
L_X = 10
L_W = 30
L_MID = L_X + L_W / 2

draw_box(ax, L_X, 72, L_W, 10, C_KERN_BG, C_KERN_BD, "内核 eBPF 程序")
draw_arrow(ax, (L_MID, 72), (L_MID, 52), "ring buffer", C_KERN_BD)
draw_box(ax, L_X, 42, L_W, 10, C_OLD1_BG, C_OLD1_BD, "anasche (C 进程)")
draw_arrow(ax, (L_MID, 42), (L_MID, 22), "stdout CSV\n(标准输出管道)", C_OLD1_BD)
draw_box(ax, L_X, 12, L_W, 10, C_OLD2_BG, C_OLD2_BD, "dash.py\n(Python TUI 进程)")

# ============================================================
# 右半部分 (新版架构)
# ============================================================
R_X = 60
R_W = 30
R_MID = R_X + R_W / 2

draw_box(ax, R_X, 72, R_W, 10, C_KERN_BG, C_KERN_BD, "内核 eBPF 程序")
draw_arrow(ax, (R_MID, 72), (R_MID, 62), "ring buffer", C_KERN_BD)

BIG_X, BIG_Y, BIG_W, BIG_H = 54, 6, 42, 56
draw_box(ax, BIG_X, BIG_Y, BIG_W, BIG_H, C_NEW_BG, C_NEW_BD, title="anasche (C++ 单一二进制)", z=1)

draw_box(ax, R_X, 46, R_W, 8, C_THR1_BG, C_THR1_BD, "主线程\nring_buffer__poll()", fs=13, z=2)
draw_arrow(ax, (R_MID, 46), (R_MID, 30), "atomic / mutex\n更新共享数据 (零拷贝)", C_THR1_BD)

draw_box(ax, R_X, 22, R_W, 8, C_THR2_BG, C_THR2_BD, "渲染线程\nncurses TUI (100ms/帧)", fs=13, z=2)

ax.plot([R_MID, R_MID], [22, 11], color=C_CSV_BD, lw=3, zorder=1)
ax.annotate('', xy=(R_X+8, 11), xytext=(R_MID, 11), arrowprops=dict(arrowstyle='-|>', color=C_CSV_BD, lw=3, mutation_scale=20), zorder=1)
ax.text(R_MID + 1.5, 16.5, "同时归档落盘", ha='left', va='center', fontsize=13, color=C_CSV_BD, fontweight='bold', path_effects=get_stroke(C_CSV_BD, 0.4), zorder=4)

draw_box(ax, BIG_X + 2, 8, 18, 6, C_CSV_BG, C_CSV_BD, "trace_log.csv\n(本地文件)", fs=11, z=2)

# ==================== 底部总结说明 ====================
ax.text(25, 2, '痛点：涉及跨进程上下文切换，I/O 管道开销大', ha='center', va='bottom',
        fontsize=14, color=C_OLD2_BD, fontweight='bold', path_effects=get_stroke(C_OLD2_BD, 0.4))
ax.text(75, 2, '优势：进程内共享内存空间，彻底消除管道 I/O 瓶颈', ha='center', va='bottom',
        fontsize=14, color=C_NEW_BD, fontweight='bold', path_effects=get_stroke(C_NEW_BD, 0.4))

plt.tight_layout()
plt.savefig('arch_evolution.png', dpi=300, bbox_inches='tight', facecolor='white')
print("[完成] 架构演进对比图已保存为: arch_evolution.png")
