import SwiftUI

/// 容器 App 的界面。
///
/// 它**不负责投屏** —— 采集和发送全在广播扩展里，由系统控制中心启动。
/// 这个 App 做三件事：发现/填写接收端地址、告诉用户怎么启动广播、看当前网络上有谁在等投屏。
///
/// 这么设计不是偷懒，是 ReplayKit 的硬约束：只有系统的录屏入口
/// 才能启动 broadcast upload extension，App 自己没法直接拉起它。
struct ContentView: View {

    @State private var host: String = ""
    @State private var port: String = String(SharedConfig.defaultPort)
    @State private var savedTip: String?

    @State private var discovery = ReceiverDiscovery()
    @State private var foundReceivers: [ReceiverDiscovery.Receiver] = []
    @State private var isSearching = false
    @State private var discoveryMessage: String?

    var body: some View {
        NavigationView {
            Form {
                Section {
                    if isSearching {
                        HStack {
                            ProgressView()
                            Text("正在搜索同一网络上的接收端…")
                                .foregroundColor(.secondary)
                        }
                    } else if foundReceivers.isEmpty {
                        Text("没有发现接收端")
                            .foregroundColor(.secondary)
                    } else {
                        ForEach(Array(foundReceivers.enumerated()), id: \.offset) { _, receiver in
                            Button {
                                select(receiver)
                            } label: {
                                HStack {
                                    Image(systemName: "desktopcomputer")
                                    Text(receiver.name)
                                    Spacer()
                                }
                            }
                        }
                    }
                    if let message = discoveryMessage {
                        Text(message)
                            .font(.footnote)
                            .foregroundColor(.secondary)
                    }
                } header: {
                    Text("自动发现")
                } footer: {
                    Text("电脑上的接收端启动后会自动广播；点一个即可连接，不用手填 IP。")
                }

                Section {
                    TextField("电脑的 IP，例如 192.168.1.10", text: $host)
                        .keyboardType(.numbersAndPunctuation)
                        .autocapitalization(.none)
                        .disableAutocorrection(true)

                    TextField("端口", text: $port)
                        .keyboardType(.numberPad)
                } header: {
                    Text("接收端地址（手动，可选）")
                } footer: {
                    Text("自动发现失败时可以填这个。两台设备要在同一个网络里。")
                }

                Section {
                    Button(action: save) {
                        Text("保存")
                            .frame(maxWidth: .infinity)
                    }
                    if let tip = savedTip {
                        Text(tip)
                            .font(.footnote)
                            .foregroundColor(.green)
                    }
                }

                Section {
                    StepRow(index: 1, text: "在电脑上启动接收端程序")
                    StepRow(index: 2, text: "在上方「自动发现」里看到电脑，或在下面填地址并保存")
                    StepRow(index: 3, text: "从屏幕右上角下拉出控制中心")
                    StepRow(index: 4, text: "长按「屏幕录制」按钮")
                    StepRow(index: 5, text: "在列表里选「投屏」，然后点「开始直播」")
                } header: {
                    Text("怎么开始投屏")
                } footer: {
                    Text("停止：点屏幕顶部的红色状态栏，或再进一次控制中心点「停止」。")
                }

                Section {
                    Text("这一版不传声音，也不支持触控回传。")
                        .font(.footnote)
                        .foregroundColor(.secondary)
                }
            }
            .navigationTitle("投屏")
            .onAppear {
                loadSaved()
                refreshReceivers()
            }
        }
        .navigationViewStyle(.stack)
    }

    private func loadSaved() {
        let values = SharedConfig.load()
        host = values.host ?? ""
        port = String(values.port)
    }

    private func refreshReceivers() {
        discovery.stop()
        foundReceivers = []
        discoveryMessage = nil
        isSearching = true
        discovery.start(timeout: 2.0,
                        onFound: { receiver in
                            DispatchQueue.main.async {
                                foundReceivers = [receiver]
                                isSearching = false
                            }
                        },
                        onTimeout: {
                            DispatchQueue.main.async {
                                isSearching = false
                            }
                        },
                        onError: { message in
                            DispatchQueue.main.async {
                                discoveryMessage = message
                                isSearching = false
                            }
                        })
    }

    private func select(_ receiver: ReceiverDiscovery.Receiver) {
        // Bonjour 搜到的实例名长这样："TouPing My-MacBook-Pro.local"
        // 把主机名部分存进配置（扩展回退时用），实际连接走 endpoint。
        let name = receiver.name
        if let range = name.range(of: "TouPing ") {
            let hostPart = String(name[range.upperBound...])
            host = hostPart
        }
        save()
    }

    private func save() {
        let trimmedHost = host.trimmingCharacters(in: .whitespacesAndNewlines)
        let portValue = UInt16(port.trimmingCharacters(in: .whitespaces)) ?? SharedConfig.defaultPort

        SharedConfig.save(host: trimmedHost, port: portValue)
        host = trimmedHost
        port = String(portValue)
        savedTip = trimmedHost.isEmpty
            ? "已清空。现在完全靠自动发现。"
            : "已保存。现在可以从控制中心开始投屏。"

        // 提示 3 秒后自动消失，免得用户以为按钮坏了
        DispatchQueue.main.asyncAfter(deadline: .now() + 3) {
            savedTip = nil
        }
    }
}

private struct StepRow: View {
    let index: Int
    let text: String

    var body: some View {
        HStack(alignment: .top, spacing: 10) {
            Text("\(index)")
                .font(.caption.bold())
                .foregroundColor(.white)
                .frame(width: 20, height: 20)
                .background(Circle().fill(Color.accentColor))
            Text(text)
                .fixedSize(horizontal: false, vertical: true)
        }
    }
}
