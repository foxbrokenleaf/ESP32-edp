#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""解析 sigrok-cli ASCII 导出的 WT588F 两线串口抓包。

用法:
    python tools/wt588f_capture_decode.py <捕获文件> [--rate=1000000]

sigrok ascii 输出字符集（已用实际抓包逐字符核对）:
    '.' = 低电平（保持）          '"' = 高电平（保持）
    '/' = 上升沿（该采样点为高）  '\\' = 下降沿（该采样点为低）
每个字符 = 1 个采样点；默认行宽 74 个采样点，边沿处只出现 1 个 '/' 或 '\\'。

解码规则（WT588F02-8S 规格书 V1.03 6.2.5，与 main/bsp_WT588F.h 文件头一致）:
    1. 帧起始：CLK 先保持高 >= 5ms，再拉低 5ms；
    2. 每字节 8 位，低位先发；
    3. DATA 在 CLK 低电平期间变化，CLK 上升沿被芯片采样；
    4. CLK 高/低各 350us（本工程 BSP_WT588F_CLK_HALF_US）。

波形分段模型（一次发码 = 一个 burst）:
    空闲低 --| 帧前空闲高 --| 起帧低 --| 8 x (位低, 位高) --| 空闲低
    上升沿之前的低电平 >= FRAME_GAP_US 即认为开始新的一次发码；
    burst 内第一个高电平 >= PREAMBLE_MIN_US 判为“帧前空闲高”（不是数据位），
    其后紧跟的低电平就是“起帧低电平”，再往后才是 8 个数据位时钟。
    这样既能解符合源码的帧，也能解出“起帧低电平缺失”这种异常帧。
