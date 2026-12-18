#include "LocalAddresses.h"

#include <QAbstractSocket>
#include <QHostAddress>
#include <QNetworkInterface>

#include <algorithm>

namespace {

bool isTunnelName(const QString& name) {
    static const char* kPrefixes[] = {"utun", "ppp", "awdl", "llw", "tun", "tap",
                                      "ipsec", "gif", "stf", "zt", "lo"};
    for (const char* prefix : kPrefixes) {
        if (name.startsWith(QLatin1String(prefix), Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

int priorityOf(const LocalAddress& a) {
    if (!a.preferred) {
        return 100;
    }
    if (a.ip.startsWith("192.168.")) {
        return 0;
    }
    if (a.ip.startsWith("10.")) {
        return 1;
    }
    if (a.ip.startsWith("172.")) {
        return 2;
    }
    return 3;
}

}  // namespace

QList<LocalAddress> localIpv4Addresses() {
    QList<LocalAddress> out;
    const auto interfaces = QNetworkInterface::allInterfaces();
    for (const QNetworkInterface& iface : interfaces) {
        const QNetworkInterface::InterfaceFlags flags = iface.flags();
        if (!(flags & QNetworkInterface::IsUp) || !(flags & QNetworkInterface::IsRunning)) {
            continue;
        }
        if (flags & QNetworkInterface::IsLoopBack) {
            continue;
        }
        const QString name = iface.name();
        for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
            const QHostAddress addr = entry.ip();
            if (addr.protocol() != QAbstractSocket::IPv4Protocol) {
                continue;
            }
            const QString ip = addr.toString();
            if (ip.startsWith("169.254.")) {  // link-local，发送端连不上
                continue;
            }
            LocalAddress a;
            a.interfaceName = name;
            a.ip = ip;
            a.preferred = !isTunnelName(name);
            out.append(a);
        }
    }
    std::sort(out.begin(), out.end(), [](const LocalAddress& a, const LocalAddress& b) {
        const int pa = priorityOf(a);
        const int pb = priorityOf(b);
        if (pa != pb) {
            return pa < pb;
        }
        return a.ip < b.ip;
    });
    return out;
}

QString primaryLocalIp(const QList<LocalAddress>& addresses) {
    return addresses.isEmpty() ? QString() : addresses.first().ip;
}
