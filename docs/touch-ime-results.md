<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# 触屏输入法开发与实测记录

## 2026-12-16 · 81 号设备基线

按工作区 `HANDOFF.md` 连接指定设备，先核实设备树型号、系统和显示输出。SSH 管理通道可用。交叉编译在主机执行，测试程序使用设备临时目录。保留原桌面和原版键盘，避免对正在使用的应用发送测试输入。仅记录合成测试汇总。

| 项目 | 实测 |
|---|---|
| 系统 | Lenovo ThinkView Smart，Debian 13.8，aarch64，内核 7.1.3-msm8953 |
| 桌面 | Mobile，labwc 0.8.3-1，wvkbd 0.15-1，GTK 4.18.6，Pango 1.56.3，xkbcommon 1.7.0 |
| 物理输出 | DSI-1，800 × 1280，60 Hz，正常方向，缩放 1 |
| 中文字体 | `fc-match :lang=zh-cn` 返回 Noto Sans CJK SC。该机未安装 `fonts-wqy-microhei`，需另验镜像字体 |
| 资源快照 | 可用内存 1,193,252 kB，系统分区剩余 4.0 GiB，临时文件系统剩余 867 MiB |
| 原版常驻进程 | 两次读取 `smaps_rollup` 的 PSS 均为 4,304 kB。单调时钟间隔 60.0 秒，`schedstat` 第三列均为 505，期间调度次数增量为 0。未区分可见性，不能据此推算冷启动或精确唤醒次数 |

## 81 号设备离线全拼

使用 Rust 1.100.0、trixie ARM64 交叉库和固定提交 `9677977c315bc8c775b790dd4509f7f92af96041` 构建 MSIME C API 0.1.2。`readelf` 确认 AArch64，依赖 libgcc_s、libm、libc 和动态加载器。quanpin 2.0.41 归档 55,795,054 字节，解包文件总计 102,565,073 字节，传到设备后再次核对发布 SHA256。设备未安装开发包。

`desktop/tests/ime/engine-runner.c` 在临时目录关闭学习和个性化上下文，直接调用 ABI 1.1。每轮按键查询计入 `key_char`、状态和前 32 个候选读取，使用单调时钟，热测 10 次 `nihaoshijie`，每轮 110 键，按最近秩取分位数。未计工作队列、Wayland 和绘制。

| 工作目录 | 初始化 ms | 首键 ms | 热 P50 / P95 ms | 初始化 / 末次 PSS KiB |
|---|---:|---:|---:|---:|
| 空目录 | 527.94 | 2.71 | 0.56 / 0.69 | 23,884 / 45,174 |
| 复用目录 | 64.88 | 2.69 | 0.58 / 0.76 | 23,755 / 45,153 |

两轮均无断言失败。“你好世界”和“西安”均排第一，`nihao` 第九项“你”提交后保留剩余拼音，再选择首项“好”。过期版本被拒绝。歧义音节、退格、长串、取消后空候选通过。每次整句提交后采样，最高值等于末次值，未连续采样峰值。两轮结束时工作目录磁盘占用均为 100,052 KiB，缓存目录均为 0 KiB。空目录初始化明显高于热查询，界面需允许加载期间收起和切回英文。

## 81 隔离 Wayland 会话联调

按交接文档连接 81。临时目录保存交叉编译的 `probe`、`form`、`thinksmart-ime`、`thinksmart-ime-control`、三个 `thinksmart-keyboard*` 脚本和离线资源。前端编译时设置 `IME_PREFIX` 为该目录，库放在 `lib/thinksmart-ime/libmsime_engine.so`，解包的词库放在 `share/thinksmart-ime/`。仅计时版编译时设置 `IME_FRAME_TEST=1`。在该目录执行 `IME_FRAME_TEST=1 python3 -u device.py`，脚本来自 `desktop/tests/ime/`。普通版本去掉计时变量。测试需要 Python 3、labwc、wayvnc、wlr-randr 和 grim。坐标按 81 的 GTK 主题、字体和 800×1280 的初始输出确定。

