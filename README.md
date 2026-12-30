# BiliMusic

在 **iPod nano 7（第七代）** 的 [NanoApps](https://github.com/nfzerox/NanoApps) 固件上运行的第三方哔哩哔哩客户端。

它用纯 C 写成，直接绘制 240×432 的 RAW 画面（不使用 LVGL），通过 NanoNET 请求 B 站接口，在设备上实时解码 B 站 DASH 音频轨（HE-AAC），再交给系统音频链播放。界面文字使用 iPod 原生字体引擎，中文输入使用设备上的拼音词典（`/Data/Dict/dict.txt`）。

> 这是一个非官方项目，与哔哩哔哩 / Bilibili 没有任何关联。接口来自网页端，随时可能变化。

## 功能

- **首页**：推荐、热门、分区、收藏四个标签；封面图下载与本地缓存；列表加载更多。
- **搜索**：支持中文、拼音、英文关键词。末尾连续拼音会查询设备词典并给出候选，支持整词拼音（例如 `fangshi` → 方式）和连续组词；候选为 4×4 网格、每页 16 个，可上页/下页翻页（`shi` 的 38 个候选都能选到“式”）。
- **播放**：点击视频播放其**音频**。流程为 `playurl` → DASH 音频 `sidx` 分片 → 96 KB Range 流式下载 → Helix 定点 HE-AAC 解码 → 系统 SFX 音频队列。支持暂停/继续、进度拖动跳转、上一条/下一条、迷你播放条。播放页评论按钮在右上角，点赞、投币、收藏在标题行并排；标题过长时自动横向滚动。
- **登录**：扫码登录（内置二维码生成）；登录 Cookie 与凭据只保存在设备 `/Data/BiliMusic/auth.txt`。
- **互动**：点赞、投币、收藏（自动创建并同步 B 站“iPod”收藏夹）、查看评论、写评论和回复（WBI 签名 + CSRF）。
  - **投币采用 15 秒延迟提交**：点击投币只进入等待状态（底部显示倒计时），15 秒内再次点击即可取消，不会向 B 站发请求。等待期间若断网、离开播放页、切歌/停止播放、退出登录、播放器报错或应用被挂起/无响应（帧心跳中断约 1.2 秒），会立即自动取消本次投币。满 15 秒且网络、登录、视频与播放状态都正常时，才真正请求投币接口；若到点时仍无法确认该视频的投币状态，也会取消而不是冒险提交。
- **用户页**：查看 UP 主资料与投稿、关注/取消关注；“我的”页有投稿、收藏、主题与退出登录。
- **主题**：日间/夜间适配与多套配色主题。

## 已知限制 / 状态

- **只播放声音，不显示视频画面**。iPod nano 7 的硬件视频解码尚未接入本应用。
- 投币的 15 秒延迟/取消逻辑已经实现，但真实向 B 站提交投币的流程尚未在真机上完整验证；实际投币会消耗硬币，请自行确认后再使用。
- 评论编辑页的拼音候选仍是 5 个（搜索页已经改为分页候选）。
- 评论编辑与发送、回复的界面和流程已经实现，但设备端的完整验证还不充分；公开发送前请自行确认内容。
- B 站接口为网页端非官方接口，可能触发风控（如 `-352`、`-412`）或随官方调整而失效。请使用自己的账号，并遵守哔哩哔哩的用户协议。
- `/Data/BiliMusic/auth.txt` 里是登录凭据，等同于你的登录状态，请不要分享或上传该文件。
- 应用运行依赖 NanoApps 固件、**NanoNET 服务**与 **BT PAN** 设置 App（NanoNET 提供，用于蓝牙 PAN 网络共享上网），以及可用的移动网络连接。

当前源码对应构建 48（`BiliMusic.nanoapp`，**230,716 B** 的可执行文件，2026-12-30），带自定义 identity `hb.bilimusic`；图标由 Bilibili 国际版修改而成（透明底，可见区域与 BT PAN 图标对齐）。

## 安装

1. 确保 iPod 已经安装 [NanoApps](https://github.com/nfzerox/NanoApps) 并可以运行其他自制 App；同时安装 [NanoNET](https://github.com/NGF-ME/NanoNET) 提供的 **NanoNET 服务**与 **BT PAN** 设置 App（BiliMusic 通过它们连接 B 站，属于运行时依赖）。首次使用先在手机上打开蓝牙网络共享，在 iPod 上打开 BT PAN，点 Scan 配对手机，显示 Online 即连接成功。
2. 将本仓库的 `dist/BiliMusic.nanoapp` 文件夹（或 Release 中 zip 解压出来的同名文件夹）复制到 iPod 的 `Apps/` 目录下，最终结构为：

   ```
   F:\Apps\BiliMusic.nanoapp\
       app.hbapp
       manifest.napp
       icon.bin
   ```

3. 重新插拔/重启后回到主屏，点击 BiliMusic 图标即可。
4. 首次打开等待蓝牙网络连接并加载首页；登录请进入“我的”页扫码（哔哩哔哩 App 扫码确认）。

## 构建

构建需要一个可用的 [NanoApps](https://github.com/nfzerox/NanoApps) 源码树和 Arm GNU Toolchain。

### Linux / macOS

1. 克隆 NanoApps：`git clone https://github.com/nfzerox/NanoApps`
2. 把本仓库的 `biliaac/` 整个复制到 `NanoApps/apps/biliaac/`。
3. 按 NanoApps 的文档构建，例如 `./start build biliaac`（首次会准备工具链和依赖），再用 `./start install biliaac` 或 `./start package biliaac` 安装/打包。

### Windows

本仓库附带 `tools/build_app_windows.py`（NanoApps `sdk/hb_app.mk` 的 Windows 移植版，无需 bash/make）：

1. 把 `biliaac/` 复制到 `NanoApps/apps/biliaac/`。
2. 把 Arm GNU Toolchain 的 `bin` 目录加入 `PATH`，并准备可用的 Python 3。
3. 运行：

   ```powershell
   python tools\build_app_windows.py <NanoApps路径>\apps\biliaac
   ```

   产物在 `apps/biliaac/build/biliaac.hbapp`。脚本会调用 NanoApps 自带的 `tools/mkrelocapp.py` 生成可重定位的 `.hbapp`。安装包可用 NanoApps 的 `tools/package_app.py` 或 `./start package biliaac` 生成。

`dist/` 里的包是已打包成品，可直接安装；自行标准打包得到的 identity 可能与 `dist/` 里的 `hb.bilimusic` 不同，但功能相同。

## 仓库结构

```
biliaac/                 应用源码（复制到 NanoApps/apps/biliaac 下构建）
  biliaac.c              主程序：界面、状态机、B 站 API、播放、互动与评论
  ao_sfx.c               PCM 环形队列与系统 SFX 音频输出
  nanonet_client.c       NanoNET 请求封装
  aacdec.c / sbr*.c ...  Helix 定点 HE-AAC 解码器（RealNetworks，见许可证）
  qrgen.c                QR Code 生成器（Project Nayuki，MIT）
  bili_wbi.h / bili_md5.h  WBI 签名与 MD5
  utils/                 Helix 解码器头文件
assets/icon.png          112×112 应用图标（透明底，可见区域 88×88）
assets/icon_source.png   图标由 Bilibili 国际版修改而来的 1254×1254 源图（黑底，已去底处理）
dist/BiliMusic.nanoapp/  预构建、可直接安装的包（app.hbapp / manifest.napp / icon.bin）
tools/build_app_windows.py  Windows 下的单应用构建脚本
LICENSES/RPSL-1.0.txt    RealNetworks Public Source License 1.0 文本
```

## 许可证

- 本项目自有代码与文档：MIT License，见 [LICENSE](LICENSE)。
- `biliaac/` 中带 RealNetworks 版权声明的 Helix HE-AAC 解码器文件：按 **RPSL-1.0 或 RCSL** 授权，原始文件头完整保留；RPSL-1.0 全文见 [LICENSES/RPSL-1.0.txt](LICENSES/RPSL-1.0.txt)。
- `qrgen.c`：Project Nayuki 的 QR Code generator，MIT（版权声明保留在文件头）。
- 运行时依赖的 [NanoApps](https://github.com/nfzerox/NanoApps)（MIT License）不包含在本仓库中。
- **应用图标**（`assets/icon.png`、`assets/icon_source.png`、`dist/.../icon.bin`）：图标由 Bilibili 国际版修改而成（去除黑底、透明底，并调整到与 BT PAN 图标相同的大小/位置）；相关商标与美术元素的权利归哔哩哔哩所有，不在 MIT 许可范围内。
- **应用内**的点赞/收藏/投币图形（`biliaac/bili_icon_assets.h`）与 LV0–LV7 等级牌（`biliaac/bili_level_assets.h`）来自 B 站官方图标包 / 官方等级牌素材，相关权利归哔哩哔哩所有；本项目为非官方项目，与 B 站无关联。

详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

## 致谢

吃水不忘挖井人。这个项目站在许多优秀开源工作的肩膀上，特别感谢：

- **Folio 7 / Reader Next**（[wxhwxhwxh2002/nano7-reader](https://github.com/wxhwxhwxh2002/nano7-reader)，作者 wxhwxhwxh2002）——本项目的 RAW_SURFACE 整屏自绘架构、RetailOS 原生字体渲染方案（`rn_platform.h`）、主题 token 与四套日夜配色、界面与交互风格，大量参考并借用了 Folio 7 的实现与设计。没有 Folio 7 就没有现在这个界面。
- **NanoNCM**（[NGF-ME/NanoNCM](https://github.com/NGF-ME/NanoNCM)，作者 NGF-ME 及贡献者）——运行在 NanoApps 上的网易云音乐客户端；本项目的客户端结构、界面与交互设计、播放和登录流程等大量参考了 NanoNCM 的实现与经验，特此致谢。
- [NanoApps](https://github.com/nfzerox/NanoApps) —— 让 iPod nano 7 可以运行自制 App 的固件与 SDK。
- [NanoNET](https://github.com/NGF-ME/NanoNET)（NGF-ME 及贡献者）—— 本项目的**运行时依赖**：蓝牙 PAN 联网（BT PAN 设置 App）与 NanoNET HTTP 服务都由它提供；感谢 NanoNET 让 BiliMusic 能在 iPod 上访问网络。
- [bilibili-API-collect](https://github.com/SocialSisterYi/bilibili-API-collect)（SocialSisterYi 及贡献者）——公开的 B 站接口文档；本项目投币、点赞、评论等接口的参数与错误码参考了它。
- RealNetworks / Helix Community —— 定点 HE-AAC 解码器。
- [Project Nayuki](https://www.nayuki.io/page/qr-code-generator-library) —— 二维码生成库。
- **Deepseek-一只爱吃大白饭的鱼** —— 本项目的代码编写、界面与图标调整、功能调试和文档整理，由作者 kin214king 与 Deepseek-一只爱吃大白饭的鱼协作完成；感谢 Deepseek-一只爱吃大白饭的鱼在本项目中提供的帮助。
