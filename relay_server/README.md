# LanHub Relay Server (`lanhub_relay`)

轻量零信任加密中继服务端，用于让不同局域网 / 4G·5G 下的 LanHub 设备互通（设备发现、6 位 PIN 配对、剪贴板、传图、状态同步、远程控制）。

- **零依赖单文件**：纯 C++20 编译，不依赖数据库或第三方库。
- **零信任端到端加密**：服务端仅转发 ChaCha20-Poly1305 AEAD 密文隧道，**无法解密**任何剪贴板、图片、画面或键鼠内容。
- **内置防爆破与 DoS 防护**：
  - 默认强制 `--token`（HMAC-SHA256 挑战认证，密码永不明文传输）；
  - 滑动窗口防爆破：5 分钟内鉴权失败 / 扫描探测达到 5 次 → 阶梯封禁源 IP（30 分钟 → 3 小时 → 24 小时），并延迟 300ms 拖慢暴力脚本；
  - `/24` 网段连坐：同一 `/24` 段内 ≥3 个不同 IP 被封 → 自动封禁整个 `/24` 网段；
  - `device_id` 黑名单：同一设备 ID 换 IP 撞库同样触发封禁；
  - 并发与频率限制：单 IP 最多 16 并发 / 每秒最多 10 次新建连接 / 全局最多 256 并发 / 4 秒首包超时 / 闲置 30 分钟隧道自动回收；
  - 支持 `--ban-file` 黑名单持久化与 `fail2ban` 标准审计日志。

## 1. 快速启动（推荐换用随机高位端口 + 强口令）

```bash
chmod +x lanhub-relay-linux-amd64
./lanhub-relay-linux-amd64 \
  --port 41927 \
  --token "请换成16位以上随机强口令" \
  --ban-threshold 5 \
  --ban-minutes 30 \
  --ban-file /var/lib/lanhub-relay/banlist.txt
```

放行防火墙端口（以 UFW 为例）：
```bash
sudo ufw allow 41927/tcp
```

## 2. 后台常驻运行（systemd）

```bash
sudo mkdir -p /var/lib/lanhub-relay
sudo mv lanhub-relay-linux-amd64 /usr/local/bin/lanhub-relay
sudo tee /etc/systemd/system/lanhub-relay.service > /dev/null << 'EOF'
[Unit]
Description=LanHub Zero-Trust Relay Server
After=network.target

[Service]
ExecStart=/usr/local/bin/lanhub-relay --port 41927 --token YOUR_STRONG_SECRET_TOKEN --ban-file /var/lib/lanhub-relay/banlist.txt
Restart=always
RestartSec=3

[Install]
WantedBy=multi-user.target
EOF

sudo systemctl daemon-reload
sudo systemctl enable --now lanhub-relay
sudo journalctl -u lanhub-relay -f
```

## 3. 可选：对接 Linux `fail2ban`（内核层直接丢包）

`/etc/fail2ban/filter.d/lanhub-relay.conf`：
```ini
[Definition]
failregex = \[AUTH_FAIL\] ip=<HOST>
            \[BAN_IP\] ip=<HOST>
ignoreregex =
```

`/etc/fail2ban/jail.d/lanhub-relay.local`：
```ini
[lanhub-relay]
enabled = true
backend = systemd
journalmatch = _SYSTEMD_UNIT=lanhub-relay.service
maxretry = 5
findtime = 300
bantime = 3600
```

## 4. 客户端配置

在任意平台的 LanHub 顶部点击 **「中继服务器」**：
- **服务器 IP / 域名**：你的公网服务器 IP
- **端口**：与服务端 `--port` 一致（如 `41927`）
- **接入密钥 (Token)**：与服务端 `--token` 一致

保存后会**在保留局域网直连的同时**额外接入中继服务器；清空 IP 即可恢复纯局域网模式。
