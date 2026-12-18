#!/bin/bash
# 接收端构建与端到端验证脚本。
#
#   bash build.sh          只构建
#   bash build.sh --run    构建后跑一次完整的本机端到端回路
#
# 「本机回路」= testsender 读 mp4 按协议发 -> touping-receiver 收流解码上屏。
# 不依赖任何手机，就能验证协议、传输、解码、上屏整条链路。

set -o pipefail
P="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$P/.." && pwd)"
ASSET="$ROOT/m1a/assets/test_1080p60.mp4"
QTP="$(brew --prefix qt)"

echo "=== 环境 ==="
echo "Qt   : $(brew list --versions qt 2>/dev/null || echo '未安装')"
echo "cmake: $(cmake --version 2>/dev/null | head -1)"
echo "ffmpeg: $(ffmpeg -version 2>/dev/null | head -1)"
echo

echo "=== 1. 测试素材 ==="
if [ ! -f "$ASSET" ]; then
    echo "  素材不存在，生成中..."
    mkdir -p "$(dirname "$ASSET")"
    ffmpeg -y -hide_banner -loglevel error \
      -f lavfi -i testsrc2=size=1920x1080:rate=60 -t 30 \
      -c:v libx264 -preset veryfast -b:v 8M -g 60 -bf 0 -pix_fmt yuv420p \
      "$ASSET" || { echo "  素材生成失败"; exit 1; }
fi
ls -lh "$ASSET" | awk '{print "  使用:", $9, $5}'
echo

echo "=== 2. CMake 配置 ==="
cmake -S "$P" -B "$P/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_PREFIX_PATH="$QTP" 2>&1 | tail -15
echo

echo "=== 3. 构建 ==="
cmake --build "$P/build" 2>&1 | tail -50
echo

for exe in touping-receiver testsender; do
    if [ ! -x "$P/build/$exe" ]; then
        echo "=== 结果：构建失败，未生成 $exe ==="
        exit 1
    fi
done
echo "=== 结果：构建成功 ==="
ls -lh "$P/build/touping-receiver" "$P/build/testsender" | awk '{print "  ", $9, $5}'
echo

if [ "$1" = "--run" ]; then
    PORT=52100
    echo "=== 4. 本机端到端回路（端口 $PORT）==="
    echo "  接收端窗口即将打开，随后 30 秒测试视频会投上去。"
    echo

    "$P/build/touping-receiver" --port "$PORT" --dump /tmp/tp_recv.h264 &
    RECV=$!
    sleep 2

    "$P/build/testsender" 127.0.0.1 "$PORT" "$ASSET" --dump /tmp/tp_send.h264
    SEND_RC=$?

    sleep 1
    kill "$RECV" 2>/dev/null
    wait "$RECV" 2>/dev/null

    echo
    echo "=== 5. 结果 ==="
    echo "  testsender 退出码: $SEND_RC"
    if [ -f /tmp/tp_recv.h264 ]; then
        echo "  接收端落盘: $(ls -lh /tmp/tp_recv.h264 | awk '{print $5}')"
        echo "  发送端落盘: $(ls -lh /tmp/tp_send.h264 2>/dev/null | awk '{print $5}')"
        echo
        echo "  用 VLC 打开 /tmp/tp_recv.h264 —— 能正常播放，说明"
        echo "  「发送 -> 传输 -> 接收」这条链路的数据是完好的。"
        echo "  若 VLC 能播但窗口没画面，问题在解码之后的环节。"
    fi
    echo
    echo "  判定要点：接收端 stderr 里应有"
    echo "    [recv] 已连接: \"testsender\" 1920x1080 @60 fps"
    echo "    [recv] 首帧已解码 1920x1080"
    echo "  以及每秒一行的 [stats] ... 合计 avg=X ms"
fi
