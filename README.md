# ZenLite Browser

极致省内存的 Linux 原生浏览器，使用 **C++20 + GTK4 + WebKitGTK 6.0 + OpenSSL AES-256-GCM** 编写，融合 **Zen Browser**（垂直侧边栏、Essentials 固定磁贴、工作区、圆角浮动视口、单侧边栏紧凑模式）与 **Chrome**（胶囊地址栏、智能联想补全、悬浮密码保存提示、加密密码库、页内查找浮条）的视觉与交互体验。

## 极致省内存架构

1. **零 WebKit 原生 GTK4 新标签页 + 延迟引擎初始化（Lazy WebKit Init）**：
   - 新标签页完全采用原生 GTK4 控件渲染，**不启动任何 `WebKitWebProcess` 与 `WebKitNetworkProcess`**。
   - 只有真正打开第一个网页 URL 时才按需初始化 WebKit 引擎，关闭或切换回新标签页后立刻释放对应 Web 进程。
2. **真·零内存无损标签休眠（Lossless Zero-RAM Tab Hibernation）**：
   - 休眠后台标签前序列化 `WebKitWebViewSessionState`（仅约 1–4 KB，完整保留 Back/Forward 历史栈），再安全终止独立 `WebKitWebProcess` 并销毁 `WebKitWebView`，**休眠标签 Web 内存占用严格为 0 MB**；对 `related-view` 弹窗标签按进程组引用计数安全释放，绝不误杀共享进程的活跃标签。
   - **系统 OOM & PSS 双重看门狗**：后台线程异步采样 `/proc/<pid>/smaps_rollup` 与 `/proc/meminfo`（零 UI 主线程卡顿）；当浏览器总 PSS 超过档位预算（极致 280 MB / 均衡 520 MB / 流畅 900 MB）或系统内存占用 ≥ 88% / 可用 < 512 MB 时，自动休眠后台标签并清空内存缓存。
   - **活跃标签预算（LRU 自动驱逐）** + **空闲自动休眠** + **切换工作区自动休眠** + **重启会话零内存恢复**（原子写入防 OOM 丢会话）。
   - **一键深度释放 (`Ctrl+Shift+S`)**：同时休眠全部后台标签、清空 `WEBKIT_WEBSITE_DATA_MEMORY_CACHE` 并调用 `malloc_trim(0)` 归还堆页给内核。
3. **WebKit 内核压制 + 原生编译广告拦截 + 后台节能脚本**：
   - 极严 `WebKitMemoryPressureSettings`（WebProcess 128 MB / NetworkProcess 48 MB 软上限，5s 主动回收）、`WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER`、禁用 `enable-page-cache`。
   - 默认启用 `MALLOC_ARENA_MAX=2`、`GSK_RENDERER=cairo`、`WEBKIT_DISABLE_DMABUF_RENDERER=1`、`JSC_useFTLJIT=0`（如需 GPU/Vulkan 硬件合成，传 `--gpu` 启动）。
   - 原生编译 61 条 DFA 广告与追踪器拦截规则（支持 `~/.config/zenlite/adblock_custom.json` 自定义规则）+ 轻量级 SPA 节能脚本（初始及动态插入 `<img>` 懒加载、`video` `preload="metadata"` 及后台静音视频自动暂停）。

## 加密自动密码保存与填充

- **AES-256-GCM 本地加密保险库（`ZLV2` + AAD 头部认证）**：
  - 使用 OpenSSL `EVP_aes_256_gcm` + 随机 96-bit IV + 头部 AAD 认证加密存储于 `~/.local/share/zenlite/vault.enc`（POSIX 权限严格 `0600`，原子写入；兼容读取旧版 `ZLV1`）。
  - 支持在密码管理器中**启用 PBKDF2-HMAC-SHA256（600,000 次迭代）主密码模式**，启用后自动删除本地明文 `.vault.key`；内存明文销毁前均执行 `OPENSSL_cleanse`，复制密码到剪贴板后 **30 秒自动清空**。
- **隔离脚本世界（Isolated Script World）防窃取**：表单检测与自动填充脚本运行在独立的 WebKit `zenlite_pwd_world` 中，网页自身 JS 无法探测或调用密码桥接接口；原生严格 JSON 词法解析防止字段注入。
- **Chrome 风格自动保存与填充**：
  - 兼容传统 `<form>` 及 React/Vue/SPA 登录页；提交登录时弹出右上角悬浮「保存/更新密码？」卡片（支持编辑账号、明文预览、永不保存此站；也可在设置中开启「静默自动保存」）。
  - 再次访问已保存站点自动填充账号密码；顶栏 `🔑` 密码管理器支持一键填充、复制密码到剪贴板、删除、手动添加。
- **持久化 Cookie 与登录状态**：启用 SQLite 持久化 Cookie（`cookies.sqlite`）与 WebKit 原生凭据存储，重启浏览器不掉登录。

## 构建与运行

### 依赖

- C++20 编译器（`g++` 或 `clang++`）
- `gtk4`
- `webkitgtk-6.0`
- `openssl` (`libcrypto`)
- `pkg-config`

Arch / CachyOS 安装依赖：

```bash
sudo pacman -S gtk4 webkitgtk-6.0 openssl pkgconf base-devel
```

Ubuntu 24.04 / Debian 安装依赖：

```bash
sudo apt install build-essential pkg-config libgtk-4-dev libwebkitgtk-6.0-dev libssl-dev
```

### 编译、测试与启动

```bash
git clone https://github.com/koishiu7/zenlite-browser.git
cd zenlite-browser

# 运行核心安全与存储单元测试
make test

# 编译主程序
make -j$(nproc)

# 极致省内存模式启动
./zenlite

# 如需开启 GPU/Vulkan 硬件合成
./zenlite --gpu

# 开启独立多开实例
./zenlite --new-instance
```

## 快捷键

| 快捷键 | 功能 |
| :--- | :--- |
| `Ctrl + T` | 新建标签页（原生零 WebKit） |
| `Ctrl + W` | 关闭当前标签页 |
| `Ctrl + Shift + T` | 恢复最近关闭的标签页 |
| `Ctrl + L` / `Alt + D` | 聚焦地址栏 |
| `Ctrl + B` / `Ctrl + Alt + C` | 切换 Zen 侧边栏（紧凑模式） |
| `Ctrl + Shift + S` | 一键休眠所有后台标签并深度释放内存 |
| `Ctrl + Tab` / `Ctrl + Shift + Tab` | 切换标签页 |
| `Ctrl + 1..9` | 跳转到第 N 个标签页（按侧边栏视觉顺序） |
| `Ctrl + F` | 页内查找 |
| `Ctrl + D` | 收藏 / 取消收藏 |
| `Ctrl + R` / `F5` | 刷新页面 |
| `Alt + Left` / `Alt + Right` | 后退 / 前进 |
| `F11` / `F12` | 全屏 / Web 开发者工具 |
