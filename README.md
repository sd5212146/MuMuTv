# MuMu TV — NS 首个完善点播源的 TVBox

<p align="center">
  <img src="docs/top.jpg" alt="MuMu TV on Nintendo Switch" width="820">
</p>

<p align="center">
  <b>Nintendo Switch（NS）上首个完善点播源的 TVBox</b> —— 点播 / 直播 / 本地视频，libnx 纯 C 从零编写<br>
  <i>The first full-featured TVBox with complete VOD sources for Nintendo Switch — pure C (libnx)</i>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/version-v0.2.11a-f4819f?style=flat-square" alt="version">
  <img src="https://img.shields.io/badge/platform-Nintendo%20Switch-3ddc84?style=flat-square" alt="platform">
  <img src="https://img.shields.io/badge/language-C-3776ab?style=flat-square" alt="language">
  <img src="https://img.shields.io/badge/framework-libnx%20%2B%20ffmpeg-1e4e79?style=flat-square" alt="framework">
</p>

---

## 这是什么

MuMu TV 是一个运行在 **Nintendo Switch（NS）** 上的 TVBox 客户端：内置 9 个实测可用的公开点播源（苹果 CMS / maccms 协议），打开就能看；支持自定义源、手机网页管理片源、多线路选集、NVDEC 硬件解码播放、直播与本地视频。

> **NS 上首个完善点播源的 TVBox**：不是简单壳子 —— 从点播源解析、分片预取与 AES-128 解密、硬解播放、小窗/全屏控件，到两级设置菜单与关于页，整套链路为 Switch 从零实现（libnx 纯 C，无 Android / 无 WebView）。

---

## 截图 · Screenshots

| 点播首页 · Home | 选集页 · Episodes |
|---|---|
| ![home](docs/home.jpg) | ![episodes](docs/episodes.jpg) |

| 剧集详情 · Detail | 全屏播放控件 · Player |
|---|---|
| ![episode](docs/episode.jpg) | ![player](docs/player.jpg) |

| 设置（两级菜单）· Settings | 关于页 · About |
|---|---|
| ![settings](docs/settings.jpg) | ![about](docs/about.jpg) |

---

## 功能概览

| 模块 | 说明 |
|---|---|
| 点播 | 苹果CMS(maccms) type:1 JSON 接口：分类 / 片单 / 选集 / 播放；内置 9 个实测源 + 自定义源（掌机键盘或手机网页管理） |
| 直播 / 本地 | `live.m3u` / 远程订阅（m3u、TVBox JSON）；自动扫描 `movies/` 本地视频 |
| 播放器 | ffmpeg 三线程（解复用 / 音频 / 视频渲染）+ 音频主时钟；**NVDEC 硬解**，失败自动回退软解；支持小窗(PiP)播放 |
| 全屏控件 | 仿 h700 风格控件层：7 个矢量图标按钮（上一集/暂停播放/下一集/字幕/音轨/收藏/选集）；暂停态方向键焦点选择；顶部提示 3s 淡出；播放态 4.5s 自动隐藏 |
| HTTPS | 本机代理（LAN IP:28501）：libcurl 转发 + m3u8 地址改写 + 分片并行预取/流式共享槽 + AES-128 代理侧解密 |
| 网络 | libcurl：每线程持久句柄 keep-alive、DNS 缓存、https 失败自动回退 http、浏览器 UA |
| 设置 | 两级菜单（分组首页 → 组内行）：播放设置 / 外观(主题列表，8 套配色) / 片源管理 / 数据 / 关于 / 退出 |
| 界面 | 自研 `gfx.c`：libnx framebuffer 1280×720 + FreeType 系统字体；启动页（logo 蓝渐变）、加载动画 + 实时网速 |
| 持久化 | 设置 / 收藏 / 历史 / 订阅 / 自定义源，全部存 SD 卡 `sdmc:/switch/MuMuTV/` |
| 调试 | 内置 TCP 28500 日志端口；开发版可用调试命令通道（`DEBUG_CMD` 开关） |