脚本使用独立的 HOME、运行目录、Wayland 套接字和 headless labwc，渲染器为 pixman。wayvnc 仅监听私有 Unix 套接字。GTK4 表单只报告合成样例匹配编号。未更换设备的默认键盘或修改正式桌面。隔离会话没有桌面总线，GTK 提示无法启动会话总线，表单仍可通过 Wayland 接收输入。

- 探针发现 text-input-v3、input-method-v2、virtual-keyboard-v1、layer-shell 共 4/4。表单获得焦点后自动显示，中文由真实 MSIME 产生。`shi` 下一页与上一页的候选文字区域检查通过。`nihaoshijie` 空格、`xi'an` 点选、合成混合密码、退格修正后回车选择“你好”、数字 PIN 均达到预期值。分段选择的证据来自引擎测试，本轮表单没有验证分段选词。匹配事件只证明曾达到预期值，不证明后续没有多余字符。
- 竖屏截图为 800×1280，中文区从 y=832 开始，字母区从 y=912 开始。旋转后为 1280×800，中文区从 y=448 开始，字母区从 y=512 开始。转回竖屏后恢复原尺寸。未旋转设备的实际桌面。
- 第二个实例返回 3，原实例仍可控制。20 轮收起、重复收起返回 1、显示及按键区像素恢复均通过。隐藏静置 5 秒，`schedstat` 第三列增量为 0。初始英文、加载中文、循环后 PSS 分别为 5,350、29,441、44,789 KiB。
- 回退演练使用临时路径替换后的脚本和包装进程，在可见的新版正常退出后模拟退出码 1。确认切换到真实 wvkbd、重复显示保持可见、收起、再次收起返回 1、重新打开及画面恢复。未在正式桌面做永久切换或直接杀死正在使用的键盘。

| 最后一次完整运行的指标 | 样本数 | P50（毫秒） | P95（毫秒） |
| --- | ---: | ---: | ---: |
| 小写 n 确认到候选帧回调，无主动截图 | 50 | 52.83 | 76.49 |
| 同一指标，另有 VNC 画面采集 | 20 | 43.93 | 60.33 |
| 合成抬起到 VNC 收到变更区域 | 20 | 117.38 | 233.25 |
| show 命令应答 | 20 | 4.64 | 5.37 |
| show 到 grim 读回指定按键区域 | 20 | 47.68 | 51.77 |

使用单调时钟和最近秩分位数。帧回调从输入法确认字母到合成器回调，按组合代次和请求序号关联，仅计时构建输出时长。它不包含触摸采集和物理面板扫描。首轮 grim 候选采样 P95 为 136.44 毫秒，初版带采集的帧回调 P95 为 90.02 毫秒。复用已释放缓冲区并合并短时间内的抬起与候选重绘后，带采集的另一轮仍有 84.46 毫秒。末轮无主动截图的结果低于 80 毫秒，不能据此宣称所有语料和场景稳定达标。

首次部署缺少前端，随后发现临时构建误用系统前缀和先销毁 surface 引发协议错误。修正前缀并先销毁 layer 后重试通过。整栏比对曾在翻回第一页时失败，改为只比较候选文字区域并等待画面更新。重开比对改用固定数字键区域。旧测试曾误删拼音末尾三个字符，该步骤已移至独立的翻页样例。

## 构建与验收边界

`DESKTOP_KEYBOARD` 默认 `stock`。启用时先用 `DESKTOP_KEYBOARD=touch-ime PARTS_DIR=... ./desktop/build.sh` 生成可选包，镜像配置同步设置 `DESKTOP=1` 和 `DESKTOP_KEYBOARD=touch-ime`。本次复用缓存源码、ARM64 库及词库，直接运行 `desktop/ime/build-parts.sh` 在新目录生成包。主机核心测试、前端构建、双桌面双后端及关闭桌面的模板检查、ShellCheck 和私有数据检查通过。`verify-engine-negative.sh` 的正常包通过，10 组缺文件、清单错误、架构和 ABI 等反例被拒绝。

