# ZenLite Browser

极致省内存的 Linux 原生浏览器，使用 **C++20 + GTK4 + WebKitGTK 6.0 + OpenSSL AES-256-GCM** 编写，融合 **Zen Browser**（垂直侧边栏、Essentials 固定磁贴、工作区、圆角浮动视口、单侧边栏紧凑模式）与 **Chrome**（胶囊地址栏、智能联想补全、悬浮密码保存提示、加密密码库、页内查找浮条）的视觉与交互体验。

## 极致省内存架构

1. **零 WebKit 原生 GTK4 新标签页 + 延迟引擎初始化（Lazy WebKit Init）**：
   - 新标签页完全采用原生 GTK4 控件渲染，**不启动任何 `WebKitWebProcess` 与 `WebKitNetworkProcess`**。
   - 只有真正打开第一个网页 URL 时才按需初始化 WebKit 引擎，关闭或切换回新标签页后立刻释放对应 Web 进程。
2. **真·零内存标签休眠（True Tab Hibernation）**：
   - 休眠后台标签时直接终止其 `WebKitWebProcess` 并销毁 `WebKitWebView`，仅保留标题/URL/缩放/Favicon 元数据（< 1 KB），**休眠标签 Web 内存占用严格为 0 MB**。
   - **活跃标签预算（LRU 自动驱逐）** + **空闲自动休眠** + **切换工作区自动休眠** + **重启会话零内存恢复**（重启恢复所有标签页，后台标签默认以 0 MB 休眠态恢复）。
   - **一键深度释放 (`Ctrl+Shift+S`)**：同时休眠全部后台标签、清空 `WEBKIT_WEBSITE_DATA_MEMORY_CACHE` 并调用 `malloc_trim(0)` 归还堆页给内核。
3. **WebKit 内核压制 + 原生编译广告拦截 + 后台节能脚本**：
   - 极严 `WebKitMemoryPressureSettings`（WebProcess 128 MB / NetworkProcess 48 MB 软上限，5s 主动回收）、`WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER`、禁用 `enable-page-cache`。
   - 默认启用 `MALLOC_ARENA_MAX=2`、`GSK_RENDERER=cairo`、`WEBKIT_DISABLE_DMABUF_RENDERER=1`、`JSC_useFTLJIT=0`（如需 GPU/Vulkan 硬件合成，传 `--gpu` 启动）。
   - 原生编译 DFA 广告与追踪器拦截器 + 轻量级 Eco 节能脚本（图片懒加载 `loading="lazy"` + 后台静音视频自动暂停）。

## 加密自动密码保存与填充

- **AES-256-GCM 本地加密保险库**：密码使用 OpenSSL `EVP_aes_256_gcm` + 随机 96-bit IV 加密存储于 `~/.local/share/zenlite/vault.enc`（密钥 `~/.local/share/zenlite/.vault.key`），POSIX 权限严格 `0600`，原子写入。
- **隔离脚本世界（Isolated Script World）防窃取**：表单检测与自动填充脚本运行在独立的 WebKit `zenlite_pwd_world` 中，网页自身 JS 无法探测或调用密码桥接接口。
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

### 编译与启动

```bash
git clone https://github.com/koishiu7/zenlite-browser.git
cd zenlite-browser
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
| `Ctrl + 1..9` | 跳转到第 N 个标签页 |
| `Ctrl + F` | 页内查找 |
| `Ctrl + D` | 收藏 / 取消收藏 |
| `Ctrl + R` / `F5` | 刷新页面 |
| `Alt + Left` / `Alt + Right` | 后退 / 前进 |
| `F11` / `F12` | 全屏 / Web 开发者工具 |
