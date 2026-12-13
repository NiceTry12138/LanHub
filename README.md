# LanHub

纯局域网跨设备互联工具（仅前台按需运行），采用 **C++20 Core + 原生 UI（macOS SwiftUI / Android Kotlin Jetpack Compose）+ GitHub Actions 多端构建**。

## 目录结构

* `cpp_core/` — 纯 C++20 跨平台核心库（C ABI: `include/lanhub/lanhub.h`），含局域网发现、SHA-256 / HMAC-SHA256、6 位 PIN 双向认证状态机及单元测试。
* `apps/macos/` — macOS 原生 SwiftUI 客户端（`Package.swift` 直接编译 `cpp_core` + `LanHubMac`）。
* `apps/android/` — Android 原生 Kotlin + Jetpack Compose + CMake JNI 客户端（含 `MulticastLock`、`TrafficStats`、`NotificationListenerService` 及内置调试日志页）。
* `.github/workflows/build.yml` — 云端自动编译 C++ 单测、Android Debug APK 与 macOS `.app` 安装包。

## 本地运行（macOS）

无需安装 Flutter、Rust 或 Android Studio，在 `lan_hub` 目录直接运行：

```bash
swift run LanHubMac
```

运行 C++ Core 单元测试：

```bash
clang++ -std=c++20 -Wall -Wextra -Wpedantic \
  -Icpp_core/include -Icpp_core/src \
  cpp_core/src/crypto.cpp cpp_core/src/discovery.cpp \
  cpp_core/src/engine.cpp cpp_core/src/lanhub_c_api.cpp \
  cpp_core/tests/test_core.cpp -o /tmp/lanhub_tests && /tmp/lanhub_tests
```

## 云端编译 Android APK（GitHub Actions）

将 `lan_hub/` 初始化为 Git 仓库并推送到 GitHub 后：
1. 打开仓库 **Actions** 页面，等待 **Build LanHub** 工作流完成。
2. 在产物（Artifacts）中下载 **`lanhub-android-debug-apk`** 并安装到 Android 手机。
3. 同时打开 macOS 与 Android 端（同一 Wi-Fi 下），即可在「设备」列表看到彼此实时上下线；若遇到局域网路由问题，可在 Android 的「日志」Tab 直接查看并复制运行日志。
