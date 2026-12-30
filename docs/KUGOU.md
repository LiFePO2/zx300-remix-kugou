# 酷狗音乐换源说明

本仓库把原「网易云音乐」入口的云端音源替换为**酷狗音乐**。界面仍保留 Sony 原生外壳，协议层集中在
`tools/pan/cloud_music.c`（编译为设备上的 `network/cloud-music` worker），由 `tools/native-cloud/service.h`
通过同一组 `ui-*` 命令调用。播放器、缓存、预取、歌词滚动、封面、音频输出（3.5 mm / 4.4 mm / Sony 蓝牙 /
热点 + 蓝牙）没有改动。

其余文档（`cloud-source-quality.md`、`NETEASE_LIBRARY.md`、`CHINESE_INPUT_AND_LYRICS.md` 等）记录的是换源前的
网易云实现；音质/缓存/歌词的通用行为仍适用，差异以下文为准。

## 功能对照

| 原网易云入口 | 酷狗换源后 |
| --- | --- |
| 每日推荐 | **新歌速递**（`newsong_publish`，匿名可用，按 `page` 20 首分页；`ui-daily OFFSET` 仍输出 `page→行`） |
| 我的歌单（账号，只读） | 需扫码登录：`my-playlists OFFSET` 调 `/v7/get_all_list` 返回该账号自建/收藏的云歌单（过滤收藏专辑）；`my-playlist LISTID:OFFSET` 对自建/「我喜欢」用 `/v4/get_list_all_file_v3`。收藏歌单以 `c<listid>` 标记，先通过 `/v4/get_list_all_file_v3`（`type=1`）读取账号的收藏副本；请求失败或 `total>0` 但无有效行且未到末尾时，再尝试源歌单 GID 的 `/pubsongs/v2/get_other_list_file_nofilt`。若 v3 直接返回空副本（`total==0`），当前显示为空歌单，不保证继续回退。账号歌单仅逐首播放/自动缓存，不提供“缓存全部”批量按钮。只读，不创建/修改/删除云端歌单。 |
| 热门榜单 | **公开榜单**（`playlists` 返回酷狗榜单列表，`playlist RANKID:OFFSET` 返回该榜单歌曲；TOP500=8888；与账号歌单分开保留） |
| 喜欢的歌曲 / 红心 | **本机收藏**：`like`/`unlike` 写入 `ACCOUNT/likes`，不写酷狗云端；`favorites` 按 20 首分页读本地元数据 |
| 发现歌曲 / 搜索 | 酷狗签名搜索（`v2/search/song`，20 首/页，保留 `id  duration_ms  name  artist` 行格式） |
| 二维码登录 | 酷狗 App 扫码：`login` 输出 `qr https://h5.kugou.com/apps/loginQRCode/html/index.html?qrcode=<key>`；`login-poll` 将酷狗状态映射为 801 等待 / 802 已扫待确认 / 803 成功 / 800 过期 |
| 账号资料 | `account` 只读取本机已保存的 `token`+`userid`，返回 `account  <uid>  酷狗音乐用户`；不会把令牌发给第三方 |
| 歌词 | `lyrics.kugou.com` 搜索按歌名/歌手/时长/hash 匹配候选，下载 `fmt=lrc` 的 base64 内容，去掉 BOM 后写入 `<id>.lrc` |
| 专辑封面 | 元数据里的 `imge.kugou.com` 封面统一换 HTTPS，`{size}` 替换为 480，校验 JPEG/PNG 后写入 `<id>.jpg` |
| 音源与音质 | 默认/标准→128k MP3，极高→320k MP3，无损→FLAC，Hi-Res→`high`（无 ResFileHash 时逐级回退，页面显示服务实际返回的等级/格式/码率） |

## 账号与安全

- 设备身份保存在 `/data/rockbox-zx300/cloud-account/`：`guid`（32 位 hex）、`dev`、`dfid`。
- `login` 前先向酷狗 `userservice.kugou.com/risk/v3/r_register_dev` 注册设备换取 `dfid`
  （AES-128-CBC(设备 JSON)，密钥为随机 6 字符 `aes` 的 md5 前 16/后 16 位；`p` 为 RSA-PKCS1 v1.5 的
  `{"aes","uid","token"}`）。未注册 dfid 的登录 token 在取链时会被风控拒绝。
