# BiliMusic 完整安装教程

适用于 **iPod nano 7（第七代）**，通过 **NanoApps + NanoNET + BT PAN** 安装 BiliMusic。

- 适用版本：**BiliMusic v0.3.5（构建 112）**
- 文档日期：2027-01-01
- 适用电脑：Windows（iTunes / Apple Devices）或 macOS（Finder）

> **安装风险与免责声明**
>
> 本项目及安装教程为第三方非官方内容，按“现状”提供，不作任何明示或暗示的担保。刷写 NanoApps 固件、安装自制 App、使用 NanoNET / BT PAN 蓝牙网络共享或对 iPod 进行任何操作，均可能导致数据丢失、设备损坏或无法开机、保修失效、蓝牙或其他功能异常、账号风控或登录受限等风险。
>
> 请在操作前自行备份数据，并确认设备型号、固件版本和安装步骤；你应自行判断并承担全部风险。在适用法律允许的最大范围内，项目作者及贡献者对因安装、使用或无法使用本项目或本教程造成的任何直接或间接损失概不负责。若不同意上述内容，请勿安装或使用。
>
> **操作前注意**：开始前请备份 iPod 中可读出的内容，确保电量充足，并使用直连电脑的 USB 数据线。刷写 NanoApps 固件时不要中途拔线、关闭电脑端软件或让电脑休眠。
>
> 本教程为第三方非官方项目的安装说明，与 Apple、哔哩哔哩均无关联。

## 目录

