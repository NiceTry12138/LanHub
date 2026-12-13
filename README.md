# LanHub

纯局域网跨设备互联工具（仅前台按需运行），采用 **C++20 Core (`X25519 + HKDF-SHA256 + ChaCha20-Poly1305` 端到端加密) + 六端原生 UI + GitHub Actions 自动发布**。

## 支持平台与产物

每次推送到 `main` 自动递增版本号（`+1`）并发布至 GitHub Releases：

| 平台 | 技术栈 | Release 产物 | 说明 |
| :--- | :--- | :--- | :--- |
| **macOS** | SwiftUI + C++20 (`SwiftPM`) | `LanHub-macOS-vX.Y.Z.zip` | 含 `AppIcon.icns`，解压即用 |
| **Android / HarmonyOS 2-4** | Kotlin Jetpack Compose + CMake JNI | `LanHub-Android-vX.Y.Z.apk` | 直接安装；支持电量/网速/通知数/通知摘要 |
| **Windows** | .NET 8 WPF + `lanhub_core.dll` (MSVC) | `LanHub-Windows-x64-vX.Y.Z.zip` | 自包含免安装，含 `LanHub.ico` |
| **Linux** | C++20 + GTK3 (`CMake`) | `LanHub-Linux-amd64-vX.Y.Z.deb` / `.tar.gz` | 含 `.desktop` 启动器与图标 |
| **iOS** | SwiftUI + C++20 (`XcodeGen`) | `LanHub-iOS-unsigned-vX.Y.Z.ipa` | 未签名 IPA（可用 Sideloadly/AltStore/Xcode 签名安装） |
| **HarmonyOS NEXT (5+)** | ArkTS / ArkUI + NAPI + C++20 | `LanHub-HarmonyOS-unsigned-vX.Y.Z.hap` | 未签名 HAP（可用 DevEco Studio / AGC 调试证书签名 + `hdc install`） |

## 核心功能

* **局域网发现**：UDP 组播 + 广播 + 活跃 IPv4 网卡定向子网广播，打开即上线、关闭即下线。
* **6 位 PIN 双向配对 + 端到端加密**：X25519 + HKDF-SHA256 + ChaCha20-Poly1305 AEAD，配对绑定双方静态公钥指纹防 MITM，持久化信任。
* **设备状态 & 消息通知**：实时电量、充电状态、上下行网速、Android 未读通知数与活跃通知摘要。
* **剪贴板共享**：文字 + 截图/图片双向同步，带 SHA-256 防回环与会话历史。
* **原图互传**：加密通道 128 KB 分块流式传输、进度条、SHA-256 校验、缩略图预览与保存到相册/本地目录。