- 扫码成功后 `token` 与 `userid` 分别写入私有文件（0600）；`native_open_account` 只接受属主为当前用户、
  组/其他无权限、非空的普通文件；`userid` 必须全数字。worker 与 native 服务的上限一致：token 不超过 255 字节
  且为可见 ASCII，userid 不超过 31 位且含非零数字；超长文件或非法值按未登录处理。`logout` 仅删除本机文件。
- 所有出网为第一方 HTTPS（`gateway.kugou.com`、`trackercdn.kugou.com`、`login-user.kugou.com`、
  `userservice.kugou.com`、`lyrics.kugou.com`、`*.kugou.com` CDN 与 `imge.kugou.com`）；不经过第三方解析/代理。
- 未实现原网易的易盾二次验证（`verify` 命令返回 `verification_not_required`，QML 不再有 8821 分支）。

## 音质与取链

- 请求 `/v5/url`（`x-router: trackercdn.kugou.com`）时按顺序尝试：
  Hi-Res→`high`（ResFileHash）、无损→`flac`（SQFileHash）、极高→`320`（HQFileHash）、默认/标准→`128`（FileHash）。
  最高档不可用时自动降到下一档，`source-info` 显示实际返回的 `level/format/br/size`。
- 取链参数 `key = md5(hash + "57ae12eb6890223e355ccfcb74edf70d" + appid(1005) + mid + userid)`，
  请求带 Android 签名与设备请求头。
- 免费歌曲匿名即可取得 MP3/FLAC 直链；付费/会员曲目匿名返回 `status=2, priv_status=0`，worker 报告
  `song_not_available`，界面提示「该歌曲暂无可用音源或需要相应播放权限」。登录后 worker 自动携带
  `token`+`userid` 重试同一接口（实际音质取决于账号权限）。
- 下载前强制把 CDN 链接改为 HTTPS 并校验主机名以 `.kugou.com` 结尾；其他主机名报 `unexpected_audio_host`。
- 完整性：酷狗 `FileHash` 即文件 MD5，下载完成（或边下边播）后按原有机制计算 MD5 校验，一致才提交缓存；
  流式播放仍先验证后发布 TF 卡缓存目录下的 `stream-<id>-<pid>.mp3`（AstraPod 通过 `/CloudMusic/` 链接访问）。

## 缓存与已保存音乐

- 默认缓存与已保存曲库位于 **TF（microSD）卡**，设备挂载点为 `/contents_ext`：
  - 私有缓存：`/contents_ext/.astrapod-zx300/cloud/<id>.json`、`<id>.jpg`、`<id>.lrc`、`<id>.mp3`、`<id>.md5`；
    边下边播的临时文件 `stream-<id>-<pid>.mp3` 也在该目录。
  - 完整歌曲：`/contents_ext/MUSIC/Kugou/`（Sony 音乐库的 TF 卡媒体目录）。
  - 播放器 `cloud-player`、launcher `cloud-music`/缓存与 `cloud-music` worker 使用同一默认根；
    launcher 启动时仅在 `/contents_ext` 已挂载时才创建缓存目录，`networkctl.sh` 同样只对已挂载卡建目录。
  - 未插入/未挂载 TF 卡时 worker 返回 `tf_card_not_mounted`，**不会回退写入内置存储或空挂载点**；请插卡后在播放器内启用存储。
  - 升级前已写入内置存储 `/contents/MUSIC/Kugou/` 与旧私有缓存的文件不会被自动搬迁或删除，仍保留在原位置（可在 Sony 内置音乐库查看或手动转存到 TF 卡）。
  `id` 是酷狗 `album_audio_id`（1–18 位数字，跨搜索/榜单/新歌稳定）。
- `<id>.json` 保留 `name`/`artist`/`artists`/`ar`/`al`/`duration`/`dt` 等字段，并新增 `source:"kugou"`、
  `cover` 与 `kg`（各档 hash、`album_id`、`album_audio_id`、`privilege`、`pay_type`）。
