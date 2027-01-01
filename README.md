# BiliMusic

在 **iPod nano 7（第七代）** 的 [NanoApps](https://github.com/nfzerox/NanoApps) 固件上运行的第三方哔哩哔哩客户端。

它用纯 C 写成，直接绘制 240×432 的 RAW 画面（不使用 LVGL），通过 NanoNET 请求 B 站接口，在设备上实时解码 B 站 DASH 音频轨（HE-AAC 与 Hi-Res FLAC），再交给系统音频链播放。界面文字使用 iPod 原生字体引擎，中文输入使用设备上的拼音词典（`/Data/Dict/dict.txt`）。

当前版本：**v0.3.5（构建 112）**。更新内容见 [v0.3.5 Release](https://github.com/kin214king/BiliMusic/releases/tag/v0.3.5)，输入法说明与实测数据见 [IME.md](IME.md)。

> 这是一个非官方项目，与哔哩哔哩 / Bilibili 没有任何关联。接口来自网页端，随时可能变化。

> **安装风险与免责声明**
>
> 本项目及安装教程为第三方非官方内容，按“现状”提供，不作任何明示或暗示的担保。刷写 NanoApps 固件、安装自制 App、使用 NanoNET / BT PAN 蓝牙网络共享或对 iPod 进行任何操作，均可能导致数据丢失、设备损坏或无法开机、保修失效、蓝牙或其他功能异常、账号风控或登录受限等风险。
>
> 请在操作前自行备份数据，并确认设备型号、固件版本和安装步骤；你应自行判断并承担全部风险。在适用法律允许的最大范围内，项目作者及贡献者对因安装、使用或无法使用本项目或本教程造成的任何直接或间接损失概不负责。若不同意上述内容，请勿安装或使用。

## 功能

- **首页**：推荐、热门、分区、收藏四个标签；封面图下载与本地缓存；列表加载更多。启动时若检测到已连接的蓝牙 A2DP 耳机，会保留耳机而不主动连接 BT PAN；没有网络时首页提供「蓝牙网络未连接」提示与「连接网络」按钮，需要联网时手动连接。
- **中文输入法（九键 / 26 键全拼）**：搜索和评论编辑统一使用新版 iOS 风格键盘；旧四行 QWERTY 和“新版输入法”开关已移除。**设置 → 通用 → 输入法设置** 是唯一的中文布局开关，默认关闭：**关闭时中文只有 26 键全拼，开启后中文只有九键拼音**，两者互斥。九键采用九宫格、拼音选项栏和每页 5 个的候选栏，支持 `选拼音`、`分隔`、`选定`、`确认`、候选翻页和数字/符号页；`,。?!` 键打开 iOS 风格标点候选栏（主行/更多页/全半角），选一个才上屏，正在输拼音时先提交首选候选；26 键采用 10/9/7 字母行、单行 5 个候选（下箭头翻页）、Shift、123/更多符号页、地球键、空格和蓝色回车。左下角地球键使用圆角键帽和抗锯齿地球图标，用于切换中英文；`ABC` 键也可切换。英文键盘同样按 iOS 参考图重做，小写字母仍沿用旧拼音候选逻辑。**键盘配色随主题日/夜切换**：日间为浅色 iOS 键盘，夜间保留原深色配色。九键输入框预览始终显示拼音字母；用 `分隔`/`选拼音` 确定或高亮拼音后继续输入时，候选不会消失，也不会再出现内部 T9 数字。搜索框里输入拼音时的下划线跟随当前主题强调色。模块可复用；操作与集成方式见 [IME.md](IME.md)。
- **搜索**：支持中文、拼音、英文关键词。中文模式按“输入法设置”使用 26 键（默认）或九键；英文模式保留原有小写字母逻辑与末尾连续拼音的 4×4 候选网格（每页 16 个，可上页/下页，`shi` 的 38 个候选都能选到“式”）。
- **播放**：点击视频播放其**音频**。流程为 `playurl` → DASH 音频 `sidx` 分片 → 专用读取线程用一条持久的 HTTP/HTTPS 长连接连续读取（默认优先普通 HTTP，失败自动回退 HTTPS；128 KB 环形缓冲）→ AAC（Helix 定点 HE-AAC）或 Hi-Res FLAC（内置 `flacdec`，24-bit 输入降为 16-bit 输出）解码 → 系统 SFX 音频队列。支持无损音质（FLAC/Hi-Res）；无损开播前会测速 1.5 秒，网络无法维持码率时可按设置“自动切换 AAC”（默认开启，并提示“网速不足，已切换 AAC”；关闭后保持 FLAC，可能卡顿）。支持暂停/继续、进度拖动跳转、上一条/下一条、迷你播放条。播放页顶栏为返回/下载/评论，点赞、投币、收藏在标题行并排；标题过长时自动横向滚动；下载、点赞、投币可在设置中分别设置显示开关。
- **播放页与设置**：播放页左下角显示系统时钟（与电量同字号）、右下角显示电量，底部状态点可独立显示；进度条下方的当前/剩余时间保留。播放键、上一首、下一首可整体上移；设置页支持上下滚动，包含外观主题、通用、播放器显示开关、无损/自动切换 AAC、音频缓存、自动缓存播放内容、卡片缓存图标、下载音质与缓存上限。
- **关于与检查更新**：设置底部新增「关于」分区，可进入关于页或直接检查更新。关于页显示版本 v0.3.5 · 构建 112、作者 kin214king 与协作信息、Folio 7 / NanoNCM / NanoApps / NanoNET / Helix AAC / Project Nayuki / DeepKey / bilibili-API-collect 八项致谢、非官方声明、GitHub 仓库地址和 MIT 许可；支持上下滚动。「检查更新」通过 NanoNET 请求 GitHub Releases 最新版本并按语义版本比较 `tag_name`，区分已是最新、发现新版本（含版本号）、NanoNET 未连接、超时、TLS/域名失败、GitHub 限流、暂无 Release 等结果；检查期间会防重复点击，退出时取消未完成请求。
- **下载与缓存**：手动缓存有播放页顶栏下载箭头和视频封面左上角下载按钮两个入口（推荐/热门/分区/搜索/收藏与投稿列表；未缓存显示下载箭头、正在缓存显示转圈、完成后显示勾，可在设置中隐藏卡片图标）。「正在缓存」页显示约百分比、已缓存/预计大小、平滑后的实时下载速度和状态，并可取消任务；完整播放一首在线曲目后可按开关「自动缓存播放内容」自动保存当前播放流。「我的缓存」可管理删除缓存；「音频缓存」是手动缓存总开关，关闭时会取消手动缓存任务并隐藏卡片下载入口。缓存保存到 `/Data/BiliMusic/cache`，缓存上限可在设置中调整。
- **下载音质**：设置 → 实验性功能 →「下载音质」可选 **自动 / 高 192K / 标准 132K / 省流 64K / 无损 FLAC**。音质用于播放页手动缓存和卡片直接下载；「无损 FLAC」使用 WBI 签名请求并需要登录且具备大会员权益。播完自动缓存跟随当前播放音质，不受「下载音质」影响；同一视频只保留一个缓存版本，改音质前需先删除旧缓存。
- **后台播放**：播放中熄屏由专用后台音频线程继续读取/解码/供数，并通过 TPodPower 监听器阻止系统休眠；暂停/结束/退出时停止。切歌、拖动、本地播放与在线播放共用同一播放器状态机。
- **登录**：扫码登录（内置二维码生成）；登录 Cookie 与凭据只保存在设备 `/Data/BiliMusic/auth.txt`。
- **互动**：点赞、投币、收藏（自动创建并同步 B 站“iPod”收藏夹）、查看评论、写评论和回复（WBI 签名 + CSRF）。
  - **投币采用 15 秒延迟提交**：点击投币只进入等待状态（底部显示倒计时），15 秒内再次点击即可取消，不会向 B 站发请求。等待期间若断网、离开播放页、切歌/停止播放、退出登录、播放器报错或应用被挂起/无响应（帧心跳中断约 1.2 秒），会立即自动取消本次投币。满 15 秒且网络、登录、视频与播放状态都正常时，才真正请求投币接口；若到点时仍无法确认该视频的投币状态，也会取消而不是冒险提交。
- **用户页**：查看 UP 主资料与投稿、关注/取消关注；“我的”页菜单有我的主页·投稿、我的收藏、我的缓存、设置与退出登录。
- **主题**：日间/夜间适配与多套配色主题。

## 已知限制 / 状态

- **只播放声音，不显示视频画面**。iPod nano 7 的硬件视频解码尚未接入本应用。
- 投币的 15 秒延迟/取消逻辑已经实现，但真实向 B 站提交投币的流程尚未在真机上完整验证；实际投币会消耗硬币，请自行确认后再使用。
- 英文模式下，评论编辑页的旧拼音候选仍是 5 个；搜索页英文候选仍为 4×4 网格。
- **输入法限制**：中文九键为离线词典词条 + 有限的 T9 前缀预测，26 键为词典全拼精确/前缀匹配；两者都没有 RIME/整句语言模型、模糊拼音、简拼、用户词频学习、长按/快划手势、表情面板或语音输入；输入法键帽配色跟随主题的日/夜设置（日间浅色、夜间深色）。它是 App 内嵌键盘，不是系统级 IME，其他 App 需要集成 `ime_core`/`ime_ui` 模块。
- 评论编辑与发送、回复的界面和流程已经实现，但设备端的完整验证还不充分；公开发送前请自行确认内容。
- B 站接口为网页端非官方接口，可能触发风控（如 `-352`、`-412`）或随官方调整而失效。请使用自己的账号，并遵守哔哩哔哩的用户协议。
- `/Data/BiliMusic/auth.txt` 里是登录凭据，等同于你的登录状态，请不要分享或上传该文件。
- 应用运行依赖 NanoApps 固件、**NanoNET 服务**与 **BT PAN** 设置 App（NanoNET 提供，用于蓝牙 PAN 网络共享上网），以及可用的移动网络连接。
- **检查更新**需要设备能访问 GitHub（`api.github.com`）；无法访问、被限流或仓库没有 Release 时，关于页会显示对应失败原因，不影响其他功能。
- **无损网络要求**：FLAC/Hi-Res 需要约其 `bandwidth/8` 的持续吞吐（本应用示例曲目约 159 KB/s）；iPod 的蓝牙 PAN 链路实测通常只有几十 KB/s（见下方「网络测速」），不足以稳定承载无损，因此默认开启“自动切换 AAC”时会在开播测速后自动回退 AAC。关闭该开关可强制播放 FLAC，但会持续卡顿；无损完整缓存后本地播放可避免网络问题（下载仍受当前网速限制）。测速只发生在正常开播前，播放中网络变差或拖动后不会中途自动降级。
- **下载音质限制**：同一视频只保留一个缓存音质版本；自动缓存只保存当前播放音质；无损下载需要登录并具备大会员权益；当前蓝牙链路速度下完整缓存 FLAC 可能耗时很长。下载流程已通过真机 64K 完整下载验证，FLAC 已验证选流、签名与数据开始接收。

当前源码对应 **v0.3.5 / 构建 112**（`BiliMusic.nanoapp`，**311,108 B** 的可执行文件，2027-01-01），带自定义 identity `hb.bilimusic`；图标由 Bilibili 国际版修改而成（透明底，可见区域 88×88，位于 112×112 画布的 (12,6)）。`dist/` 中的 app.hbapp SHA-256 为 `DCDCF0CCB096585C057D7BC94E46AB06CF0B2BC9C062B8ED941296C7E1E38536`。

## 网络测速（Speed Test）

使用独立的 **Speed Test** 小工具（RAW_SURFACE、NanoNET 异步 HTTP，未随 BiliMusic 发布包分发）在 iPod nano 7 上实测。测试通过 **ESP32 蓝牙 PAN → 2.4 GHz Wi‑Fi 网桥**联网；平均延迟为 3 次 HTTPS 小请求（Bilibili nav 接口）的平均端到端耗时（含 TLS 建连），下载为获取 581,463 字节文件（npmmirror CDN；失败时自动回退 Cloudflare 的 524,288 字节文件）的整体耗时。

| 轮次 | 下载速度 | 平均延迟 | 数据量 | 测试源 |
| --- | ---: | ---: | ---: | --- |
| 1 | 45.7 KB/s | 549 ms | 581 KB | npmmirror |
| 2 | 16.0 KB/s | 974 ms | 524 KB | Cloudflare（主源失败后回退） |
| 3 | 52.4 KB/s | 932 ms | 581 KB | npmmirror |
| 4 | 36.8 KB/s | 1093 ms | 581 KB | npmmirror |
| 5 | 58.4 KB/s | 539 ms | 581 KB | npmmirror |

- `npmmirror` 四次：平均约 **48.3 KB/s**（约 0.39 Mbps），最高 **58.4 KB/s**（约 0.47 Mbps），平均延迟约 778 ms（范围 539–1093 ms）。
- 一次主源失败后自动回退到 Cloudflare，测得 16.0 KB/s / 974 ms，验证了回退路径。
- 速度按「字节数 / 端到端耗时」计算（1 KB = 1000 字节），包含 TLS 建连与 TCP 慢启动开销；单次测试文件较小，结果会随 Wi‑Fi、CDN 与蓝牙链路波动，不代表链路极限吞吐。
- 这些结果仍未达到 Hi‑Res FLAC 约 159 KB/s 的持续码率，因此默认开启「自动切换 AAC」时仍会回退 AAC；AAC 播放可正常使用。
- 表中不包含 Wi‑Fi 名称、密码、局域网 IP 地址或蓝牙地址等环境信息。

## 安装

完整的安装与排错教程见 **[INSTALL.md](INSTALL.md)**，包括 NanoApps 固件、NanoNET/BT PAN 配置、首次登录、更新卸载和常见问题。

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
2. 把本仓库的 `biliaac/` 整个复制到 `NanoApps/apps/`。
3. 按 NanoApps 的文档构建，例如 `./start build biliaac`（首次会准备工具链和依赖），再用 `./start install biliaac` 安装，或用 `./start package ...` 打包。

### Windows

本仓库附带 `tools/build_app_windows.py`（NanoApps `sdk/hb_app.mk` 的 Windows 移植版，无需 bash/make）：

1. 把 `biliaac/` 复制到 `NanoApps/apps/`。
2. 把 Arm GNU Toolchain 的 `bin` 目录加入 `PATH`，并准备可用的 Python 3。
3. 运行：

   ```powershell
   python tools\build_app_windows.py <NanoApps路径>\apps\biliaac
   ```

   产物在 `apps/biliaac/build/biliaac.hbapp`。脚本会调用 NanoApps 自带的 `tools/mkrelocapp.py` 生成可重定位的 `.hbapp`。安装包可用 NanoApps 的 `tools/package_app.py` 或 `./start package ...` 生成。

`dist/` 里的包是已打包成品，可直接安装；自行标准打包得到的 identity 可能与 `dist/` 里的 `hb.bilimusic` 不同，但功能相同。

## 仓库结构

```
biliaac/                 应用源码（复制到 NanoApps/apps/biliaac 下构建）
  biliaac.c              主程序：界面、状态机、B 站 API、播放、互动与评论
  ao_sfx.c               PCM 环形队列与系统 SFX 音频输出
  nanonet_client.c       NanoNET 请求封装
  aacdec.c / sbr*.c ...  Helix 定点 HE-AAC 解码器（RealNetworks，见许可证）
  flacdec.c / flacdec.h  小型 FLAC 帧解码器（MIT，Copyright (c) 2026 Sini；适配 DASH 样本）
  ime_core.c / ime_core.h 可复用九键拼音与 26 键全拼引擎（T9、锁定、选拼音、分隔、候选、全拼匹配）
  ime_ui.c / ime_ui.h     可复用 240×432 中文九键 / 26 键全拼与 iOS 风格英文键盘
  ime_syllables.h        从设备词典单字条目生成的拼音音节表
  qrgen.c                QR Code 生成器（Project Nayuki，MIT）
  bili_wbi.h / bili_md5.h  WBI 签名与 MD5
  utils/                 Helix 解码器头文件
assets/icon.png          112×112 应用图标（透明底，可见区域 88×88）
assets/icon_source.png   图标由 Bilibili 国际版修改而来的 1254×1254 源图（黑底，已去底处理）
dist/BiliMusic.nanoapp/  预构建、可直接安装的包（app.hbapp / manifest.napp / icon.bin）
IME.md                   输入法设置、九键 / 26 键操作、模块 API、性能测试与限制
tools/build_app_windows.py  Windows 下的单应用构建脚本
LICENSES/RPSL-1.0.txt    RealNetworks Public Source License 1.0 文本
```

## 许可证

- 本项目自有代码与文档：MIT License，见 [LICENSE](LICENSE)。
- `biliaac/` 中带 RealNetworks 版权声明的 Helix HE-AAC 解码器文件：按 **RPSL-1.0 或 RCSL** 授权，原始文件头完整保留；RPSL-1.0 全文见 [LICENSES/RPSL-1.0.txt](LICENSES/RPSL-1.0.txt)。
- `qrgen.c`：Project Nayuki 的 QR Code generator，MIT（版权声明保留在文件头）。
- `flacdec.c` / `flacdec.h`：小型原生 FLAC 帧解码器，Copyright (c) 2026 Sini，MIT License（完整版权/许可头保留在 `flacdec.c`）。
- 运行时依赖的 [NanoApps](https://github.com/nfzerox/NanoApps)（MIT License）不包含在本仓库中。
- **应用图标**（`assets/icon.png`、`assets/icon_source.png`、`dist/.../icon.bin`）：图标由 Bilibili 国际版修改而成（去除黑底、透明底，并调整到与 BT PAN 图标相同的大小/位置）；相关商标与美术元素的权利归哔哩哔哩所有，不在 MIT 许可范围内。
- **应用内**的点赞/收藏/投币图形（`biliaac/bili_icon_assets.h`）与 LV0–LV7 等级牌（`biliaac/bili_level_assets.h`）来自 B 站官方图标包 / 官方等级牌素材，相关权利归哔哩哔哩所有；本项目为非官方项目，与 B 站无关联。

详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

## 致谢

吃水不忘挖井人。这个项目站在许多优秀开源工作的肩膀上，特别感谢：

- **Folio 7 / Reader Next**（[wxhwxhwxh2002/nano7-reader](https://github.com/wxhwxhwxh2002/nano7-reader)，作者 wxhwxhwxh2002）——本项目的 RAW_SURFACE 整屏自绘架构、RetailOS 原生字体渲染方案（`rn_platform.h`）、主题 token 与四套日夜配色、界面与交互风格，大量参考并借用了 Folio 7 的实现与设计。没有 Folio 7 就没有现在这个界面。
- **NanoNCM**（[NGF-ME/NanoNCM](https://github.com/NGF-ME/NanoNCM)，作者 NGF-ME 及贡献者）——运行在 NanoApps 上的网易云音乐客户端；本项目的客户端结构、界面与交互设计、播放和登录流程，以及无损播放采用的“专用线程单条持久 HTTP 流 + 边读边解码”思路，均参考了 NanoNCM 的实现与经验，特此致谢。
- [NanoApps](https://github.com/nfzerox/NanoApps) —— 让 iPod nano 7 可以运行自制 App 的固件与 SDK。
- [NanoNET](https://github.com/NGF-ME/NanoNET)（NGF-ME 及贡献者）—— 本项目的**运行时依赖**：蓝牙 PAN 联网（BT PAN 设置 App）与 NanoNET HTTP 服务都由它提供；感谢 NanoNET 让 BiliMusic 能在 iPod 上访问网络。
- [bilibili-API-collect](https://github.com/SocialSisterYi/bilibili-API-collect)（SocialSisterYi 及贡献者）——公开的 B 站接口文档；本项目投币、点赞、评论等接口的参数与错误码参考了它。
- RealNetworks / Helix Community —— 定点 HE-AAC 解码器。
- [Project Nayuki](https://www.nayuki.io/page/qr-code-generator-library) —— 二维码生成库。
- **DeepKey**（[CopyDeep/deepkey](https://github.com/CopyDeep/deepkey)，GPL-3.0）——九键输入法中“选拼音循环、音节锁定、分隔、候选前缀收窄、退格回退”的交互思路参考了其公开实现与测试用例；本项目没有复制其 Kotlin/Android 代码、RIME 动态库或 GPL 词库，输入法引擎与界面为独立的 C 实现，词库读取设备已有的 `/Data/Dict/dict.txt`。
- **Deepseek-一只爱吃大白饭的鱼** —— 本项目的代码编写、界面与图标调整、功能调试和文档整理，由作者 kin214king 与 Deepseek-一只爱吃大白饭的鱼协作完成；感谢 Deepseek-一只爱吃大白饭的鱼在本项目中提供的帮助。