"""
import bisect
import itertools
import sys

# sigrok ascii 字符 -> 电平
LEVEL = {'.': 0, '\\': 0, '/': 1, '"': 1}

LINE_WIDTH = 74     # sigrok ascii 默认每行采样点数

# ---------- 与 main/bsp_WT588F.h 的两线串口时序常量对照 ----------
BSP_IDLE_HIGH_MS = 5.0      # BSP_WT588F_IDLE_HIGH_MS
BSP_START_LOW_MS = 5.0      # BSP_WT588F_START_LOW_MS
BSP_CLK_HALF_US  = 350.0    # BSP_WT588F_CLK_HALF_US
BSP_CMD_GAP_MS   = 2.0      # BSP_WT588F_CMD_GAP_MS

# ---------- 波形判定阈值 ----------
FRAME_GAP_US     = 1000.0   # 上升沿之前低电平超过该值 -> 新的一次发码
PREAMBLE_MIN_US  = 1000.0   # burst 内首个高电平超过该值 -> 帧前空闲高
# 允许的时序偏差（超出即在结论里报警）
TOL_MS           = 1.0      # 5ms 级参数允许 +/-1ms
TOL_US           = 60.0     # 350us 半周期允许 +/-60us


def load(path):
    """把 clk:/data: 行按出现顺序拼接成每通道的完整位流。"""
    streams = {}
    with open(path, 'r', encoding='utf-8', errors='replace') as f:
        for line in f:
            line = line.rstrip('\r\n')
            if ':' not in line:
                continue
            name, _, bits = line.partition(':')
            name = name.strip().lower()
            if name not in ('clk', 'data', 'busy'):
                continue
            bits = bits.strip()
            if not bits or any(c not in LEVEL for c in bits):
                continue
            streams.setdefault(name, []).append(bits)
    return {k: ''.join(v) for k, v in streams.items()}


def rle(bits):
    """游程编码: [(起始采样点, 电平, 长度), ...]"""
    out, pos = [], 0
    for val, grp in itertools.groupby(bits):
        n = len(list(grp))
        out.append((pos, val, n))
        pos += n
    return out


def edges(bits):
    """[(采样点, 方向)]，方向 +1 = 上升沿，-1 = 下降沿。"""
    out, prev = [], 0
    for i, c in enumerate(bits):
        v = LEVEL[c]
        if v != prev:
            out.append((i, 1 if v else -1))
        prev = v
    return out


def prev_edge(edge_list, pos):
    """采样点 pos 之前（不含）最后一个边沿的采样点，没有则 None。"""
    k = bisect.bisect_left(edge_list, pos)
    return edge_list[k - 1] if k > 0 else None


def next_edge(edge_list, pos):
    """采样点 pos 之后（不含）第一个边沿的采样点，没有则 None。"""
    k = bisect.bisect_right(edge_list, pos)
    return edge_list[k] if k < len(edge_list) else None


def parse_frames(rises, falls, us):
    """按“帧前长低 + 帧前高(>=1ms) + 起帧低 + 8 位”的模型切出一个字节帧。

    起帧低电平本身也有 5ms（>= FRAME_GAP_US），所以不能只靠低电平时长分段，
    还必须用“帧前高电平 >= PREAMBLE_MIN_US”确认前面那个长高才是帧前空闲高。
    """
    frames, i = [], 0
    while i < len(rises):
        r = rises[i]
        pf = prev_edge(falls, r)
        low_before = (r - (pf if pf is not None else 0)) * us
        f = next_edge(falls, r)
        high = (f - r) * us if f is not None else 0.0
        if low_before >= FRAME_GAP_US and high >= PREAMBLE_MIN_US and i + 9 <= len(rises):
            bits = rises[i + 1:i + 9]
            frames.append({'rise': r, 'preamble_us': high,
                           'start_low_us': (bits[0] - f) * us, 'bits': bits})
            i += 9
        elif low_before >= FRAME_GAP_US and i + 8 <= len(rises):
            frames.append({'rise': r, 'preamble_us': None,
                           'start_low_us': None, 'bits': rises[i:i + 8]})
            i += 8
        else:
            i += 1
    return frames


def decode(streams, sample_rate):
    clk, data = streams['clk'], streams['data']
    n = min(len(clk), len(data))
    clk, data = clk[:n], data[:n]
    us = 1e6 / sample_rate

    ce, de = edges(clk), edges(data)
    rises = [i for i, d in ce if d > 0]
    falls = [i for i, d in ce if d < 0]
    data_edges = [e for e, _ in de]

    print(f'\n== clk : {n} 采样点 ({n / sample_rate:.4f} s @{sample_rate / 1e6:g} MHz)，'
          f'{len(ce)} 个边沿（{len(rises)} 升 / {len(falls)} 降）')
    print(f'== data: {len(de)} 个边沿')

    if not rises:
        print('\n!! CLK 上没有上升沿，无法解码')
        return

    frames = parse_frames(rises, falls, us)
    print(f'\n检测到 {len(frames)} 个字节帧（模型：帧前长低 + 帧前高 + 起帧低 + 8 位）')
    if not frames:
        print('!! 没有识别出完整帧')
        return []

    clk_edge_set = {e for e, _ in ce}
    bytes_out, warns, frames_out = [], [], []
    for bi, fr in enumerate(frames, 1):
        bit_rises = fr['bits']
        r0 = fr['rise']

        print(f'\n---------- 发码 {bi} @采样点 {r0} ----------')
        if fr['preamble_us'] is not None:
            start_low = fr['start_low_us']
            print(f'帧前空闲高: {fr["preamble_us"] / 1000:>8.3f} ms   '
                  f'(BSP_WT588F_IDLE_HIGH_MS = {BSP_IDLE_HIGH_MS:g} ms)')
            print(f'起帧低电平: {start_low / 1000:>8.3f} ms   '
                  f'(BSP_WT588F_START_LOW_MS = {BSP_START_LOW_MS:g} ms)')
            if abs(fr['preamble_us'] / 1000.0 - BSP_IDLE_HIGH_MS) > TOL_MS:
                warns.append(f'发码 {bi}: 帧前空闲高 {fr["preamble_us"] / 1000:.3f} ms，'
                             f'源码要求 {BSP_IDLE_HIGH_MS:g} ms')
            if abs(start_low / 1000.0 - BSP_START_LOW_MS) > TOL_MS:
                warns.append(f'发码 {bi}: 起帧低电平 {start_low / 1000:.3f} ms，'
                             f'源码要求 {BSP_START_LOW_MS:g} ms —— 起帧相位缺失或被占线')
        else:
            print('未检测到帧前长高电平，把这段上升沿都当作数据位时钟')

        print('位   CLK上升沿    位前低电平    CLK高电平    位周期    DATA@沿   DATA建立')
        bits, periods, setups, prev_rise = [], [], [], None
        for idx, r in enumerate(bit_rises):
            f = next_edge(falls, r)
            pf = prev_edge(falls, r)
            w = (f - r) if f is not None else 0
            low_before = (r - pf) if pf is not None else r
            val = LEVEL[data[r]]
            dp = prev_edge(data_edges, r)
            setup = (r - dp) * us if dp is not None else float('nan')
            period = (r - prev_rise) * us if prev_rise is not None else None
            bits.append(val)
            setups.append(setup)
            if period is not None:
                periods.append(period)
            period_txt = f'{period:.1f}' if period is not None else '-'
            print(f'{idx:>3} {r:>11} {low_before * us:>11.1f} {w * us:>11.1f} '
                  f'{period_txt:>9} {val:>8} {setup:>10.1f}')
            prev_rise = r

        byte = sum(b << i2 for i2, b in enumerate(bits[:8]))
        bytes_out.append(byte)
        frames_out.append({
            'byte': byte,
            'start': r0,
            'end': next_edge(falls, bit_rises[-1]) or bit_rises[-1],
        })
        print(f'位流（低位先发）: {"".join(str(b) for b in bits)}  ->  0x{byte:02X}')

        if periods:
            avg = sum(periods) / len(periods)
            if abs(avg - 2 * BSP_CLK_HALF_US) > 2 * TOL_US:
                warns.append(f'发码 {bi}: 平均位周期 {avg:.1f} us，'
                             f'期望 {2 * BSP_CLK_HALF_US:g} us')
        if setups and min(setups) < TOL_US:
            warns.append(f'发码 {bi}: 最小 DATA 建立时间 {min(setups):.1f} us（偏小）')

        # 协议检查：DATA 只允许在 CLK 低电平期间变化
        lo, hi = bit_rises[0], bit_rises[-1]
        mid_high, same_edge = [], []
        for e in data_edges:
            if not (lo <= e <= hi):
                continue
            if LEVEL[clk[e]] == 0:
                continue
            (same_edge if e in clk_edge_set else mid_high).append(e)
        print('DATA 在 CLK 高电平中途跳变（违规）:', mid_high if mid_high else '无')
        print('DATA 与 CLK 边沿同一采样点变化（建立时间需关注）:',
              same_edge if same_edge else '无')
        if mid_high:
            warns.append(f'发码 {bi}: DATA 在 CLK 高电平期间变化 {len(mid_high)} 次')

    print('\n================ 结论 ================')
    if not bytes_out:
        print('!! 没有解出任何字节')
        return
    print('解出字节:', ' '.join(f'0x{b:02X}' for b in bytes_out))
    for w in warns:
        print('!!', w)
    if not warns:
        print('时序与 BSP 常量一致，未发现违规')
    if all(b < 0xF0 for b in bytes_out):
        print('提示: 这些值不在 WT588F 指令区（单字节 F0~FE、双字节 FFxx 的高字节），'
              '且双字节指令应连续出现两帧，请确认本次到底调用了哪个发送接口')
    return frames_out


def busy_analysis(streams, sample_rate, frames):
    """分析 BUSY：BSP_WT588F_BUSY_ACTIVE_LEVEL = 0，即低电平 = 正在播放。"""
    if 'busy' not in streams:
        print('\n（抓包里没有 busy 通道，跳过播放判定）')
        return

    bits = streams['busy']
    us = 1e6 / sample_rate
    segs = rle(bits)

    print('\n== BUSY 电平段（0 = 低 = 播放中，1 = 高 = 空闲）')
    for pos, val, ln in segs:
        print(f'   {pos:>9} .. {pos + ln - 1:>9}  {LEVEL[val]} '
              f'x {ln:>7} ({ln * us / 1000:>9.3f} ms)')

    lows = [(pos, ln) for pos, val, ln in segs if LEVEL[val] == 0]
    if not lows:
        print('\n!! 整段 BUSY 都是高电平：芯片没有进入播放状态')
        print('   -> 指令没被芯片接受（时序/电平/门控），或这句语音已经放完，'
              '或 BUSY 探头没接在 PIN1 上')
        return

    for pos, ln in lows:
        prev = [f for f in frames if f['end'] <= pos]
        if prev:
            dt = (pos - prev[-1]['end']) * us / 1000
            print(f'\nBUSY 在采样点 {pos} 拉低（距 0x{prev[-1]["byte"]:02X} 帧结束 '
                  f'{dt:.3f} ms），持续 {ln * us / 1000:.3f} ms')
        else:
            print(f'\nBUSY 在采样点 {pos} 拉低（在发码之前），持续 {ln * us / 1000:.3f} ms')
        if ln * us / 1000 < 1.0:
            print('   注意：低电平只有 %.3f ms，像是毛刺而不是播放' % (ln * us / 1000))



def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if not args:
        print('用法: python tools/wt588f_capture_decode.py <sigrok ascii 抓包文件> [--rate=1000000]')
        return 2
    path = args[0]
    sample_rate = 1_000_000
    for a in sys.argv[1:]:
        if a.startswith('--rate='):
            sample_rate = int(a.split('=', 1)[1])

    streams = load(path)
    missing = {'clk', 'data'} - set(streams)
    if missing:
        print('!! 缺少通道:', ', '.join(sorted(missing)))
        return 1
    print('每通道行数:', {k: len(v) // LINE_WIDTH for k, v in streams.items()},
          f'（sigrok 默认行宽 {LINE_WIDTH} 采样点）')

    for name in ('clk', 'data'):
        bits = streams[name]
        print(f'\n== {name}: {len(bits)} 采样点 ({len(bits) / sample_rate:.4f} s)')
        print(f'   游程段数: {len(rle(bits))}')
        for pos, val, ln in rle(bits):
            if ln >= 3:
                print(f'   {pos:>9} .. {pos + ln - 1:>9}  {val} x {ln:>7} '
                      f'({ln / 1000.0:.3f} ms)')

    frames = decode(streams, sample_rate) or []
    busy_analysis(streams, sample_rate, frames)
    return 0


if __name__ == '__main__':
    sys.exit(main())
