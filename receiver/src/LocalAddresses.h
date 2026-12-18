#pragma once

#include <QList>
#include <QString>

// 本机一个可用的 IPv4 地址。
struct LocalAddress {
    QString interfaceName;  // en0 / en4 ...
    QString ip;             // 192.168.1.20
    bool preferred = false; // Wi-Fi / 有线等物理网卡，false 表示 VPN / 隧道
};

// 枚举本机可用的 IPv4 地址，供发送端连接。
//
// 过滤 loopback、未启用接口和 IPv4 link-local (169.254.x.x)；
// 虚拟隧道（utun / ppp / awdl 等）标记为 preferred=false 并排在后面。
// 结果按「局域网优先」排序：192.168.* > 10.* > 172.* > 其它 > 隧道。
QList<LocalAddress> localIpv4Addresses();

// 取列表里最适合发送端连接的第一个地址；没有可用地址时返回空字符串。
QString primaryLocalIp(const QList<LocalAddress>& addresses);