## 下载与安装

1. 到本仓库 **[Releases](../../releases)** 下载最新版；
   - `MuMuTv.nro`：程序本体（直接放 SD 卡）
   - 或 `MuMuTv-vX.zip`：已按 SD 卡目录打包（`switch/MuMuTv.nro` + `switch/MuMuTV/` 数据目录），解压到 SD 卡根目录即可
2. SD 卡目录结构：

```
SD:/
└── switch/
    ├── MuMuTv.nro          ← 程序本体（hbmenu 直接扫描）
    └── MuMuTV/             ← 数据目录（sdmc:/switch/MuMuTV）
        ├── icon.jpg        ← 启动页 LOGO
        ├── live.m3u        ← 片源/订阅（一行一个 URL 的 sub.txt 亦可）
        ├── movies/         ← 本地视频（mp4/mkv/ts/avi 自动扫描）
        ├── settings.txt    ← 设置（自动生成）
        ├── fav.txt / history.txt / sub.txt / vodsources.txt / log.txt
```

3. Switch 进 hbmenu 运行 MuMuTv 即可。

## 按键速查

| 场景 | 按键 |
|---|---|
| 首页 | 顶栏 5 tab（点播/片源/收藏/历史/设置）：←→ 切页、↓ 进内容；B 上层（点播为退出确认）；+ 打开设置 |
| 点播页 | 方向选片；A 选集；X 搜索；末行↓翻页；双击 ZL/ZR 切分类；双击 LB/RB 切源；B 退出；Y 刷新 |
| 片源页 | 方向选卡；A 切源并进点播；Y 刷新列表；LB/RB 翻页；B 上层 |
| 收藏/历史 | 方向选择；A 播放；X 取消收藏(收藏页)；Y 刷新；LB/RB 翻页；B 上层 |
| 设置页 | 分组首页：↑↓ 选组、A 进入、B 保存返回；组内：↑↓ 选行、←→ 调整、A 切换/执行、B 返回；外观页=主题列表 A 应用；关于页 B 返回；退出→确认 |
| 选集页 | 方向选集；A 播放（同集小窗播放中→直接全屏继续，不重开流）；X 小窗暂停/继续；ZL/ZR 线路；LB/RB 翻页；B 停播返回 |
| 全屏播放中 | Y 显隐控件（4.5s 自动隐藏）；A 暂停；B 回选集小窗（不暂停）；X 菜单；←→ 单击±10s / 长按连续±30s；ZL/ZR ±30s；双击 L/R 上/下一集；↑↓ 音量 |
| 全屏暂停中 | 方向键在进度条↔7 按钮间移焦点；A 执行焦点（无焦点=继续播放）；Y 执行/继续；B 回小窗；X 菜单；进度条聚焦时 ←→ ±10s、A 报当前时间 |
| 加载中 | B / + 取消 |

## 构建

