#!/bin/bash
# 确认 macOS 自带的 AirPlay 接收器是否已打开。
#
# ★ 这是 iOS 投屏到 Mac 的完整方案：不需要装任何东西，不需要写任何代码。
#   macOS Monterey(12) 之后系统自带 AirPlay 接收器，打开之后 iPhone 的
#   「屏幕镜像」列表里就会出现这台 Mac。
#
# 本脚本**只做检查和指路，不改系统设置** —— 这个开关属于系统隐私设置，
# 用脚本硬改不可靠，而且改错了用户很难发现。告诉你在哪开，比替你开更好。
#
# 用法： bash 01-mac-receiver.sh

echo "=== 1. 系统 ==="
echo "  macOS : $(sw_vers -productVersion 2>/dev/null)"
echo "  本机名: $(scutil --get ComputerName 2>/dev/null)"
echo "  （iPhone 的「屏幕镜像」列表里显示的就是上面这个名字）"
echo

echo "=== 2. 端口 7000（AirPlay 接收端口）==="
RESULT=$(lsof -nP -iTCP:7000 -sTCP:LISTEN 2>/dev/null)
if [ -z "$RESULT" ]; then
    # 有些进程需要 root 才看得见，再试一次
    RESULT=$(sudo -n lsof -nP -iTCP:7000 -sTCP:LISTEN 2>/dev/null)
fi
if [ -n "$RESULT" ]; then
    echo "  [开] 7000 端口在监听："
    echo "$RESULT" | sed 's/^/    /'
    LISTENING=1
else
    echo "  [关] 7000 端口没有监听"
    LISTENING=0
fi
echo

echo "=== 3. mDNS 广播（_airplay._tcp）==="
# 这一步比「在 iPhone 列表里找不找得到」靠谱：那一步失败时分不清是
# 「没广播」还是「iPhone 缓存/网络问题」。
dns-sd -B _airplay._tcp local > /tmp/ap_browse.txt 2>&1 &
B=$!; sleep 4; kill $B 2>/dev/null; wait $B 2>/dev/null
if grep -qi "Add" /tmp/ap_browse.txt; then
    echo "  [有] 正在广播："
    grep -i "Add" /tmp/ap_browse.txt | sed 's/^/    /'
    BROADCASTING=1
else
    echo "  [无] 没有发现 AirPlay 接收端"
    BROADCASTING=0
fi
echo

echo "=== 4. 网络 ==="
WIFI_IP=$(ipconfig getifaddr en0 2>/dev/null)
WIRED_IP=$(ipconfig getifaddr en1 2>/dev/null)
echo "  Wi-Fi : ${WIFI_IP:-无}"
echo "  有线  : ${WIRED_IP:-无}"
echo "  （iPhone 必须和这台 Mac 在同一个子网。Mac 走有线、iPhone 走 Wi-Fi"
echo "    也可以，只要是同一个路由器下的同一网段）"
echo

echo "=== 结论 ==="
if [ "$LISTENING" = "1" ] && [ "$BROADCASTING" = "1" ]; then
    cat <<'EOF'
  接收器已经开着了。现在就能用：

    1. iPhone 连上同一个 Wi-Fi
    2. 从屏幕右上角下拉出控制中心
    3. 点「屏幕镜像」（两个矩形叠在一起的图标）
    4. 列表里选这台 Mac 的名字

  首次连接 iPhone 上会弹一个配对码，Mac 上会弹窗问是否允许 —— 都确认。

EOF
elif [ "$LISTENING" = "0" ]; then
    cat <<'EOF'
  接收器没开。打开方式：

    系统设置 → 通用 → 隔空投送与接力 → 隔空播放接收器 → 打开

  同一个页面里的「允许隔空播放接收器」选「仅联系人」或「所有人」都行，
  自己用的话选哪个都可以。

  打开之后再跑一次本脚本确认。

EOF
else
    cat <<'EOF'
  端口在监听，但没抓到 mDNS 广播。可能的原因：

    1. dns-sd 抓包窗口太短（默认 4 秒）—— 再跑一次试试
    2. 广播被网络的 AP 隔离挡住了（公司网络常见）
    3. 这台 Mac 上装了别的 AirPlay 服务在抢端口

  如果 iPhone 的列表里始终看不到这台 Mac，多半是第 2 条。

EOF
fi
