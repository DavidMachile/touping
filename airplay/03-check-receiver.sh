#!/bin/bash
# 确认这台 Mac 有没有在广播 AirPlay 接收端。
# 比「在 iPhone 列表里找不找得到」靠谱 —— 那一步失败时，
# 分不清是「没广播」还是「iPhone 缓存/网络问题」。
#
# 用法： bash 03-check-receiver.sh

echo "=== 1. AirPlay 接收端服务广播 (_airplay._tcp) ==="
dns-sd -B _airplay._tcp local > /tmp/ap_browse.txt 2>&1 &
B=$!; sleep 4; kill $B 2>/dev/null
if grep -qi "Add" /tmp/ap_browse.txt; then
    echo "  [有] 发现 AirPlay 接收端:"
    grep -i "Add" /tmp/ap_browse.txt | sed 's/^/    /'
else
    echo "  [无] 没有发现 —— AirPlay 接收器很可能没打开"
fi
echo

echo "=== 2. RAOP 音频服务广播 (_raop._tcp) ==="
dns-sd -B _raop._tcp local > /tmp/raop_browse.txt 2>&1 &
B=$!; sleep 3; kill $B 2>/dev/null
if grep -qi "Add" /tmp/raop_browse.txt; then
    echo "  [有]"
    grep -i "Add" /tmp/raop_browse.txt | sed 's/^/    /'
else
    echo "  [无]"
fi
echo

echo "=== 3. AirPlay 端口 7000 是否在监听 ==="
if lsof -nP -iTCP:7000 -sTCP:LISTEN 2>/dev/null | grep -q LISTEN; then
    echo "  [是] 7000 端口在监听:"
    lsof -nP -iTCP:7000 -sTCP:LISTEN 2>/dev/null | sed 's/^/    /'
else
    echo "  [否] 7000 未监听（接收器未启用，或需要 sudo 才能看到）"
    echo "       试: sudo lsof -nP -iTCP:7000 -sTCP:LISTEN"
fi
echo

echo "=== 4. 本机名（iPhone 列表里应该显示这个名字）==="
echo "  $(scutil --get LocalHostName 2>/dev/null).local"
echo "  ComputerName: $(scutil --get ComputerName 2>/dev/null)"
echo

echo "=== 5. 网络 ==="
echo "  当前 Wi-Fi: $(ipconfig getifaddr en0 2>/dev/null || echo '无 en0 地址')"
echo "  （iPhone 必须与 Mac 在同一网段；Mac 走有线、iPhone 走 Wi-Fi 也可以，"
echo "    但要是同一个路由器下的同一子网）"
