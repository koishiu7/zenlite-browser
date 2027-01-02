# ZenLite Browser

极致省内存的跨平台原生浏览器（**Linux + Windows**），使用纯 **C++20** 编写，零 Electron / 零臃肿运行时，融合 **Zen Browser**（垂直侧边栏、Essentials 固定磁贴、工作区、分屏双开 Split View、`Ctrl+K` 命令面板、单侧边栏紧凑模式）与 **Chrome**（单击全选 + 一键清空地址栏、智能联想补全、悬浮密码保存提示、加密密码库、页内查找浮条）的视觉与交互体验。

- **Linux 原生端**（`src/`）：C++20 + **GTK4 + WebKitGTK 6.0 + OpenSSL AES-256-GCM**
- **Windows 原生端**（`windows/`）：C++20 + **Win32 + Direct2D / DirectWrite + WebView2**（Win11 无边框圆角 Mica 外观）
- **跨平台共享内核**（`core/`）：统一内存看门狗策略（`memory_policy`）、原子持久化存储（`storage`）、Ghost 历史栈（`tab_model`）、安全下载文件名清洗与智能 URL 解析（`utils`）

---

## 核心特性

### 1. Zen Browser 生产力体验（Linux / Windows 双端对齐）
- **Split View 分屏双开 (`Ctrl+Alt+S`)**：任意两个网页同屏并排浏览，支持拖拽分割线调整比例、点击侧边栏分屏标签秒切焦点，或通过右键菜单 / `Ctrl+K` + `Shift+Enter` 直接分屏打开。
- **`Ctrl+K` Quick Switcher 命令面板**：跨全部工作区模糊检索已打开标签（MRU 优先）、书签与历史记录，键盘上下键选择、`Enter` 跳转、`Shift+Enter` 分屏打开。
- **高效地址栏交互**：单击地址栏自动全选、尾部一键清空 `(×)` 按钮、`Ctrl+Backspace` 清空整行；智能识别 `localhost` / `127.x` / `192.168.x` / `10.x` / `172.16–31.x` / `[::1]` 与 `host:port` 局域网服务。
- **工作区 + Essentials + MRU 切页**：`Alt+1/2/3` 秒切工作区（工作 / 开发 / 专注），`Ctrl+Tab` 按最近使用（MRU）顺序在高频标签间瞬切，侧边栏支持单侧边栏纯 Zen 模式与隐藏紧凑模式（`Ctrl+B`）。
- **轻量 UserScript 注入目录（兼容 Tampermonkey 头部）**：将任意 `*.js` 放入 `~/.config/zenlite/userscripts/`（Windows 为 `%APPDATA%\ZenLite\userscripts\`），自动解析 `@name` / `@match` / `@include` / `@exclude` / `@run-at` 按域名注入，支持在设置菜单一键重载与打开目录。
- **无痕隐私窗口 (`Ctrl+Shift+N` / `--incognito`) + 站点权限弹窗 + 下载记录 (`Ctrl+J`)**：
  - Linux 无痕模式使用原生 `webkit_network_session_new_ephemeral()` 零落盘会话，Windows 使用 WebView2 `IsInPrivateModeEnabled` + 退出自动清理临时配置。
  - 访问麦克风、摄像头、桌面通知、地理位置、剪贴板时弹出明确授权确认。
  - 按 `Ctrl+J` 查看本次下载列表、一键打开文件或打开 `Downloads` 目录。
- **标准化数据导入导出**：支持 Chrome / Firefox / Edge 标准 **Netscape HTML 书签**一键导入导出，以及 Linux 端 Chrome / Edge / Firefox / Bitwarden **CSV 密码**一键加密导入与 `0600` 安全导出。

### 2. 极致省内存架构
- **零引擎原生新标签页 + 按需延迟初始化**：启动仅渲染原生 GTK4 / Direct2D 界面，**不启动任何 WebKit / WebView2 渲染进程**，访问首个网页才按需拉起引擎；Windows 端支持 T3 引擎全停机归零。
- **分级无损休眠与共享内存看门狗（`core/memory_policy`）**：
  - **Linux**：休眠前序列化 `WebKitWebViewSessionState`（保留 Back/Forward 历史），按进程组安全终止 `WebKitWebProcess`，后台休眠标签严格 **0 MB**；通过 `web-process-terminated` 自动恢复崩溃页面；默认配置 `MALLOC_ARENA_MAX=2`、`GSK_RENDERER=cairo`、`WEBKIT_DISABLE_DMABUF_RENDERER=1`、`JSC_useFTLJIT=0`（可传 `--gpu` 开启硬件合成）。
  - **Windows**：三态生命周期 **T0 Active → T1 Frozen（`TrySuspend` 瞬时恢复）→ T2 Discarded（0 MB + Ghost 历史栈与滚动位置恢复）→ T3 引擎停机**，配合 `ProcessFailed` 防黑屏自动恢复。
  - **双端统一看门狗**：后台线程异步采样内存（Linux `/proc/<pid>/smaps_rollup` PSS / Windows `PrivateWorkingSetSize`）与系统内存压力，自动保护活跃标签、分屏标签、正在播放音频的标签与下载中的标签，超预算或系统 OOM 风险时分级回收。
  - **一键深度释放 (`Ctrl+Shift+S`)**：立即休眠所有后台标签、清理内存缓存并归还系统堆页 / 压缩工作集。
- **零卡顿广告与追踪器拦截**：
  - **Linux**：WebKit 原生编译 DFA 内容拦截器（60+ 广告/追踪域名 + `~/.config/zenlite/adblock_custom.json`）+ 零 `MutationObserver` 一次性懒加载脚本。
  - **Windows**：Edge 内置 Tracking Prevention (`STRICT`) + 12 个高频展示广告域名 `WebResourceRequested` 拦截（支持实时开关并立即对已打开标签生效）+ 零 `MutationObserver` 轻量化样式/懒加载注入。

### 3. AES-256-GCM 加密密码保险库（Linux）
- 采用 OpenSSL `EVP_aes_256_gcm` + 随机 96-bit IV + `ZLV2` 头部 AAD 认证，严格 `0600` 原子写入（含目录 `fsync`）至 `~/.local/share/zenlite/vault.enc`。
- 支持升级为 **PBKDF2-HMAC-SHA256（600,000 次迭代）主密码模式**，启用后自动清除明文 `.vault.key`；所有临时明文与注入脚本使用完毕均执行 `OPENSSL_cleanse`，复制密码后 **30 秒自动清空剪贴板**。
- 自动填充脚本隔离运行在独立的 WebKit `zenlite_pwd_world` 中，网页自身 JS 无法探测或伪造桥接消息。

---

## 构建与运行

### Linux（Make 或 CMake）

依赖：`g++` / `clang++`（C++20）、`gtk4`、`webkitgtk-6.0`、`openssl` (`libcrypto`)、`pkg-config`。

```bash
# Arch / CachyOS
sudo pacman -S gtk4 webkitgtk-6.0 openssl pkgconf base-devel

