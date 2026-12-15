# LanHub Relay Server (`lanhub_relay`)

轻量零信任加密中继服务端，用于让不同局域网 / 4G·5G 下的 LanHub 设备互通（设备发现、6 位 PIN 配对、剪贴板、传图、状态同步、远程控制）。

- **零依赖单文件**：纯 C++20 编译，不依赖数据库或第三方库。
- **零信任端到端加密**：服务端仅转发 ChaCha20-Poly1305 AEAD 密文隧道，**无法解密**任何剪贴板、图片、画面或键鼠内容。
- **局域网直连优先**：客户端配置本中继服务器后，同局域网设备依然优先走 LAN 直连，不消耗服务器带宽。

## 1. 快速启动（推荐直接下载 Release 二进制）

从 GitHub Release 下载 `lanhub-relay-linux-amd64`（或 `lanhub-relay-linux-arm64`）到服务器：

```bash
chmod +x lanhub-relay-linux-amd64
./lanhub-relay-linux-amd64 --port 53320 --token 你的自定义口令
```

放行防火墙端口（以 UFW / firewalld / 云安全组为例）：
```bash
sudo ufw allow 53320/tcp
```

## 2. 后台常驻运行（systemd）

```bash
sudo mv lanhub-relay-linux-amd64 /usr/local/bin/lanhub-relay
sudo tee /etc/systemd/system/lanhub-relay.service > /dev/null << 'EOF'
[Unit]
Description=LanHub Zero-Trust Relay Server
After=network.target

[Service]
ExecStart=/usr/local/bin/lanhub-relay --port 53320 --token YOUR_SECRET_TOKEN
Restart=always
RestartSec=3

[Install]
WantedBy=multi-user.target
EOF

sudo systemctl daemon-reload
sudo systemctl enable --now lanhub-relay
sudo systemctl status lanhub-relay
```

## 3. 客户端配置

在任意平台的 LanHub 顶部点击 **「中继服务器」**：
- **服务器 IP / 域名**：你的公网服务器 IP（如 `1.2.3.4`）
- **端口**：`53320`
- **接入密钥 (Token)**：与服务端 `--token` 一致

保存后会立即在**保留局域网直连**的同时接入中继服务器；清空 IP 即可恢复纯局域网模式。