尚未验证无缓存 Rust 编译、完整镜像构建及镜像内校验、远程 CI、实际手指误触对照、跨应用与终端策略、敏感字段引擎调用次数及学习文件变化。保留原版作为默认后端。

## 81 当前桌面：联想、设置与候选栏复测

在 tsbuild 中用 `aarch64-linux-gnu-gcc` 编译 `desktop/tests/ime/core.c` 与 `layout.c policy.c touch.c`，传到 81 临时目录执行 `./core`。用 `CC=aarch64-linux-gnu-gcc PKG_CONFIG=aarch64-linux-gnu-pkg-config IME_PREFIX="$T" IME_KEYBOARD_PATH="$T/new/keyboard.conf" bash desktop/ime/build-ui.sh "$W"` 构建前端；T 是设备已有离线资源目录，W 是构建输出目录。没有替换系统安装。完整桌面构建缺 `gtk4-layer-shell-0`，设置程序和配置命令单独交叉编译通过。

- 英文直接逐字输入，显式点选只追加匹配后缀，避免重复提交整个词。81 上 `engine-runner` 验证 `hel` 的 `hello` 排第 4，原文提交及切回中文通过。当前桌面运行 `IME_COMPLETION_TEST=1 ./form`，用户手动点选、输入空格、切回中文后确认 `hello hel 你好`，停止编辑 500 ms 后表单报告 `final-pass`。该结果在候选栏宽度修正前取得。
- 通过 `./thinksmart-screen --set keyboard_backend touch-ime --set keyboard_suggestions 0`、`--list`、切回 1、非法值拒绝验证临时配置。沿用 `keyboard.conf`，避免设置页和工具栏维护两份状态。`./thinksmart-keyboard switch` 后检查 `status`，原版和新版分派正确，两次 `./thinksmart-ime-control reload` 返回 `ok`。未实测正式设置页与工具栏联动。
- `123` 恢复数字行，两页符号重排保持页码。候选分页曾将实测宽度重写为可用行宽的三分之一。修复前 800 像素竖屏、预编辑区 32 像素的首项 x=40 断言失败；修复后 `ime core ok`，覆盖首项绘制与点击、英文从 x=8 开始、单页不预留翻页键和多页切换。中文预编辑区按实测文字加左右各 6 像素，长串有上限。更新临时前端后 `visible=visible ready=yes`。此前熄屏时 `grim` 抓取失败；进程状态不代表视觉验收。用户在 81 当前桌面确认候选已占满一行，左侧大段留白问题已解决。新版触屏翻页仍待单独确认。

## 81 正式安装与镜像默认值

用户确认新版桌面镜像和 81 默认选择 `touch-ime`，`suggestions=1`。原版 wvkbd 保留作手动切换和故障回退。此前记录的默认 `stock` 是早期方案。构建精简桌面可显式指定 `DESKTOP_KEYBOARD=stock`；关闭桌面时不指定后端或选 `stock`。

81 已更新 `/usr/local/bin/thinksmart-settings`、中文翻译、`/usr/local/sbin/thinksmart-screen`、键盘入口、会话脚本和 IME。旧设置、屏幕程序链接、原入口和翻译备份在设备 `/root/thinksmart-ime-backup-20261217/`。通过 `thinksmart-settings --keyboard` 打开设置，用户确认控件正常。切换后端先收起旧键盘，下一次工具栏调用统一入口读取 `/etc/thinksmart/keyboard.conf`。

