# zx300-remix

这是面向 Sony Walkman ZX300 系列的社区适配项目。保留 Sony 原生界面。基于zx300remix，将网易云音乐替换为酷狗音乐，同时保留歌单功能。

> **本仓库是酷狗版 fork**：基于 [kai-wu-cortex/zx300-remix](https://github.com/kai-wu-cortex/zx300-remix) 的真实 `main` 历史继续开发，保留上游架构、wiliwili 与可切换的 AstraPod / Rockbox 播放体验；本 fork 增加了酷狗音乐换源、TF 卡缓存、断点续播、蓝牙 MSS 调优、返回键自适应反色、账号只读歌单与加大键盘等改动。本仓库的 `main`、`v8` 标签和 Releases 属于酷狗版 fork；上游作者的远程 `main` 仍是原版 Remix 的官方源码，上游许可与说明以上游项目为准。

## 从最新源码安装

[AI 调用规则](AGENTS.md) · [源码首装](docs/FIRST_INSTALL.md) · [构建与依赖](docs/BUILD.md) · [更新停滞时的只读检查](docs/UPDATE_STALLED.md)

## 安装前先确认设备状态

- **原厂 Sony**　保留原厂系统。先核对机型和固件，准备本次构建和备份，按上游流程安装匹配的 Wampy，开启 ADB 后再部署 Remix。无需先刷 Walkman One。
- **已装 Remix**　先核对原安装记录和升级兼容性。保留备份和全部事务，不能用首装覆盖已有系统。
- **仍在更新**　保持供电与 USB 连接，不要拔线、重启或重复刷写。请先[核对原事务](docs/UPDATE_STALLED.md)。

完整构建需要 Linux ARM 交叉工具链及匹配依赖。当前源码首装尚未完成全机型实测，尤其是 64 GB NW-ZX300。通过源码核对后还要完成设备预检与安装验收。

## 已整理的功能

| 模块 | 当前内容 |
| --- | --- |
| Sony 原生界面 | 首页酷狗音乐 / wiliwili 入口；横向分页、列表惯性、CoverFlow 与绘制节奏优化 |
| 酷狗音乐 | 新歌速递、搜索、热门榜单、二维码登录与会话保存（含账号只读“我的歌单”，保留本机收藏与热门榜单）、加大触控键盘、歌词、串流播放、上一首/下一首、硬件音量、离线缓存与清理；接口与限制见 [酷狗换源说明](docs/KUGOU.md) |
| 蓝牙 PAN | 安卓网络共享与 iPhone 个人热点、选择手机、配对、重连与保活；酷狗音乐与 wiliwili 共用连接 |
| wiliwili | ZX300 触控与惯性、顶部 Tab、硬件键、缓存离线播放、全屏横屏、约 1/3 屏幕的视频预览和大号全屏按钮 |
| AstraPod | Rockbox hosted port，ZX300 音频/触屏/GPU 适配、Classic / Apple Music / nano 风格、歌词和封面交互 |

在酷狗音乐的「音乐」页，点「收藏与发现」下的「新歌速递」。连接手机热点后，匿名即可获取酷狗新歌榜单（原每日推荐入口）。点歌名播放，也可用「播放全部」或「封面浏览」。超过 20 首时按现有播放队列容量分页，点「播放本页」播放当前页，在列表底部翻页。免费歌曲可直接播 128k/320k/FLAC；付费歌曲与会员音质需要扫码登录。

新歌速递、搜索、榜单与取链接口参考了 [MakcRe/KuGouMusicApi](https://github.com/MakcRe/KuGouMusicApi) 与 [guohuiyuan/music-lib](https://github.com/guohuiyuan/music-lib)。播放器直接连接酷狗第一方 HTTPS 接口，不部署第三方解析服务；登录 token 只保存在播放器私有目录。项目地址也可在「设置 → 关于作者 → 开源致谢」查看。

酷狗音乐右上角的输出快捷菜单支持 3.5 mm、4.4 mm 平衡、Sony 蓝牙及热点 + 蓝牙耳机；切换会保留当前歌曲和进度并自动续播，暂停状态也会保留。验证范围见 [音频输出说明](docs/AUDIO_OUTPUT.md)。

酷狗音乐播放页点“歌词”或轻点专辑封面，会立即定位当前播放句；换句采用渐变与平滑移动。手动翻看歌词后，停止滚动约 3.2 秒恢复跟随；点歌词可跳转到该句。长按封面仍可查看全屏封面。

当前源码在酷狗音乐「设置 → 关于作者」提供项目地址与第三方项目二维码。在线播放和预加载完成并校验通过后，歌曲默认保存到 **TF（microSD）卡的 `MUSIC/Kugou/`**，私有缓存位于 TF 卡 `.astrapod-zx300/cloud/`；未插入 TF 卡时不会回退写入内置存储（旧版已保存在内置存储的歌曲保留在原位置）。在 Sony 端更新音乐库后，可按文件夹查看。清理临时缓存会停止播放并保留完整歌曲。详见[保存规则与验证方法](docs/NETEASE_LIBRARY.md)。

更多功能见 [Sony 蓝牙耳机输出与锁屏播放](docs/BLUETOOTH_AUDIO.md)、[热点＋蓝牙耳机同时串流](docs/PAN_A2DP_EXPERIMENT.md)、[下载重试与进度恢复](docs/DOWNLOAD_RECOVERY.md)、[封面缓存](docs/COVER_ART_CACHE.md)和[连拼输入与歌词动画](docs/CHINESE_INPUT_AND_LYRICS.md)。热点＋耳机共存仍是实验功能。

60 FPS 是优化目标，并非全界面保证。蓝牙吞吐、视频软解码和图片加载仍会影响帧时间。PCM 所有收发组合、不同耳机/蓝牙设备以及长时间待机并未全部验证。手机扫描可能发现不了当前不可发现的设备；已保存设备可直接重连。

## 给开发者

以下命令获取锁定的上游源码、生成界面资源并运行安装器测试。完整部署还需要构建 ARM 程序和校验首装包。

- `patches/astrapod-zx300.patch`：相对锁定上游的完整当前改动，包含新增源码。
- `patches/wiliwili-zx300/`：wiliwili、borealis、SDL 和 cpr 的改动及精确版本。
- `resources/`：原创 Sony 注入界面与酷狗音乐 QML、字体和拼音数据。
- `tools/`：C/C++ 桥接、PAN、音频、显示接管、测帧与构建工具。
- `tests/`：手势、缓存、音频、账号协议与 QML 回归。
- `installer/`：完整首次安装/回退，以及旧版增量更新入口。

```sh
python3 scripts/fetch_sources.py astrapod
python3 scripts/fetch_sources.py wiliwili
python3 scripts/package_ui.py
python3 -m unittest discover -s installer/tests -v
```

完整 ARM 编译仍需要建立交叉工具链、匹配的依赖和用户自己设备的厂商运行库；历史构建脚本保留了 `/opt/zx300-toolchain` 等布局。它们不是一键固件生成器。见 [构建与依赖](docs/BUILD.md)、[模块与验证状态](docs/ARCHITECTURE.md)。

## 许可与分发

遵循 [LICENSE](LICENSE) 和各组件上游许可。BTstack 为**个人/非商业用途限制许可**，商业使用另行授权；不能把整个集合宣称为可任意商用的 MIT 项目。

不提供 Sony 签名的整机恢复镜像；引导组件的来源与范围见对应安装说明。发布附件不含个人设备备份、账号、Cookie、配对密钥、个人媒体或私人设备日志。Apple 原版图标/字体/固件不随包分发，设备厂商驱动使用匹配设备上的版本。nano 风格保留程序绘制的后备界面，原版素材需要使用者自行提供；外观可能与私人开发版不同。本项目与 Sony、Apple、网易、酷狗和哔哩哔哩无隶属关系。换源依赖酷狗音乐的非官方公开接口，仅限个人学习与自用，接口可用性与账号风险由使用者自行承担。