- 校验通过的完整歌曲按原逻辑写入 TF 卡 `MUSIC/Kugou/` 并在 ID3v2.4 `PRIV` / FLAC comment 写入 `KUGOU_ID=<id>`
  （原 `NETEASE_ID` 改为 `KUGOU_ID`；文件扩展名仍按 MP3/FLAC 判断）。
- 离线、Sony 蓝牙仅缓存模式、清除临时缓存、删除已缓存歌曲等行为不变。
- 蓝牙热点上的 960 字节 TCP MSS 调优覆盖 MP3/FLAC 的渐进播放及整曲缓存，不再仅限 FLAC 流式；真机同曲对照中默认 MSS 的 MP3 约 100–165 KB/s、960 字节 MSS 稳定约 191–208 KB/s（整段链路含协议开销约 1.8 Mbps），见 `cloud-source-quality.md`。

## 构建

- 设备 ARM 构建：`tools/build_cloud_music.sh` 与 `scripts/build_first_install_native.sh` 仍把
  `tools/pan/cloud_music.c` 编译为 `network/cloud-music`；C11 + `-Werror -Wno-misleading-indentation`。
  `build_cloud_music.sh` 不再生成网易验证页面头文件。
- 主机（Windows MinGW UCRT64 可用）：`-DCLOUD_HOST_TEST` 并提供 `ROOT`/`CACHE`/`ACCOUNT`
  运行目录（`ROOT/ca.pem` 为 CA 根证书）。主机版对 `_WIN32` 做了 `rename`/`mkdir`/UTF-8 argv/二进制 fd 兼容，
  这些 shim 不影响设备 Linux 构建。
- 依赖：curl、mbedTLS 3.x（MD5/AES/RSA/base64/CTR_DRBG）、cJSON。`libcurl` 须支持 HTTPS 与 Range。

## 已验证与未验证

**主机实测（2026-12-29，Windows，真实酷狗接口）**：签名搜索（含中文）、新歌速递分页、榜单列表/榜单歌曲、
128k/320k/FLAC 三档取链、三档整曲缓存与 MD5 对账（均与 FileHash 一致）、流式播放（state/公告/最终 MD5）、歌词 LRC、封面下载、
`source-info`、二维码出码与轮询（status=1）、本机 like/unlike/favorites、付费曲目匿名拒绝、无效 id 拒绝。

**ARM 编译检查（静态）**：在 armv7 hard-float / glibc 2.23 目标下以 LLVM clang 18 将 `cloud_music.c`、
`zx300_launcher.c`（含 service.h）编译为目标文件（`-c`，未链接，`-Werror` 通过）；相关 native 测试源码语法检查通过。

**需要在设备/Linux ARM 环境补做**：ARM 交叉链接（`tools/build_cloud_music.sh`、`scripts/build_first_install_native.sh` 的实际链接产物）、
`installer/tests`、native/QML 测试（本机无 Qt、无 Linux `cc`，未运行；仅更新了 `tst_daily.qml`、
`tst_quality.qml`、`tst_session.qml` 与 `test_account_session.c`），以及实机部署验收。

**账号歌单验证范围**：2026-12-30 先用与最终成品同哈希的临时 v8 worker 验证真实登录态，测试期间发现并修复了 `album_audio_id=0` 应跳过并回退到 `audio_id` 的问题；部署后又用设备上已安装的 v8 worker 验证 `/v7/get_all_list`（17 个自建/收藏歌单）、默认收藏/「我喜欢」/自建/收藏歌单歌曲、自建与收藏歌单的分页（含 offset 20 后续页）及多个真实歌曲 ID 的取链可用。未逐一验证所有账号、超过 500 个歌单的截断边界、收藏空副本的 GID/pubsongs 回退、付费歌曲取链与会员音质、`token` 失效/刷新、风控 20028 与长期稳定性。

## 参考

- [MakcRe/KuGouMusicApi](https://github.com/MakcRe/KuGouMusicApi)：签名、设备注册、取链与二维码协议
- [guohuiyuan/music-lib](https://github.com/guohuiyuan/music-lib)：酷狗登录/取链/歌词实现对照
- 本项目 worker 为独立 C 实现（mbedTLS/curl），未打包以上项目的运行时代码。