1. [安装前准备](#1-安装前准备)
2. [安装 NanoApps 固件](#2-安装-nanoapps-固件已经装好可跳过)
3. [安装 NanoNET 服务与 BT PAN](#3-安装-nanonet-服务与-bt-pan)
4. [安装 BiliMusic](#4-安装-bilimusic)
5. [配置蓝牙 PAN 联网](#5-配置蓝牙-pan-联网)
6. [首次启动、登录和试播](#6-首次启动登录和试播)
7. [更新和卸载](#7-更新和卸载)
8. [常见问题](#8-常见问题)
9. [文件校验](#9-文件校验可选)

---

## 1. 安装前准备

### 1.1 硬件和账号

你需要：

- **iPod nano 7（第七代）**，16 GB，Lightning 接口，型号通常为 A1446。
- 电脑：
  - Windows：iTunes 或 Apple Devices；
  - macOS：Finder。
- 手机或电脑，支持 **蓝牙 PAN / NAP 网络共享**。
  - NanoNET 官方主要测试的是 **Android 手机蓝牙网络共享**。
  - macOS 的蓝牙互联网共享理论上可用，但需自行确认。
  - iPhone 未在 NanoNET 官方测试范围内，不建议作为首选。
- 手机能正常上网（移动数据或 Wi‑Fi 均可）。
- B 站账号，用于 App 内扫码登录。
- 可用 USB 数据线，建议直接连接电脑 USB 口，不要使用不稳定集线器。

### 1.2 需要下载的文件

| 文件 | 用途 | 当前下载地址 |
|---|---|---|
| `BiliMusic.nanoapp.zip` | BiliMusic 安装包，v0.3.5（构建 112） | [下载](https://github.com/kin214king/BiliMusic/releases/download/v0.3.5/BiliMusic.nanoapp.zip) |
| `NanoApps-2012-Model.ipsw` | 2012 款 iPod nano 7 的 NanoApps 固件 | [下载](https://github.com/nfzerox/NanoApps/releases/latest/download/NanoApps-2012-Model.ipsw) |
| `NanoApps-2015-Model.ipsw` | 2015 年中款 iPod nano 7 的 NanoApps 固件 | [下载](https://github.com/nfzerox/NanoApps/releases/latest/download/NanoApps-2015-Model.ipsw) |
| `NanoApps-disk.zip` | NanoApps 主屏 App、运行库和初始数据 | [下载](https://github.com/nfzerox/NanoApps/releases/latest/download/NanoApps-disk.zip) |
| `NanoNET-0.1.2.zip` | NanoNET 服务、BT PAN 设置 App、Net Demo | [下载](https://github.com/NGF-ME/NanoNET/releases/download/v0.1.2/NanoNET-0.1.2.zip) |

各项目发布页：

- [BiliMusic Releases](https://github.com/kin214king/BiliMusic/releases)
- [NanoApps Releases](https://github.com/nfzerox/NanoApps/releases)
- [NanoNET Releases](https://github.com/NGF-ME/NanoNET/releases)

### 1.3 如何区分 2012 款和 2015 款

NanoApps 为两种机型提供了不同的 IPSW：

- **2012 款**：原厂系统通常是 **1.0.x**；配色包括黑色/石板色、银色、蓝色、绿色、黄色、粉色、紫色、红色等。
- **2015 年中款**：原厂系统通常是 **1.1.2**；配色包括深空灰色、银色、金色、粉色、蓝色、红色等。
- 其中**金色是 2015 款较明显的特征**；绿色、黄色、紫色是 2012 款较明显的特征。
- 两款背面型号都可能标为 **A1446**，不能只凭 A1446 区分。

如果不确定机型，先不要混用 IPSW。可以查看“设置 → 通用 → 关于本机”的原始系统版本，或参考 [Apple 机型识别](https://support.apple.com/103823)。

### 1.4 如果已经安装过 NanoApps

如果你的 iPod 已经安装好 NanoApps，并且可以正常运行其他自制 App：

- 不需要重新刷 NanoApps 固件；
- 不需要重新复制 `NanoApps-disk.zip`；
- 直接从 **第 3 步：安装 NanoNET** 开始即可。

为了运行 NanoNET，请确认系统版本为 **1.1.2（39A10023）**。

---

## 2. 安装 NanoApps 固件（已经装好可跳过）

### 2.1 刷入 NanoApps IPSW

1. 用 USB 数据线将 iPod 连接到电脑。
2. 打开：
   - Windows：iTunes 或 Apple Devices；
   - macOS：Finder。
3. 在电脑上选中你的 iPod。
4. 根据你的机型准备对应的 IPSW：
   - 2012 款：`NanoApps-2012-Model.ipsw`
   - 2015 年中款：`NanoApps-2015-Model.ipsw`
5. 按住键盘上的：
   - Windows：**Shift**
   - macOS：**Option**

   同时点击界面中的 **“检查更新”**（Check for Update）。
6. 在弹出的文件选择窗口中，选中下载好的 NanoApps IPSW。
7. 等待刷写完成。期间不要拔线、不要关闭 iTunes/Finder，也不要让电脑休眠。
8. iPod 重启后，继续下一步。

### 2.2 复制 NanoApps 磁盘文件

1. 解压 `NanoApps-disk.zip`。
2. 你会看到以下四个文件夹：

   ```text
   Apps
   Data
   iOS
   Library
   ```

3. 把这 **四个文件夹整体复制到 iPod 磁盘的根目录**。
4. 如果 iPod 中已经存在同名文件夹，请选择 **合并/覆盖**。

   > 如果是在已有 NanoApps 和用户数据的设备上升级，请先备份，避免覆盖自己的数据。

5. 复制完成后，在电脑上 **安全弹出 iPod**，再拔掉 USB 线。
6. 等待 iPod 主屏幕出现 NanoApps 的 App 图标。
7. 如果没有立即出现：
   - 进入 iPod 的“设置”，再返回主屏幕；
   - 或者重启 iPod。

安装完成后，主屏幕上应该能看到 NanoApps 自带的 App，例如计算器、文件、画图等。

---

## 3. 安装 NanoNET 服务与 BT PAN

BiliMusic 不能直接使用 iPod 原厂的网络功能，它需要 NanoNET 提供蓝牙 PAN 网络连接。

### 3.1 复制 NanoNET 文件

1. 解压 `NanoNET-0.1.2.zip`。
2. 把它里面的以下两个文件夹复制到 iPod 磁盘根目录：

   ```text
   Library
   Apps
   ```

3. 与 iPod 里已有的 `Library` 和 `Apps` 合并。
4. 复制后，这些文件夹中应该会多出：

   ```text
   Library\NanoNet\nanonet.hbapp
   Apps\BT PAN.nanoapp
   Apps\Net Demo.nanoapp
   ```

5. 安全弹出 iPod，拔掉 USB 线。
6. **重启一次 iPod**。

重启后，主屏幕应该出现：

- **BT PAN**
- **Net Demo**

> 不需要手动启动 NanoNET 服务。打开 BiliMusic 等联网 App 时，系统会自动加载它。BT PAN 是用于网络配对和查看连接状态的设置 App。

### 3.2 检查固件版本

NanoNET 只支持：

- iPod nano 7；
- **固件 1.1.2（39A10023）**。

检查方式：

```text
设置 → 通用 → 关于本机 → 版本
```

如果不是 1.1.2，请先使用最新 NanoApps 固件重新安装。

---

## 4. 安装 BiliMusic

### 4.1 复制 App 文件夹

1. 解压 `BiliMusic.nanoapp.zip`。
2. 解压后应该得到一个文件夹：

   ```text
   BiliMusic.nanoapp
   ```

   文件夹内部包含：

   ```text
   app.hbapp
   manifest.napp
   icon.bin
   ```

3. 用 USB 将 iPod 连接到电脑。
4. 打开 iPod 磁盘根目录下的：

   ```text
   Apps
   ```

5. 把整个 **`BiliMusic.nanoapp` 文件夹**复制进去。
6. 安全弹出 iPod，拔掉 USB 线。
7. 重启 iPod。

重启后，主屏幕应该会出现 **BiliMusic** 图标。

### 4.2 最终目录结构

安装完成后，相关文件应至少包含：

```text
iPod 磁盘根目录\
├─ Apps\
│  ├─ BiliMusic.nanoapp\
│  │  ├─ app.hbapp
│  │  ├─ manifest.napp
│  │  └─ icon.bin
│  ├─ BT PAN.nanoapp\
│  └─ Net Demo.nanoapp\
├─ Library\
│  └─ NanoNet\
│     └─ nanonet.hbapp
└─ Data\
   └─ BiliMusic\        ← 首次运行后生成
```

### 4.3 常见复制错误

不要复制成下面这样的嵌套结构：

```text
Apps\BiliMusic.nanoapp\BiliMusic.nanoapp\app.hbapp
```

正确结构是：

```text
Apps\BiliMusic.nanoapp\app.hbapp
```

不要把 `.zip` 压缩包直接放进 `Apps`，必须先解压。文件夹名保持 `BiliMusic.nanoapp` 不变。

### 4.4 从旧版本升级

1. 下载新版 `BiliMusic.nanoapp.zip` 并解压。
2. 用新文件夹覆盖 iPod 里的：

   ```text
   Apps\BiliMusic.nanoapp
   ```

3. 安全弹出 iPod，重启。

登录状态、缓存和设置保存在：

```text
\Data\BiliMusic
```

正常覆盖 `Apps\BiliMusic.nanoapp` 不会清除这些数据。

---

## 5. 配置蓝牙 PAN 联网

### 5.1 打开 iPod 蓝牙

在 iPod 上进入：

```text
设置 → 蓝牙 → 打开
```

### 5.2 在手机上打开蓝牙网络共享

以 Android 手机为例：

1. 打开手机蓝牙。
2. 进入“设置 → 热点和网络共享 / 热点与网络共享”。
3. 打开 **“蓝牙网络共享”**。
4. 停留在手机的蓝牙设置页面，让手机保持可被搜索状态。
5. 确保手机本身可以正常上网。

> NanoNET 官方实测以 Android 手机为主。其他支持蓝牙 NAP/PAN 的设备理论上可用，但兼容性可能不同。

### 5.3 在 iPod 上配对手机

1. 打开 iPod 上的 **BT PAN** App。
2. 点击 **Scan**。
3. 在列表中找到你的手机并点击。
4. 手机上会弹出配对确认，点击确认。
5. iPod 会自动确认配对码。
6. 连接成功后，状态会变成绿色并显示：

   ```text
   Online
   ```

   同时还会显示获取到的 IP 地址。

以后可以直接点 **Reconnect**，BiliMusic 一般也会自动重连上一次使用的手机。

### 5.4 蓝牙使用说明

NanoNET 运行期间会占用 iPod 的蓝牙控制器，所以：

- 不能同时使用蓝牙耳机；
- 这是正常现象；
- 如果遇到连接异常，可以重启 iPod 后重新打开 BT PAN。

### 5.5 USB 磁盘模式注意事项

NanoNET 存在一个已知问题：如果 iPod 进入 USB 磁盘模式后，在 NanoNET 仍占用蓝牙控制器的情况下打开 App，iPod 可能卡死。

因此建议：

1. 每次通过 USB 拷贝或更新文件后，先在电脑上 **安全弹出 iPod**；
2. 拔掉 USB 线；
3. **重启一次 iPod**；
4. 再打开 BT PAN、BiliMusic 等需要蓝牙或联网的 App。

不要一边保持 USB 磁盘连接，一边在 iPod 上打开联网 App。

---

## 6. 首次启动、登录和试播

### 6.1 打开 BiliMusic

点击主屏幕上的 **BiliMusic** 图标。

首次打开时：

1. 等待蓝牙网络连接；
2. 等待首页内容加载；
3. 如果提示联网失败，先打开 **BT PAN** 确认状态为 **Online**。

### 6.2 登录 B 站账号

1. 进入 App 的 **“我的”** 页面。
2. 选择扫码登录。
3. 使用手机上的哔哩哔哩 App 扫描 iPod 屏幕上的二维码。
4. 在手机上确认登录。

登录信息会保存在 iPod 的：

```text
\Data\BiliMusic\auth.txt
```

这个文件等同于你的 B 站登录状态，请不要把它发给别人，也不要上传到公开仓库。

### 6.3 试播

1. 回到首页，选择一首普通视频音频播放。
2. 确认能听到声音，并能正常暂停、继续、拖动进度。
3. 测试熄屏后台播放：播放时让 iPod 熄屏，音频应继续播放。

### 6.4 关于无损 FLAC

建议保持这个设置开启：

```text
设置 → 实验性功能 → 自动切换 AAC → 开
```

原因：

- 当前蓝牙 PAN 链路实测约 **30 KB/s**；
- 示例无损曲目需要约 **159 KB/s**；
- 网络不足时，App 会提示 **“网速不足，已切换 AAC”**，并自动改用 AAC 保持流畅；
- 如果关闭“自动切换 AAC”，App 会坚持播放 FLAC，在当前网络下会持续卡顿；
- 也可以先把整首音轨缓存到本地，再尝试本地无损播放，但缓存下载本身仍然受当前网速限制。

---

## 7. 更新和卸载

### 7.1 更新 BiliMusic

1. 下载新版 `BiliMusic.nanoapp.zip` 并解压。
2. 用新文件夹覆盖 iPod 里的：

   ```text
   Apps\BiliMusic.nanoapp
   ```

3. 安全弹出 iPod，重启。

登录状态、缓存和设置保存在 `\Data\BiliMusic`，正常覆盖 App 不会清除这些数据。

### 7.2 更新 NanoNET

1. 解压新版 NanoNET 压缩包。
2. 把新的 `Library` 和 `Apps` 合并复制到 iPod 根目录。
3. 安全弹出后 **重启 iPod**，新服务才会生效。

### 7.3 更新 NanoApps

NanoApps 固件更新请按照其官方 Release 说明操作。升级前先备份数据；如果只是更新普通 App，通常不需要重新刷固件。

### 7.4 卸载 BiliMusic

1. 连接 iPod。
2. 删除：

   ```text
   Apps\BiliMusic.nanoapp
   ```

3. 如果你想连登录状态、缓存和设置一起清除，再删除：

   ```text
   Data\BiliMusic
   ```

4. 安全弹出并重启。

如果其他 App 还需要网络，不要删除 NanoNET 的 `Library\NanoNet` 和 `Apps\BT PAN.nanoapp`。

---

## 8. 常见问题

| 问题 | 可能原因 | 解决方法 |
|---|---|---|
| 主屏幕没有 BiliMusic 图标 | 复制层级错误、未重启 | 检查 `Apps\BiliMusic.nanoapp\app.hbapp` 是否存在；安全弹出后重启 iPod |
| 有 BiliMusic 图标但打不开 | 文件不完整或目录名错误 | 重新解压 Release 压缩包并覆盖；确认文件夹名和三个文件完整 |
| 主屏幕没有 BT PAN | NanoNET 的 `Library`/`Apps` 没复制完整 | 把 NanoNET 压缩包里的 `Library` 和 `Apps` 合并到根目录后重启 |
| BT PAN 一直 Offline | 手机未开启蓝牙网络共享、手机不可见、未配对 | 打开手机蓝牙网络共享，停留在蓝牙页面，重新 Scan 并配对 |
| 扫描不到手机 | 手机不可发现或已配对状态异常 | 在 BT PAN 列表中长按旧设备删除配对，手机端也忽略设备后重新扫描 |
| BT PAN Online，但 BiliMusic 首页无内容 | 手机没有外网、B 站接口失败 | 用手机确认能上网；尝试打开 Net Demo 测试网络 |
| 播放无损非常卡 | 蓝牙 PAN 吞吐不足 | 保持“自动切换 AAC”开启；或完整缓存后再本地播放 |
| 拷贝时提示 I/O 错误 | iPod FAT 文件系统可能损坏 | 先备份数据；Windows 可用管理员终端执行 `chkdsk X: /f`，其中 `X` 是 iPod 盘符；或参考 NanoApps 的文件系统修复说明 |
| 用完电脑后 iPod 卡死 | NanoNET 占用蓝牙期间经过了 USB 磁盘模式 | 每次通过 USB 拷贝文件后先安全弹出、拔线，再重启 iPod，然后打开联网 App |
| 蓝牙耳机不能用了 | NanoNET 占用蓝牙控制器 | BiliMusic 启动时若检测到已连接的蓝牙耳机，会保留耳机而不主动连接 BT PAN；需要联网时在首页点「连接网络」（会占用蓝牙），用完可在设置里重新开关蓝牙恢复耳机 |
| 扫码登录失败 | 网络不稳定或接口风控 | 确认 BT PAN 在线，回到“我的”重新生成二维码后再扫 |
| 安装或升级后仍运行旧版本 | 没有重启或覆盖到了错误目录 | 安全弹出并重启；确认 `Apps\BiliMusic.nanoapp` 中文件时间与大小已更新 |

---

## 9. 文件校验（可选）

BiliMusic v0.3.5 压缩包：

```text
文件：BiliMusic.nanoapp.zip
大小：213,535 字节
SHA-256：378673717B866051DA282834BE6C43950CC5C45C8D41A5BB6476B2E6D5A8AC11
```

压缩包内 `app.hbapp`：

```text
大小：311,108 字节
SHA-256：DCDCF0CCB096585C057D7BC94E46AB06CF0B2BC9C062B8ED941296C7E1E38536
```

Windows PowerShell：

```powershell
Get-FileHash .\BiliMusic.nanoapp.zip -Algorithm SHA256
```

macOS 终端：

```bash
shasum -a 256 BiliMusic.nanoapp.zip
```

也可以核对压缩包解压后 `BiliMusic.nanoapp\app.hbapp` 的哈希：

```powershell
Get-FileHash .\BiliMusic.nanoapp\app.hbapp -Algorithm SHA256
```

---

## 10. 安装完成检查清单

- [ ] iPod 系统版本为 1.1.2，已安装 NanoApps
- [ ] 根目录有 `Library\NanoNet\nanonet.hbapp`
- [ ] 主屏幕有 **BT PAN**
- [ ] 主屏幕有 **BiliMusic**
- [ ] BT PAN 显示绿色 **Online**
- [ ] BiliMusic 首页能加载
- [ ] 已扫码登录
- [ ] 普通音频能正常播放
- [ ] 熄屏后音频继续播放

完成以上步骤后，就可以正常使用 BiliMusic 了。

---

## 参考链接

- [NanoApps README](https://github.com/nfzerox/NanoApps)
- [NanoApps Releases](https://github.com/nfzerox/NanoApps/releases)
- [NanoNET README](https://github.com/NGF-ME/NanoNET)
- [NanoNET Releases](https://github.com/NGF-ME/NanoNET/releases)
- [BiliMusic v0.3.5 Release](https://github.com/kin214king/BiliMusic/releases/tag/v0.3.5)
- [Apple 机型识别](https://support.apple.com/103823)