需要 [devkitPro](https://devkitpro.org/) 工具链：devkitA64 + switch-dev + libnx，以及 portlibs：
`switch-ffmpeg`、`curl`、`mbedtls`、`freetype`、`harfbuzz`、`libpng`、`libjpeg-turbo`、`libass`、`dav1d`、`mpg123`、`zlib`、`bzip2`。

```bash
export DEVKITPRO=/opt/devkitpro
cd NS
make
```

产物：`NS/MuMuTv.nro`（约 15 MB）。

> **版本号规则**：每次构建同时改 `NS/source/main.c` 的 `MUMU_VERSION` 与 `NS/Makefile` 的
> `APP_VERSION`；**版本号任何一位都不得出现数字 4**（遇 4 跳过，如 0.1.33 → 0.1.35）。

## 推送与调试

- **推送**：Switch 进 hbmenu → 按 Y（等待 nxlink）→ PC 上 `nxlink -a <SwitchIP> NS/MuMuTv.nro`
  （`nxlink` 随 devkitPro 提供）。
- **实时日志**：程序内置 TCP 日志端口 28500：
  `timeout 6 cat < /dev/tcp/<SwitchIP>/28500`；同时落盘 `sdmc:/switch/MuMuTV/log.txt`。

## 调试命令通道（仅开发版）

开发版复用日志端口 TCP 28500 收文本命令（一行一条，`\n` 结尾）；发布版将 `NS/Makefile` 的
`DEBUG_CMD` 设为 `0` 即彻底关闭（相关代码不参与编译，零开销）。

| 命令 | 作用 |
|---|---|
| `KEY A` `KEY B` `KEY X` `KEY Y` `KEY L` `KEY R` `KEY ZL` `KEY ZR` `KEY UP` `KEY DOWN` `KEY LEFT` `KEY RIGHT` `KEY PLUS` `KEY MINUS` | 注入一次按键（走主循环，与真人按键完全等价） |
| `DUMP` | 把当前屏幕/焦点/加载/播放器状态打到日志 |
| `PLAY <url>` | 直接以该地址开始加载播放 |

PC 侧发送示例：`exec 3<>/dev/tcp/<SwitchIP>/28500; printf 'DUMP\n' >&3; timeout 0.4 cat <&3 >/dev/null`。

> 注意：同一条连接会先收到日志缓冲（最多 128KB），发命令后把回传读一会儿再关，避免服务端写阻塞。
> 命令队列深度 8 条，主循环每帧（~30ms）消费一条。

## 源码结构（NS/source/）

| 文件 | 职责 |
|---|---|
| `main.c` | 屏幕状态机（SC_SPLASH/BROWSE/VOD_EP/LOADING/PLAYING/KBD/CONFIRM/LANHELP/SRCMGR/ABOUT）与全部 UI、按键 |
| `gfx.c/.h` | libnx framebuffer + FreeType 文字渲染；圆角/渐变/描边/gfxImage/gfxLine/gfxRectA 等图元 |
| `player.c/.h` | ffmpeg 三线程播放 + NVDEC 硬解 + 音频主时钟；可中断打开；PiP 小窗输出 |
| `audio.c/.h` | libaudren 流式输出（页对齐 mempool、多 wavebuf） |
| `https_proxy.c/.h` | 本地 HTTPS 代理（curl 转发、m3u8 改写、分片预取/流式共享槽、AES-128 解密） |
| `vod.c/.h` | 点播源协议（苹果CMS ac=list/videolist/detail、线路/选集解析、内置源表） |
| `playlist.c/.h` | m3u / TVBox JSON 解析、目录扫描 |
| `net.c/.h` | libcurl 封装（keep-alive、UA、https→http 回退、耗时日志） |
| `image.c/.h` | JPEG/PNG 解码 + LRU 缓存 + SD 磁盘缓存 + 后台 4 路预取 |
| `config.c/.h` | 设置/收藏/历史/订阅持久化 |
| `log.c/.h` | 日志（stdout + 环形缓冲 + TCP 28500 服务 + log.txt） |
| `kbd.c/.h` | 自绘虚拟键盘（swkbd 系统键盘兜底） |
| `cmd.c/.h` | 调试命令通道（开发版，DEBUG_CMD 开关）：TCP 28500 收 KEY/DUMP/PLAY 命令入队 |
| `lanweb.c/.h` | 手机/电脑网页管理片源（HTTP 28502） |
| `util.c/.h` | 字符串 / Base64 / 简化 JSON / 读文件 |

## 目录约定

```
MuMuTv/
├── NS/                ← Switch 目标工程（source/ 源码 + Makefile + 图标，产物 MuMuTv.nro）
├── docs/              ← README 截图素材
├── CHANGELOG.md       ← 版本记录
└── README.md          ← 本文件
```