首次正式部署只装了前端，设置正确、窗口报告 `ready=yes`，但只有 EN、两种候选均不可用。检查发现正式库和资源目录均不存在。用 `sha256sum -c MANIFEST.sha256` 验证传输，安装到 `/usr/local/lib/thinksmart-ime` 和 `/usr/local/share/thinksmart-ime`，逐文件比对后执行 `thinksmart-ime-control quit`、`thinksmart-keyboard show`。进程映射确认加载正式库，ABI 1.1；测试程序用正式资源和独立缓存验证 `hel` 选 `hello`、保留 `hel`、切回中文选择“你好”。用户确认原输入框的中英文候选都恢复。此次未刷机，不等同于新镜像启动验收。

镜像检查在临时文件系统中运行 `engine-runner`，用实际查询和提交结果判断，不依赖候选的固定排名。`bash image/test-keyboard-config.sh`、相关脚本 ShellCheck 和 ARM64 包校验通过。

2026-12-17 在 tsbuild 独立工作目录构建 Mobile 桌面镜像，复用现有 Shell 和已校验的引擎库，重新编译 IME、设置和配置程序。`DESKTOP=1 DESKTOP_SHELL=mobile`，未显式传入后端；`bash image/build.sh /src/build/ime/formal/clean.env` 返回 `VERIFY OK`。镜像内通过 QEMU 验证 ABI、英文补全与原文提交、切回中文选词，以及 `thinksmart-screen --list` 的 `keyboard_backend=touch-ime`、`keyboard_suggestions=1`。无 Wi-Fi、SSH 公钥或 root 密码预置。宿主机 `build/out/touch-ime-20261217/` 中 `sha256sum -c thinksmart-debian-20261217.img.sha256` 对 `.img` 和 `.img.gz` 均通过。未刷机启动，未验证远程 CI。

## 2026-12-18 · 审核修复回归

- 临时 Wayland 套接字复现了相对显示名下切换原版时标记缺失的问题。`image/test-keyboard-config.sh` 覆盖相对和绝对显示路径、过期标记、切回新版后隐藏启动、启动失败回退和重载失败。配置读取支持等号两侧空白及 CRLF。
- `desktop/tests/ime/run.sh` 覆盖跨越 32 位毫秒边界的隐藏与退格连发、单触点取消、控制路径长度和缺少符号时的动态库释放。第二页重复的反斜杠改为 `±`。主机和 ARM64 的 XKB 测试均能从虚拟键码还原 `±€£¥¢§©®™°`。
- 在主机临时搭建的 `libwayland-server` 会话中，新前端隐藏启动并报告就绪。连接后不发送命令的客户端在 100 ms 后收到 EOF。随后分段发送 `status` 得到 `hidden ready`，分段发送 `quit` 后前端正常退出。ARM64 引擎在新建和复用目录下都能从 `hel` 和 `nihao` 查到 `hello` 和“你好”。
- Mobile 镜像构建返回 `VERIFY OK`，默认 `touch-ime` 且开启联想。宿主机 `build/out/touch-ime-review-20261218/` 中的原始镜像和压缩包均通过 SHA-256 校验。构建容器采用 UTC，文件名仍含 `20261217`。只读比对确认镜像内的 IME、控制程序、设置程序、屏幕配置程序、中文翻译及三个键盘脚本与打包输入一致。旧镜像保留在原目录。

本轮未更新 81 或刷机。设置页异步切换、自动弹出、敏感字段的符号输入和触屏翻页仍待实机复测。

## 物理触屏对照方法

在相同桌面、方向和缩放下轮换 `stock` 与 `touch-ime`。每轮使用五条相同的合成短句，共 215 个目标字符。只在末尾输入和退格，误触后用退格纠正，误改中间文字时重试本句。每个位置保留首次输入值，用最小编辑距离对齐目标，分别统计替换、遗漏、连续重复和其他插入。首击错误率为四类合计除以目标字符数，另报退格次数和最终编辑距离。每句从首次编辑计时至确认，耗时含纠错。手指抖动、屏幕边缘与底部遮挡需由操作者现场评价。自动输入结果单独记录。