# Ubuntu 24.04 / Debian
sudo apt install build-essential pkg-config cmake libgtk-4-dev libwebkitgtk-6.0-dev libssl-dev
```

```bash
git clone https://github.com/koishiu7/zenlite-browser.git
cd zenlite-browser

# 运行核心单元测试
make test

# 编译主程序
make -j$(nproc)

# 极致省内存模式启动（或 --gpu 开启硬件合成 / --new-instance 独立多开）
./zenlite
```

### Windows（MSVC 2022 + CMake + WebView2 SDK）

> 也可以直接从 [GitHub Releases](https://github.com/koishiu7/zenlite-browser/releases) 下载便携 ZIP 包（`ZenLite.exe`）。

```powershell
nuget install Microsoft.Web.WebView2 -OutputDirectory packages
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
.\build\Release\ZenLite.exe
```

支持命令行参数：`--new-instance`（临时隔离多开窗口）、`--profile=<name>`（独立持久配置档案）。

---

## 快捷键一览

| 快捷键 | 功能 |
| :--- | :--- |
| `Ctrl + K` / `Alt + Q` | 打开 **Quick Switcher** 命令面板（`Shift+Enter` 分屏打开） |
| `Ctrl + Alt + S` | 开启 / 退出 **Split View 分屏双开** |
| `Alt + 1 / 2 / 3` | 秒切工作区（工作 / 开发 / 专注） |
| `Ctrl + Tab` / `Ctrl + Shift + Tab` | 按最近使用（MRU）切换标签 / 反向切换 |
| `Ctrl + T` / `Ctrl + W` / `Ctrl + Shift + T` | 新建标签 / 关闭标签 / 恢复刚关闭标签 |
| `Ctrl + N` / `Ctrl + Shift + N` | 新建独立窗口 / **新建无痕隐私窗口** |
| `Ctrl + J` | 打开下载记录与 `Downloads` 目录 |
| `Ctrl + L` / `Alt + D` | 聚焦并全选地址栏 |
| `Ctrl + Backspace`（地址栏内） | 一键清空整行网址 |
| `Ctrl + B` / `Ctrl + Alt + C` | 切换 Zen 侧边栏（紧凑模式） |
| `Ctrl + Shift + S` | 一键休眠后台标签并深度释放内存 |
| `Ctrl + 1..9` | 跳转到第 N 个标签（按侧边栏视觉顺序） |
| `Ctrl + F` / `Ctrl + D` / `Ctrl + R` | 页内查找 / 收藏当前页 / 刷新页面 |
| `Ctrl + +/-/0` | 页面缩放 / 重置缩放 |
| `Alt + Left` / `Alt + Right` | 后退 / 前进 |
| `F11` / `F12`（`Ctrl + Shift + I`） | 全屏 / 开发者工具 |
