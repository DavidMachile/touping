#!/bin/bash
# M1a 构建与验证脚本。用法： bash build.sh [--run]

set -o pipefail
P="$(cd "$(dirname "$0")" && pwd)"
QTP="$(brew --prefix qt)"

echo "=== 环境 ==="
echo "Qt: $(brew list --versions qt 2>/dev/null || echo '未安装')"
echo "Qt prefix: $QTP"
echo "cmake: $(cmake --version 2>/dev/null | head -1)"
echo "ffmpeg: $(ffmpeg -version 2>/dev/null | head -1)"

# 排查 QRhiWidget 是否可用 —— 决定阶梯 3 走 Qt RHI 还是原生句柄。
# 注意：不能用 `find ... | head || echo`，管道的退出码来自 head，
# 找不到文件时 head 仍返回 0，echo 永远不会执行（上一版就是这个 bug）。
QTINC="$QTP/lib/QtGui.framework/Headers"
[ -d "$QTINC" ] || QTINC="$QTP/include/QtGui"
echo "QtGui 头文件目录: $QTINC"
if [ ! -d "$QTINC" ]; then
    echo "  !! 目录不存在，无法判断 QRhiWidget"
else
    echo "  公开的 QRhi* 头文件:"
    ls "$QTINC" 2>/dev/null | grep -i '^QRhi' | sed 's/^/    /'
    if [ -f "$QTINC/QRhiWidget" ] || [ -f "$QTINC/qrhiwidget.h" ]; then
        echo "  → QRhiWidget 可用，阶梯 3 走 A（Qt RHI 统一抽象）"
    else
        echo "  → 未找到 QRhiWidget，需查证；否则阶梯 3 走 B（原生句柄自绘）"
    fi
fi
echo

echo "=== 1. 生成测试素材 (1080p60 / 30s / 8Mbps) ==="
mkdir -p "$P/assets"
ffmpeg -y -hide_banner -loglevel error \
  -f lavfi -i testsrc2=size=1920x1080:rate=60 -t 30 \
  -c:v libx264 -preset veryfast -b:v 8M -g 60 -bf 0 -pix_fmt yuv420p \
  "$P/assets/test_1080p60.mp4" || { echo "素材生成失败"; exit 1; }
ls -lh "$P/assets/test_1080p60.mp4" | awk '{print "  生成:", $9, $5}'
echo

echo "=== 2. CMake 配置 ==="
cmake -S "$P" -B "$P/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_PREFIX_PATH="$QTP" 2>&1 | tail -15
[ -d "$P/build" ] || { echo "配置失败"; exit 1; }
echo

echo "=== 3. 构建 ==="
cmake --build "$P/build" 2>&1 | tail -60
echo

if [ ! -x "$P/build/m1a" ]; then
  echo "=== 结果：构建失败，未生成可执行文件 ==="
  exit 1
fi
echo "=== 结果：构建成功 ==="
ls -lh "$P/build/m1a" | awk '{print "  ", $9, $5}'
echo

# 运行某一级。额外的参数（如 --no-pace）原样透传给 m1a。
run_level() {
    local lvl="$1"
    shift
    echo "=== run level $lvl $* ==="
    echo "   window opens; playback ~30s then exits."
    "$P/build/m1a" --level "$lvl" "$@" "$P/assets/test_1080p60.mp4"
    echo "   [exit code: $?]"
    echo
}

if [ "$1" = "--run" ]; then
    shift
    if [ -n "$1" ]; then
        lvl="$1"
        shift
        run_level "$lvl" "$@"
    else
        # 五组对照，约 150 秒。
        # 注意：实测发现 FFmpeg 在这套素材上并没有启用多线程（日志 线程=none(1)），
        # 所以 --slice / --dec-threads 1 与默认行为基本相同 —— 它们现在的价值
        # 是「确认这一点」，而不是「修正口径」。真正产出结论的是最后两组。
        run_level 1                      # 软解基线
        run_level 1 --slice              # 软解，分片线程（本素材上不生效，保留作对照）
        run_level 1 --dec-threads 1      # 软解，显式单线程 —— 纯单帧延迟下限
        run_level 2                      # 硬解 + CPU 回读
        run_level 2 --no-pace            # 硬解，关 PTS 对齐 —— 量化空转唤醒开销
    fi
fi
