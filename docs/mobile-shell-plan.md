# ThinkSmart View 移动式触屏 Shell 完整开发与部署计划

状态：执行计划。目标设备 Debian 13 arm64、ThinkSmart View CD-18781Y、800×1280、labwc。所有实机修改通过 SSH 用户态部署，不刷写分区、不更换内核。每个阶段有独立验收和回退。

## 1. 目标和约束

- 保留 Debian、labwc、Wayland、XWayland、NSGo、Flutter、声音服务与硬件设置。
- 最终停止运行 Waybar 和 rofi。一个 ThinkSmart Shell 进程实现状态栏、应用列表、快速控制、最近任务和通知 UI。
- 应用前台时无常驻顶部/底部面板，普通窗口无 labwc 标题栏并最大化。输入法出现时 Layer Shell exclusive zone 让应用让出空间。Fullscreen 视频单独验证。
- 返回、Home、应用列表都不能杀应用。正常关闭须走窗口关闭请求并允许应用保存确认。
- UI 使用 GTK4 和 libgtk4-layer-shell0。开发头文件只在构建机。保留 GTK3，因为 NSGo 的 GStreamer Wayland 视频插件依赖 GTK3。仅移除 nm-connection-editor。
- 保留独立于 UI 的物理键、USB/SSH 恢复入口。Shell 崩溃不得造成黑屏。
- 不能在无人看护时重启 labwc。切换之前验证新 Shell、应用切换、回退配置。

- 默认自动旋转，可固定竖屏或横屏。窗口、触摸坐标和边缘手势随 DSI-1 同步调整。
- 自动息屏和靠近唤醒由独立的 thinksmart-screen.service 负责，Shell 重启不改变策略。

### 自动息屏和靠近唤醒

1. 在「设置 → 显示 → 自动息屏」中选择 2、5、10、20、30 分钟或 1 小时，默认 2 分钟。亮屏时鼠标移动、触摸、按键、屏幕实际旋转和接近检测均重新计时。距离最近一次活动达到选定时长才关闭面板，系统、音频和网络继续运行。
2. 触摸、按键或靠近可唤醒面板。持续检测到靠近时保持亮屏，离开后重新计时。通知不重置计时。传感器不可用时按输入空闲时间息屏。
3. VCNL4200 的 IIO 小数读数乘以 16 还原为计数。连续两次达到 55 或以上判定靠近，连续两次降到 42 或以下判定离开。息屏时每 500 ms 采样，亮屏时每秒采样。
4. 设置中的显示页管理 /etc/thinksmart/screen.conf。默认 idle_timeout_ms=120000、proximity_enabled=1、blank_mode=dpms。测试后恢复原配置，超时为 0 会禁用自动息屏。

## 2. 实机基线和已完成事项

2026-12-15 检查 81：labwc 0.8.3-1、Waybar 0.12.0-1、GTK 3.24.49-3、GTK 4.18.6+ds-2；Waybar RSS 约 47 MiB，labwc 约 58 MiB。截图显示 Waybar 36 px、server-side decoration 68 px。活跃窗口是 foot，PID 850。

备份目录 `/root/ts-shell-before-20261215-090630` 已创建，包含 labwc 配置。另有 `/root/.config/labwc/rc.xml.before-shell`。GTK3 Layer Shell 原型只在 `/tmp` 短测后停止，未启用服务、未更改桌面配置。此处描述切换前的基线。81 已切换到移动 Shell，见第 9 节。

切换前的风险事项：`thinksmart-home.sh` 会给 GUI 进程发送 SIGTERM，实机 vol+ 与 vol− 同按触发此动作。镜像 watchdog 的 `--close-all` 也会关闭窗口。新 Home 语义上线前必须移除此行为，严禁复用。

## 3. 架构

```text
labwc (保留)
├── ThinkSmart Shell，一个 GTK4 + gtk4-layer-shell 进程
│   ├── 隐藏时的顶边触摸区
│   ├── 短下拉工具栏与 app 标题
│   ├── 长下拉通知/快速控制中心
│   ├── 左边缘返回识别
│   └── Desktop Notifications D-Bus 服务
├── 原生 Wayland/XWayland 应用
├── ThinkSmart Settings (GTK4)
├── thinksmart-screen，复用硬件显示/亮度/音量控制
└── wayvnc，保留 localhost 维护通道
```

实现语言 C，采用 GTK4、libgtk4-layer-shell0、GIO/D-Bus、wlr-foreign-toplevel-management 和 GDesktopAppInfo。复用 `desktop/src/thinksmart-launcher-watchdog.c` 的协议构建方法，将 toplevel 状态逻辑拆成模块。不要拆成多个常驻 UI 进程。隐藏时事件驱动、不轮询、不持续重绘。

普通应用采用 `serverDecoration=no` 和 maximize，不全局强制 fullscreen。Shell 是一个 overlay layer surface，平时不占工作区。应用自己的 GTK HeaderBar、网页导航、Flutter AppBar 属于应用内容，只能对自有应用另行调整。

## 4. GTK3 保留与旧 UI 清理

已运行模拟 `apt-get -s purge nm-connection-editor libgtk-3-0t64 libgtk-layer-shell0`。计划会删除 GStreamer plugins-bad、Waybar、GTK3 common、libgtkmm、libnma 等。不能照单执行。已安装 `gstreamer1.0-plugins-bad`、`gstreamer1.0-gtk4`、`libgtk-4-1`，NSGo 视频路径仍需保护。

先按以下步骤复核：

```sh
apt-get -s install libgtk4-layer-shell0
apt-mark manual gstreamer1.0-plugins-bad gstreamer1.0-gtk4 libgtk-4-1
apt-get -s purge nm-connection-editor libgtk-3-0t64 libgtk-3-common libgtk-layer-shell0 libgtkmm-3.0-1t64 libnma0 libdbusmenu-gtk3-4
apt-get -s autoremove
```

模拟结果不能删除 gstreamer1.0-plugins-bad、gstreamer1.0-gtk4、libgtk-4-1、libgtk4-layer-shell0、NSGo 文件、Mesa、labwc、Wayland 或音频组件。若仍显示视频插件将被删除，先标记/显式保留仍在用的插件包，再模拟。不要 purge GStreamer 全包。执行前保存 dpkg 包状态和 apt-mark。确认 GTK3、GTK4、NSGo 和 Venus 视频回归正常。Wi-Fi 配置改用已有 `thinksmart-settings --wifi`。

rofi/Waybar 先停用 autostart 和 watchdog 行为，不立即 purge。XWayland 仍需单独验证。Shell 稳定后盘点 rofi 依赖，再决定是否移除。GTK4 已在系统中，运行时仅新增 GTK4 Layer Shell 动态库，开发文件不进入镜像。Flash 体积、RSS/PSS 和 idle CPU 均实测，避免推断。

## 5. 分阶段开发

### 阶段 0：基线和恢复入口

1. 导出 labwc、autostart、Waybar/rofi、watchdog、按键/Home 服务状态、包清单、版本文件，记录 SHA-256，备份 chmod 0700。
2. 演练 USB/SSH、WayVNC 转发和物理按键恢复。
3. 将 Home chord 改为只请求 `thinksmart-shell show-apps`。Shell 尚未切换时先演练 chord 不杀 foot。确认两键及单键事件语义。
4. 记录应用窗口、显示休眠、亮度、音量、Wi-Fi、RSS、磁盘空间和视频样例。

放行条件为远程/物理恢复可用，Home 不会终止进程。

### 阶段 1：GTK4 Shell 最小窗口

1. 在已运行桌面里并行启动 GTK4 Layer Shell overlay，namespace `thinksmart-shell`，keyboard mode none，exclusive zone -1。创建与输出同尺寸的 overlay surface，通过 Wayland input region 仅放行边缘和当前可见面板的触摸区域，平时可见内容约 0 px。
2. 先做调试 UI，显示恢复按钮。验证字体、尺寸、图层、无标题栏，再进入隐藏模式。
3. 增加 `--diagnostics`。只记录手势类别、app id 和 panel state，不记录输入、通知等文本。
4. 处理 SIGTERM 和 D-Bus 名称释放。Shell 退出后 watchdog 检测并恢复经典桌面。

验收：不重启 labwc 可启停；边缘以外触摸透传；不拦截全屏输入；崩溃可恢复。

### 阶段 2：应用发现、任务切换和去装饰

1. 订阅 toplevel 的 app_id、title、state、parent、output、closed，按 stable recency 排序。
2. 从 XDG desktop entries 加载应用，尊重 Hidden/NoDisplay/OnlyShowIn/NotShowIn 和 desktop file 优先级，使用 GDesktopAppInfo 启动。
3. 点击任务时请求取消 minimized 并 activate(seat)，等待状态回报。按窗口 handle 区分同 app 的多个窗口。
4. watchdog 由 Shell 提供桌面状态。最后窗口关闭后呈现应用列表。Shell 连续失败时恢复经典 Waybar/rofi。
5. 先只对 foot 新窗口测试 serverDecoration=no + maximize。检查 dialog、固定尺寸和 parented window。

验收：切换 terminal、NSGo、GTK Settings；foot 命令保持运行。关闭用正常 close request 并保留保存确认。无 kill 和 close-all 路径。

### 阶段 3：系统工具栏和控制中心

短拉栏包括返回、app 标题/图标、时间、Wi-Fi、键盘、更多。标题跟随激活窗口更新并截断。空闲后收起，不抢焦点。长拉面板提供 NetworkManager 状态及 Settings Wi-Fi、亮度、TAS5782M 音量、键盘、勿扰、通知。调用既有 `thinksmart-screen` 和硬件 mixer，滑条去抖并读回值。后端失效时禁用相关控件并显示状态。

验证 GTK4 layer-shell anchor、尺寸和 exclusive zone 在显隐时正确恢复。若同一个 surface resize 无法平滑改变工作区，先确保 UI 可用，重排动画留后。

### Rotation and input acceptance

The control center has one row for Wi-Fi, Settings and rotation. The rotation button cycles through
Auto (default), Portrait and Landscape. Confirm persistence after Shell restart. In Auto, test upright,
both landscape directions and upside down. Flat and diagonal positions should retain the last stable
orientation. Test the top pull and left Back from the new logical edges after each rotation.

On the final build, WayVNC switched the button through portrait, landscape and auto. A temporary GTK4
window resized to 1280 × 800 and then 800 × 1280. Linux uinput taps reached the window at (1279, 450)
and (880, 799) in landscape and (799, 450) and (400, 1279) in portrait. Top and left test points did
not reach the application. This test covers compositor routing with a virtual device. The built-in
controller and the BMA253 X-axis sign still need physical confirmation.

### 阶段 4：边缘手势

| 手势 | 初始区域 | 初始阈值 | 动作 |
|---|---:|---:|---|
| 顶部下拉 | 顶部 14 px | 40 px | 工具栏 |
| 顶部继续下拉 | 顶部 14 px | 累计 140 px | 通知/快捷控制 |
| 左边缘右滑 | 左侧 12 px，避开底部透传区 | 72 px | 返回 |

Shell 只占用顶部 14 px 下拉区域和左侧 12 px 返回区域。右侧 12 px 与底部 18 px 始终从 Shell 输入区域剔除，让触摸直接交给应用。应用面板展开时也保留这两条透传区域，左下角返回区止于底部透传带上方。状态机需处理 touch id、轴锁、主轴位移大于横纵另一轴 1.5 倍、多触点、cancel、熄屏、OSK 和 VNC pointer。顶部右角与底部角落归应用处理。

验收：每个方向 30 次至少 29 次识别正确；应用内部滚动 100 次无误触；VNC 鼠标单测。

### 阶段 5：导航返回语义

优先级为关闭系统面板 → 取消中文预编辑/收 OSK → 对当前窗口调用自有应用 Back D-Bus API → 受控的 app-specific action → 应用列表。`org.thinksmart.Navigation` 的 Back 返回 handled/at-root/unsupported，按当前窗口定向并设置超时。浏览器可按 app id 映射 Alt+Left。foot、Vim、未知 app 不发 Escape/Alt+F4。返回根路由显示列表。关闭应用是单独操作，走 Wayland close request。

### 阶段 6：通知

先查已有 `org.freedesktop.Notifications` owner，不抢占。实现 GetCapabilities、GetServerInformation、Notify、CloseNotification、替换 ID、动作、expire 和关闭信号。转义文本，不执行通知提供的命令。弹出不抢焦点，通知历史先仅内存保留 30 条。用 notify-send 测试替换、动作、勿扰和清除。

### 阶段 7：停用旧 UI，保留 GTK3

阶段 0–6 全部通过后停用 Waybar/rofi 的启动路径。GTK3 和视频插件继续保留。移除 Waybar/rofi autostart 与旧 watchdog 路径，软件包先留作回退。Shell 连续运行一周再审查 rofi 是否可卸载。

### 阶段 8：镜像集成

增加 `DESKTOP_SHELL=classic|mobile`。依选择安装 runtime 与配置。更新 image/verify.sh 检查 GTK4 Layer Shell、Shell/service、labwc 规则、回退、GStreamer/GTK4。classic 模式继续可构建。镜像不能包含开发头文件、用户数据、机器密钥或实机备份。

## 6. 部署至 81 的事务流程

1. 本地构建 ARM64 binary/config，启用 `-Werror`、静态检查、readelf 架构检查。上传到 `/tmp/thinksmart-shell.new` 并核对 SHA-256。
2. 在设备检查 `ldd`。运行 smoke-test，不覆盖稳定文件，不启用 systemd service。通过 grim/WayVNC 截图并手触测试，保持 foot。
3. 安装版本化 binary、配置、用户 service。保留 `classic` target，service 只能在 labwc session/D-Bus 中启动。
4. 先改 foot 窗口规则，测试新窗口。验证 dialog、文件选择器和警告框。
5. 切换 autostart：停止正常启动 Waybar、rofi 和旧 launcher watchdog，启动 Shell 与 WayVNC。Home 只展示应用列表。watchdog 在 Shell health 失败时恢复经典 UI。
6. 稳定后验证 NSGo/Venus 视频、Wi-Fi、声音、亮度、键盘、VNC。GTK3 不清理。
7. 冷启动和恢复入口通过后才讨论是否重启 labwc。首选当前版本支持的 reload。若必须 restart，仅维护窗口、有现场人员且远程会话持续可控时进行。确认 foot 进程存活。

每阶段先运行 30 分钟再晋级。不要在测试不通过时自动 purge 旧组件。

## 7. 验收矩阵

| 范围 | 测试 |
|---|---|
| 启动/恢复 | 冷启动 3 次、Shell 崩溃/配置错误、SSH/USB 恢复、经典 fallback |
| 布局 | 800×1280、无常驻栏、dialog、fixed-size、应用 HeaderBar、OSK、fullscreen 视频 |
| 任务 | 新开/重复启动/切换/多窗口/拒绝 close/最后窗口/后台任务 |
| 返回 | Shell 面板、OSK、GTK、NSGo、Flutter、浏览器、foot/Vim/未知应用 |
| 手势 | 顶边与左边手势、右边与底边透传、角落、滚动、slider、键盘、WayVNC、cancel、多指、熄屏唤醒 |
| 通知 | send、replace、dismiss、action、expire、勿扰、历史 |
| 息屏与唤醒 | 横竖屏各测两分钟关屏、靠近唤醒、持续靠近超过两分钟、离开后关屏、触摸和按键唤醒、通知不唤醒、传感器失效回退 |
| 硬件 | NM Wi-Fi、亮度 10–100%、功放最小/常用/最大、OSK、屏幕休眠 |
| 回归 | GTK4、XWayland、NSGo/Venus 视频、Mesa、音频 |
| 资源 | idle CPU、RSS/PSS、Flash 增量、启动延迟、手势反馈、40 分钟压力 |

首版门槛为无应用被误杀、无内部触控误判、手势至少 29/30 成功、切换确认正常、Shell 崩溃 5 秒内可恢复经典入口，视频/GTK4 无回归。资源门槛依实测记录，不预设猜测。

## 8. 回滚

### 仅停止 Shell

禁用用户 service，恢复 classic Waybar/rofi/watchdog。确认之后再退出 Shell，不杀应用进程。

### 恢复经典桌面

恢复 `/root/ts-shell-before-20261215-090630` 中 labwc、autostart、面板和 watchdog 配置。校验 XML/shell syntax。Home chord 仍保持安全语义，不恢复对应用 SIGTERM，除非另有明确设计。停 Shell、启经典 UI，保持远程会话再 reload。

### GTK3 回退

恢复 Waybar、rofi 和经典 watchdog 配置。GTK3 作为视频依赖持续安装。应用 Wi-Fi 配置继续用 Settings/NM。

## 9. Device validation log, 2026-12-15

The test desktop starts the GTK4 shell through labwc autostart and a systemd user unit.
The original labwc session stayed up. The former Python key service is disabled. The screen daemon
initially ran with blanking disabled for testing. The two-minute timeout has been restored.

| Check | Result |
| --- | --- |
| ARM64 builds | Debian 13 cross build passed. The deployed binary was cross-built with Clang and checked by SHA-256. |
| Window layout | New foot occupied 800 × 1280 without a panel or server title. Older windows may keep their decorations. |
| Navigation | Home kept the original terminal. Activated foot and NSGo in both directions. Closed test windows individually. Settings Back navigated from Wi-Fi to display and then tasks. |
| WayVNC | Top short/long pull and left Back were exercised remotely. Bottom swipe is intentionally removed. The source input-region tests cover both portrait and landscape right/bottom pass-through. Physical touch and edge leakage still require an on-device finger test. |
| Recovery | Single crash restarted the shell. Three rapid failures started the classic watchdog and Waybar. Terminal, Gallery and Settings survived. |
| Controls | Changed and restored brightness and amplifier volume. Ten successive brightness changes reached sysfs after the persistent SIGHUP fix. Back hid wvkbd. |
| Notifications | D-Bus replacement retained the ID. ActionInvoked, dismissal, expiry, clearing and quiet mode tested. |
| Packages | Removed nm-connection-editor. Verified the GTK3-backed GStreamer package. The parser, GTK4 sink and Venus decoder loaded and decoded 40 frames with Venus. Full B-frame file drain timed out as documented in known-issues.md. |
| Memory | One post-interaction sample showed approximately 75 MiB RSS and 40 MiB PSS. Steady-state profiling remains open. |
| Edge input and rotation 2026-12-15 | The deployed ARM64 build is `6ae1bba4fe4e03ea955f67a28c0353caafca8b632d9e5b5601a25f0363b965d8`. Existing foot and Gallery processes survived the restart. Right 12 px and bottom 18 px are outside the Shell input region. The controller is `generic ft5x06 (09)` at `/dev/input/event2`. The Shell owns automatic rotation and the mode in `/etc/thinksmart/rotation.conf`. The labwc touch map targets DSI-1. A test window received synthetic touch coordinates after the mapping change. Physical touch alignment and rotation in both directions remain open. |

### 81 后续验证记录

- 最后输入后约 117 秒面板仍亮，约 123 秒读到 DSI-1 的 DPMS 状态为 Off。服务已启用开机启动。
- 通过临时调整阈值，用实际 IIO 数据验证了靠近唤醒、保持亮屏和离开后再次息屏。已恢复 55/42。默认阈值下真人靠近的有效距离和误唤醒率待实测。
- 通知压力测试持续 2401 秒，完成 472 轮。80 次采样面板均为 Off，Shell PID 未变，PSS 从 35772 KiB 到 35780 KiB。
- 已恢复自动旋转。WayVNC 和虚拟触摸验证了横竖屏窗口尺寸及边缘坐标。
- 在 81 上用 uinput 测试 Shell 4ca75d20。竖屏和横屏各完成顶部短拉 30/30、长拉 30/30、左边缘右滑收起面板 60/60。逐项核对诊断日志与面板顺序。每个方向应用内上下滑动的 100 个起点均送达 GTK 测试窗口，没有触发 Shell 手势。竖屏首次虚拟触摸唤醒了面板。此项未覆盖实体手指或应用内返回导航。
- 用 GDK_BACKEND=x11 启动 GTK 测试窗口。XWayland 下竖屏为 800×1280，右边与底边分别收到 (799,450)、(400,1279)。横屏为 1280×800，收到 (1279,450)、(400,799)。两种方向的内部点均为 (300,450)。已移除临时服务配置，恢复普通模式，labwc、Gallery 和四个 foot 进程存活。
- mobile 与 classic 的 ARM64 镜像均通过 VERIFY OK。81 保留 /var/backups/thinksmart-shell/ 回退备份、GTK3 视频依赖和经典桌面恢复入口。
- NSGo Gallery 的 Video 页默认暂停。点击播放后，GStreamer 图确认 Venus 硬解进入 PLAYING，测试进程打开 /dev/video1。26 次采样中视频中心仅有 5 个不同画面，随后重复交替两个画面，未重新进入 PLAYING。仅在对照进程禁用 v4l2h264dec 后，avdec_h264 在 44 秒内进入 PLAYING 7 次，26 次采样有 19 个不同画面。硬解循环未通过，系统保留默认硬解。样例默认静音，日志有 OpenAL PipeWire 和 GDK YUV 色彩警告。参见 [复现方法](known-issues.md#video)。
- 待验收项包括机身实际旋转、手指和物理按键唤醒、三次冷启动及长时间音视频回归。按观察期复核 rofi 清理条件。

### 2026-12-16 控制中心与息屏回归

81 的 Shell 已更新为 179071fd6d6c5e06dc793f4a311359c76d0b1b2f951e5c91599d9c6aaa20f93d。发送通知前后，800×1280 截图差异仅出现在通知区域。拖动亮度时关闭通知，滑条继续从 50% 移到 79%，测试结束恢复到 50%。跨分钟时顶栏截图仅时钟末位变化。Shell 重启前后的四个 foot、Gallery 与 labwc 进程保持不变。

移动镜像重新构建通过 VERIFY OK，接近唤醒默认开启。构建根目录和 81 运行中的 Shell SHA-256 一致。原始镜像和压缩包均通过 sha256sum 校验，未刷入设备。

#### 移动镜像播放组件补验

旧构建 mobile.nseZNr 在 AIRPLAY=0 时缺少 GStreamer。替代构建 mobile.RSnjFL 使用完整 Debian 插件包，保留 libgstgtkwayland.so。ARM64 镜像通过 VERIFY OK，QEMU 下 gtk4paintablesink、h264parse、qtdemux、playbin3、avdec_h264、alsasink 和 video4linux2 七项加载检查全部通过。原始镜像和压缩包 SHA-256 均通过校验。读取两份镜像 ext4 超级块，根分区已用空间从 1008.7 MiB 增至 1229.0 MiB，增加约 220.3 MiB。镜像提供播放依赖，Gallery 仍由用户单独安装。

81 上通过用户级 desktop 文件仅对 Gallery 设置 GST_PLUGIN_FEATURE_RANK=v4l2h264dec:NONE。使用 GDesktopAppInfo 重新启动测试实例并点播放，观察到 7 次 avdec_h264 进入 PLAYING，原 Gallery 实例保留。系统 Venus 排名仍为 257。该变通保留了其他应用硬解，不能证明驱动的 EOS 问题已解决。

#### 40 分钟并发结果

使用 480 段无 B 帧的 5 秒裸流连续输入。2401 秒内采样 477 次，亮屏 66 次、息屏 411 次。第 120 秒首次关屏，第 452 秒因控制中心测试唤醒，第 669 秒再次关屏。各采样间 ALSA 硬件指针和视频帧数持续增加，音频错误日志为空。最后一条 FPS 记录为 71989 帧、平均 30 fps、报告丢帧 0。未收到 EOS，额外等待 20 秒后超时退出，返回码 124。后台持续处理通过，文件结束未通过。脚本后续已增加显式 EOS 和丢帧检查。

#### 重跑并发测试

在设备 Wayland 会话内运行 [screen-av-soak.sh](../desktop/tests/screen-av-soak.sh)。准备一段 5 秒、1080p30、无 B 帧的 H.264 Annex B 裸流。测试使用默认 ALSA 输出，需空闲声卡。默认将片段连续送入同一解码器 480 次。开始时通过虚拟 Shift 唤醒屏幕，随后让设备按默认策略自动息屏。

```sh
export XDG_RUNTIME_DIR=/run/user/0 WAYLAND_DISPLAY=wayland-0
bash desktop/tests/screen-av-soak.sh /tmp/ts-av.h264
```

脚本输出的临时目录内，samples 每行记录秒数、面板电源、ALSA 硬件指针与视频帧数。audio 记录播放错误，video 记录 FPS、丢帧和 EOS。分别核对息屏后计数是否增长、播放结束是否正常退出。使用静音 PCM 与同步 fakesink，只验收后台播放链路。实体扬声器听感、NSGo 窗口显示和循环播放需单独测试。

### 81 按键与恢复实测（2026-12-16）

- 机身音量加来自 gpio-keys，音量减来自 pm8941_resin。用两个独立 uinput 设备模拟后，息屏时第一次音量减使 DPMS 从 Off 变为 On。随后分别单按两键，测试窗口保持前台。先加后减、先减后加都显示应用列表，点击返回后回到原窗口。测试只覆盖软件事件路径，实体按键的接触和时序待确认。
- 临时用失败命令代替 Shell 启动命令。从请求重启开始计时，4.03 秒发现 Waybar 进程，4.84 秒已截到 36 px 顶栏。仅在恢复单元内限制 PATH 模拟没有旧 UI 的移动镜像，3.46 秒恢复服务进入 active，4.19 秒已截到 foot 窗口。停止恢复终端时子进程收到挂断，systemd 报退出码 230，测试结束已重置。两项均为单次测量。已清理运行时覆盖，Shell active，恢复服务 inactive。原 labwc、四个 foot 与 Gallery 的 PID 均未变。

### 现场验收方法

在构建机的仓库目录运行下列命令。观察脚本只读取内置按键状态、传感器、显示方向和 DPMS，记录到构建机。它不会改动设备配置或模拟输入。

```sh
ssh root@99.99.1.81 'python3 - --seconds 600' < desktop/tests/observe-panel.py | tee panel.csv
```

1. 先保持静止、遮挡物远离设备，等 DPMS 变成 Off。81 的一次 8 秒基线采样得到 7–13 counts，不能用这次读数推断距离。
2. 不碰屏幕，分别在 50、30、20、10 cm 停留，记录首次亮屏时的实际距离。保持靠近超过两分钟，确认没有关屏。离开后确认约两分钟关屏。重复三轮并记录误唤醒。脚本采样时刻与守护进程相互独立。
3. 按音量键唤醒，分别测试单键和双键。为避免漏采，测试时每次保持至少半秒。核对 up/down 列及屏幕实际显示。验证双键进入应用列表且原窗口内容保留。
4. 竖直、左右横放、倒置各保持至少 3 秒，观察 transform 和画面是否同向。平放及斜放应保留原方向。逐个方向触摸边角、顶边下拉和左边右滑。再检查固定方向不随机身改变，结束后恢复自动模式。
5. 三次冷启动须有现场人员确认恢复入口可用后分别执行，逐次记录开机至桌面耗时、触摸、按键、息屏、靠近唤醒与方向。重启 Shell 不计作冷启动。

### 2026-12-16 键盘、对话框和多点触摸复验

- 在 81 上打开 GTK4 输入窗口。wvkbd 展开后，0° 和 180° 下窗口为 800×1030，90° 和 270° 下为 1280×550。四个方向均让出 250 px。回到竖屏收起键盘后恢复到 800×1280。测试使用输出变换，未实际转动机身。
- 360×240 的独立固定窗口和带父窗口的模态对话框保持原尺寸。模态对话框获得输入焦点。点击最近任务的关闭按钮时，应用收到 close-request 并拒绝关闭，随后仍能接收输入。
- 修复第二根手指在第一根手指超过下拉阈值后落下会触发控制中心的问题。仅在触摸结束或鼠标松开时提交动作。81 的 Shell SHA-256 为 241fbcd7cbb889e10a8a7fbb067839309ad8f2c6f233f7396d7f9ee6ab7c88cf。
- [多指回归脚本](../desktop/tests/multitouch.py) 在设备竖屏下执行，需要启用 Shell 的 --diagnostics 参数，前台放置测试窗口，确保没有展开面板。脚本分别在下拉前后加入第二触点，两次均未弹出面板。最后一次单指下拉打开控制中心，测试后需收起。WayVNC 鼠标下拉及点击返回也通过。
- 新版横竖屏各验证短拉 30 次、长拉 30 次、收起面板 60 次。诊断日志的动作与面板序列全部符合预期，应用内 100 次上下滑动起点均正确送达。已移除运行时诊断配置，恢复自动旋转，labwc、Gallery 与四个终端进程保持不变。

### 2026-12-16 空桌面与应用列表复验

- 在 81 上通过独立 D-Bus 会话、无屏 labwc 和临时 WayVNC Unix 套接字运行 [last-window.sh](../desktop/tests/last-window.sh)。命令为 `ssh root@99.99.1.81 'bash -s' < desktop/tests/last-window.sh`。测试使用 800×1280 虚拟输出和隔离的 XDG 应用目录，保留现有桌面和所有应用。
- 加入 Hidden、NoDisplay、OnlyShowIn=KDE、NotShowIn=labwc 和同名系统启动项后，应用列表区域与单个启动项的基准截图一致。两次点击均启动用户级条目指定的 ts-life 终端。关闭最后窗口后，两次均回到空任务的应用列表。两次日志中从收起任务面板到再次请求显示列表的间隔为 13 ms 和 12 ms，未测量物理屏幕的显示延迟。
- 修复没有 DSI-1 时反复请求旋转的问题。Shell 按 GDK 显示器列表启停传感器采样，自动模式下旋转命令失败后等待 10 秒再试。无屏会话没有旋转错误。81 输出固定横屏为 90°，恢复自动后为 normal，实际拔插和机身方向仍待现场验证。部署 Shell SHA-256 为 32963c70a55c9b7e7e78382b6621da95350c80c548bd71437331f49d673223ea。

### 2026-12-16 工具栏与屏幕策略复核

- 81 已部署 Shell ff7ade3aaee0c6988798b233f0ee7e471e0dc7b81205126059320b8760935aec。工具栏按前台窗口的 app_id 查找桌面文件，设置单独映射。Gallery 使用通用 GTK Application 标识，需同时匹配 NSGo 画廊标题。无法识别的窗口显示通用图标，通知摘要显示信息图标。竖屏短拉截图可见图标、标题和按钮。独立会话关闭最后一个窗口后两次均回到应用列表。
- 81 和镜像默认配置均启用两分钟空闲息屏和接近检测。若设备长期亮屏，先检查 /etc/thinksmart/screen.conf 中 idle_timeout_ms 是否误设为 0，再检查 thinksmart-screen.service 和接近计数。计数持续超过进入阈值时，遮挡传感器的物体也会保持亮屏。
- 竖屏复测，虚拟触摸唤醒，03:36:22 截取工具栏，03:38:22 观测到 DSI-1 的 DPMS 为 Off。记录的接近计数为 8–9。此次未修改生产阈值。

### 2026-12-16 Wi-Fi 与横屏息屏复测

- 81 的 Shell 已更新为 49164220dc815f1757934ddf7427702b537e25aef0467428ce4ef33e20e82122。打开面板时异步订阅 NetworkManager 的设备变化，关闭时释放。使用无线设备的连接状态，忽略已连接的以太网设备。原有 labwc、Gallery 和四个 foot 进程均保留。
- [Wi-Fi 测试](../desktop/tests/wifi.py) 在构建机的私有 D-Bus 上，验证服务缺失、离线、连接中、已连接、断开、禁用和服务重新上线。81 上的真实网络保持连接，未做断网测试。
- [横屏回归](../desktop/tests/screen-landscape.sh) 使用 wlr-randr 将 DSI-1 变换到 90°，保持 120000 ms 超时。将接近阈值临时改为 2/1 后唤醒，随后的 125 秒内每五秒采样均为 On。恢复 55/42 后 122 秒观测到 Off。设备缺少 gdbus，改用 busctl 单独补测通知和按键。横屏发送通知三秒后仍为 Off，虚拟 Shift 唤醒成功，输出恢复 normal。实际转动机身和真实人体距离待现场验证。
- [传感器失效测试](../desktop/tests/screen-no-sensor.sh) 仅在屏幕服务的挂载命名空间内隐藏 IIO。服务记录找不到接近传感器，按键后 121 秒自动关屏。测试后删除了临时配置，确认服务再次可见传感器。此轮在增加输入热插拔监听前运行。
- 发现按三秒周期发现输入设备时，刚创建的临时触屏可能在扫描之前消失。屏幕服务增加 inotify 监听，保留定期扫描。将 [热插拔测试](../desktop/tests/screen-hotplug.py) 与 multitouch.py 放在设备同一目录，竖屏运行。测试把空闲时间临时缩到三秒，五次关屏后新建触屏，等待 350 ms 后单次触摸，五次均唤醒。已恢复 120000 ms。单独尝试 wlopm 外部关屏时有报错，未作为验收依据。
- 81 上工具栏打开后可观察到 Shell 的系统总线连接，收起后连接释放。隐藏状态一分钟内四次 RSS 为 67136 KiB、PSS 为 32508 KiB，累计用户和内核 CPU 时钟未增长，采样精度为 10 ms。
- 新镜像构建目录为 build/mobile.EvSNLZ/out，VERIFY OK，img 与 img.gz 均通过 sha256sum -c。构建根目录与设备运行中的屏幕服务 SHA-256 均为 5299bfe64993b382503688d24da22e33da726c1ef5507d4f40c8b815235f840b，Shell 版本与本节一致。未刷写设备。

### 2026-12-16 全屏视频与返回导航

- 81 在竖直自动模式下运行 [fullscreen.py](../desktop/tests/fullscreen.py)，旁边需有 multitouch.py。使用 GStreamer videotestsrc 生成 640×360、15 fps 的移动球，waylandsink 申请全屏。按 normal、90、180、270、normal 顺序切换输出。五次均通过画面黑边、视频区域主色和帧变化检查，虚拟触摸短拉可见工具栏，左边缘右滑后恢复播放画面。450 帧测试进程正常退出。首次设置 fullscreen 属性时出现 gst_wl_window_ensure_fullscreen 断言，单独运行 gst-launch 也能复现。没有验证 Venus 解码或实际机身翻转。
- [last-window.sh](../desktop/tests/last-window.sh) 在隔离的 labwc 会话内运行真实 foot 和 vi。Vim 插入模式下输入 before，左边缘右滑打开任务列表，再右滑收起，继续输入 after。保存内容精确匹配 beforeafter 和换行。
- labwc 默认拦截 Alt+Left。修复前，Wayland 日志显示 Alt 修饰状态发生变化，客户端未收到方向键。移动配置清空 A-Left 绑定后，firefox 和 chromium 两个测试 ID 各收到一次 Alt+Left。unknown-client 和 flutter-test 只打开任务列表，没有收到额外按键。上述四个客户端采用 foot 模拟 app_id，尚未覆盖真实浏览器历史导航或 Flutter 应用内部路由。
- 81 备份并热加载 rc.xml，未重启 labwc。新配置 SHA-256 为 dd97a12382152fd28fc1fe2cf68d4027e64f67e20ed95fc6142bd8782797992b。基于上一版镜像的独立副本更新移动配置，目录 build/mobile-back.aNom9A，重新运行 image/verify.sh --clean，通过包含浏览器返回绑定的检查。

### 2026-12-16 Debian Firefox ESR 真实页面返回

- 81 临时解包 Debian arm64 Firefox ESR 153.9.0esr 和 libevent。使用独立网络命名空间、临时配置、无屏 labwc 和私有 WayVNC。修复前，真实 app_id 为 firefox-esr，左侧右滑误开任务列表。Shell 将该标识加入浏览器白名单后，800×1280、1280×800 下分别验证本地绿页、点击进入红页、右滑回到绿页。每个状态检查页面中 100×100 像素，目标颜色占比超过 95%。使用虚拟指针，未实测实体触摸。
- 候选和已部署版本分别通过真实浏览器测试。已部署版本另通过 Vim 插入模式、最后窗口关闭和五种应用标识的按键回归。运行方式见 [desktop/README.md](../desktop/README.md)。已清理临时包和配置，镜像没有新增浏览器依赖。Chromium 与 Flutter 仍只验证了应用标识路由。
- 最新镜像目录 build/mobile-esr.6gRsSB。更新移动配置和 Shell 后通过 image/verify.sh --clean 与原始、压缩镜像校验。镜像及 81 上 Shell SHA-256 均为 5b1a2c0c716fd1f1defc923c0f800322bc37e2179a3cfe6e2c140235eb5cf871。

### 2026-12-16 Flutter ARM64 实机返回与旋转

- [两页样例](../desktop/tests/flutter/lib/main.dart) 使用 Flutter 3.50.1、Linux ARM64 debug 引擎及 GTK3 FlView，运行日志确认 Impeller OpenGLESSDF。构建步骤见 [desktop/README.md](../desktop/README.md)。精简的 fl_application_new 启动器在本次测试只绘制了左上角区域，改用 SDK Linux 模板的 GtkApplication 和 FlView 嵌入方式后，页面覆盖率检查通过。未确定精简启动器的布局原因。
- [测试脚本](../desktop/tests/flutter-navigation.py) 在 81 主桌面用虚拟触屏和输出变换，按 normal、90、180、270、normal 顺序做了两轮。每次均确认首页绿、点击进入红色第二页、左边缘右滑打开任务列表、再次右滑保留红页、点击后应用内回到绿页。两个页面的目标颜色均占屏幕 92% 以上。应用没有注册 Back 接口，验证的是通用任务列表行为。未测物理旋转或特定业务应用的内部导航。
- 两轮均出现 AT-SPI 总线缺失、Atk 嵌入和光标主题日志，未验证辅助功能。已删除 81 上的临时测试包，恢复 normal 输出和自动模式。Shell 和镜像无变化。

### 2026-12-16 Venus 文件结束回归

- 81 原驱动上运行 TIMEOUT=8 bash desktop/tests/venus-eos.sh 150 /tmp/nob1080.mp4 /tmp/bf1080.mp4 /tmp/flower.mp4。三个文件各测试 sync=false 和 true，六次均输出 150 帧，仅 nob1080 的 sync=false 收到 EOS 并正常退出，其余五次退出码 124。
- [驱动跟踪与候选补丁](../driver/venus/README.md) 记录了固件发出空 LAST 后缓冲区查找失败的路径。仅完成本地编译，未加载模块、未替换内核或镜像，未通过硬解文件结束验收。Gallery 保留单应用软件解码设置。

### 2026-12-16 Venus 临时模块与 Gallery 循环复测

- [Clang 22 构建及 81 实测](../driver/venus/README.md#temporary-decoder-trial-on-81) 使用临时加载的解码模块，三份文件、两种同步设置各跑六轮。36 次均输出 150 帧，收到 EOS 并正常退出。
- Gallery 单独复测时一直使用候选驱动。首次播放约 4.9 秒后进入暂停，未再次进入播放。46 次视频中心采样中最后 41 次相同。下一步核对循环回到起点时的 seek 和首帧准备过程。
- 已恢复原装签名模块，保留 Gallery 单应用软件解码设置。候选驱动未写入正式镜像，循环播放验收仍未通过。

### 2026-12-16 Gallery 硬解循环复测

- [驱动和插件的联合试验](../driver/venus/README.md#gallery-seek-trial-on-81) 在 EOS 补丁基础上增加 seek 恢复和 V4L2 缓冲池 flush 修复。重编的未改插件仍只播放一次。单改插件后能重启两条队列，但仍停在 150 帧。组合修复后 13 次采样观察到 3 次播放、380 帧。
- 81 临时加载模块并隔离插件后，46 次采样观察到 8 次硬解播放、1187 帧、33 个不同画面。[自动回归脚本](../desktop/tests/gallery-loop.py) 独立复测得到 8 次、1205 帧、32 个不同画面。系统原插件和新模块的三文件两种时钟组合共 30 次均收到 EOS 并正常退出。
- 仅验证竖屏短时播放。未完成并发清空队列、动态分辨率、长时间压力测试和正式镜像集成。测试后恢复原模块，保留现有 Gallery 软件解码启动配置。

### 2026-12-16 Chromium 和并发解码

- 81 临时解包 Debian ARM64 Chromium 156.0.8078.149，在隔离网络、普通用户、独立 labwc 和 WayVNC 下用本地页面测试。真实标识为 chromium-browser，原 Shell 右滑打开任务列表。加入该标识后，候选与部署版本均通过 800×1280、1280×800 绿页进入红页再返回绿页。虚拟指针、软件渲染。已清理临时包。
- [回归测试](../desktop/tests/last-window.sh) 同时覆盖六种应用标识和 Vim 编辑状态。81 热更新后 labwc、四个 foot、原 Gallery 均存活。Shell SHA-256 为 3696b1b0278011b88ad6b3e955a10cc0a8f6098030a9423f3b714e5fdc9f1bf6。镜像 mobile-chromium.Wn69Za 通过 verify.sh --clean 和两份 SHA-256 校验，未加入实验模块、插件或 Chromium。
- [分辨率切换测试](../desktop/tests/venus-resolution.sh) 与 1080p30 解码并发，候选模块和隔离插件在 sync=false 和 true 下都输出 30+30+30 帧并正常结束。单段输入作为反例，脚本返回 1。未验证屏幕裁切或同时跳转。
- 并发音频对照。后台 aplay 独占声卡时，Gallery 两次都未进入初始暂停，分别等了 5 秒和 25 秒。仅在测试进程设置 GST_PLUGIN_FEATURE_RANK=fakeaudiosink:512，8 次播放图均确认使用虚拟音频输出，解码 1140 帧，46 次采样得到 36 个不同画面。说明双路视频可以同时运行，实际扬声器混音仍需单独验证。Gallery 测试已改为按初始暂停事件判断就绪，最长等待 25 秒。
- 81 候选 Venus 模块与系统原插件的 40 分钟测试结束，收到 EOS，systemd 返回成功。477 次采样中 71 次 On、406 次 Off，首次在第 121 秒观察到 Off，音频指针和视频计数无停顿。最后一条 FPS 记录为 71993 帧，平均 30 FPS，报告丢帧 0，音频错误日志为空。周期采样不证明精确帧数。测试期间运行过并发解码与桌面回归。
- 系统默认声卡配置下，第二个 aplay 提示设备忙。仅在测试进程中将 speaker_hw 接到 dmix，48 kHz 双声道 S16_LE、480 帧每周期、1920 帧缓冲。两个静音 aplay 同时使用 Direct Stream Mixing PCM，短任务先正常退出。70 秒后台静音播放期间，Gallery 使用候选模块、隔离插件和同一临时 ALSA 配置，图中为 GstOpenALSink，8 次进入播放、1200 帧、37 个不同画面。两进程正常结束。未确认实际听感，未更改系统 ALSA 默认配置。已恢复原装解码模块。

### 2026-12-16 Flutter 应用内返回

- [接入协议](../desktop/README.md#application-back-protocol) 允许应用在匹配窗口标识的 desktop 文件里声明 X-ThinkSmart-Navigation=true。Shell 只调用活动窗口对应的会话服务，收到异步结果时再次检查焦点。设置保留内置支持。未接入应用继续走原有规则。
- 81 的 GTK3 Flutter 嵌入程序初始上报 probe，修正为与会话服务相同的 org.thinksmart.FlutterProbe。首次设置标识后仍有一次竖屏未回到绿页，未定位该次失败原因。之后单独复测及[两轮对照脚本](../desktop/tests/flutter/navigation-test.sh)均通过。按 normal、90、180、270、normal 验证未声明时任务列表保留红页，声明后右滑退回绿页，再右滑显示任务列表。测试采用虚拟触摸，AT-SPI 和 Atk 警告仍存在。未替 NSGo 实现内部路由。
- 81 热更新及 mobile-navigation.z5Iqb5 镜像的 Shell SHA-256 为 6cc56f26b6ade2e3f3cd515f2a46cdb5db0c84aa376c43cdc16d9581730aba6b。Vim 和六种 app_id 按键测试、verify.sh --clean 和镜像双校验通过。

### 2026-12-16 共享播放部署

- 81 已启用同一用户的 ALSA dmix，共用 48 kHz 双声道 S16_LE，保留软音量、功放和原麦克风路径。回退配置位于 /var/backups/thinksmart-audio.sixOhX/asound.conf。恢复后重新打开播放客户端。
- [双路静音测试](../desktop/tests/shared-playback.sh) 使用 default 48 kHz 双声道 S16_LE 和 speaker 44.1 kHz 单声道 S32_LE。系统配置下三次通过，硬件指针增长、短任务先结束、声卡释放。另验证 22050 Hz 单声道空流初始化。未现场确认听感或采集质量。
- [构建选项](../image/README.md#shared-speaker-playback) 默认关闭。测试镜像 mobile-mix.sIwedW 基于 mobile-navigation.z5Iqb5 更新配置和版本记录，verify.sh --clean 和两份 SHA-256 均通过。镜像和 81 的 asound.conf 哈希相同，q6asm-dai 模块哈希不同，尚未刷机实测该镜像。混音依赖 q6asm 补丁 0003。未持久替换 Venus 或 GStreamer。
- 81 原先缺少 alsasink，已校验 Debian 包 SHA-256 并安装 gstreamer1.0-alsa 1.26.2-1+deb13u2。后台 aplay 播放 8 秒静音时，GStreamer 使用 alsasink device=default 并发播放 120 个静音缓冲区，约 2.78 秒收到 EOS，aplay 继续运行至结束，声卡随后释放。面板保持 Off。镜像的 q6asm-dai 与 81 的 .text 也不同，无法仅凭相同配置推定镜像的实际混音效果。

### 2026-12-16 硬解部署和镜像

- 81 通过 updates/venus-dec.ko 加载实验性未签名解码驱动，影响所有解码客户端，原装模块保留。用户级 Gallery 启动项改为 thinksmart-venus 包装器，单独使用修复版 V4L2 插件和注册表。其他应用仍使用 Debian 插件。[恢复步骤](../driver/venus/README.md#optional-playback-installation-and-rollback) 包含原启动项备份路径。
- 已安装路径下，三文件两种时钟的 6 次测试均输出 150 帧并收到 EOS。动态分辨率两组各输出 90 帧。Gallery 8 次进入硬解播放、1136 帧、33 个不同画面。通过 GDesktopAppInfo 再启动独立实例，核对进程确实映射私有插件，18 秒内观察到 3 次进入硬解播放。原 Gallery 实例保留。仍有 GDK YUV 色彩警告。
- mobile-venus.oiAUKr 基于共享播放测试镜像加装同一套组件，启用 VENUS_PLAYBACK=1。已验证模块索引优先级、原装模块存在、独立插件和系统插件加载、verify.sh --clean 和双份校验。未刷机或重启。镜像未附带 Gallery 应用，现有应用需在启动命令前加 thinksmart-venus 才使用私有插件。测试结束后观察到面板 Off、桌面和息屏服务 active。

### 2026-12-16 一周稳定性观察

81 于设备本地时间 06:30:28 启动临时服务 thinksmart-observe-week.service。记录位于 /var/lib/thinksmart/observation.b91vda，samples.jsonl 保存原始采样，summary.json 保存最近连续时长。服务在完成一周后退出，最长运行八天，重启后需重新启动。采样工具仅部署在测试设备，不随镜像安装。

[采样程序](../desktop/tests/observe-shell.py) 每十分钟检查桌面、显示服务和 labwc 的实例、重启次数、Shell 二进制摘要、内存、响应、通知服务归属、恢复服务和面板状态。按启动后时钟计算时长。失败、服务实例变化、重启、版本变化或超过二十分钟的采样间隔会重新计时。采样间隔内短暂无响应仍可能漏检。观察通过只启动人工审查，不自动卸载软件。

SSH 检查服务和记录可使用下列命令。

~~~sh
systemctl show thinksmart-observe-week -p ActiveState -p MainPID -p Result
cd /var/lib/thinksmart/observation.b91vda
python3 observe-shell.py samples.jsonl
tail -1 samples.jsonl
~~~

apt-get -s purge rofi 仅列出 rofi。当前 81 的恢复服务仍通过它提供经典启动器，暂未清理。实际冷启动需现场确认恢复入口，重启会结束当前观测。一次冷启动后需在新目录重新开始一周的连续观察。

### 2026-12-16 自动息屏发布检查与空间占用

- 镜像验收同时检查配置文件和守护进程实际解析的配置。通过 QEMU 执行镜像内的 `thinksmart-screen --list`，核对 120000 ms、接近检测打开、55/42、DPMS 和双键 Home。若后面的重复配置把超时覆盖为 0，即使前面保留默认行也应阻止发布。mobile-venus.oiAUKr 的 verify.sh --clean 通过。
- 81 在设备时间 06:35 复查时，thinksmart-screen 已启用并运行，DSI-1 为 Off。传感器单次读数为 0.6875，对应 11 计数。这个读数只能说明当时低于离开阈值。真人距离和误唤醒仍按上面的现场步骤验收。
- 只读挂载比较根文件系统，经典镜像使用 885764096 字节，移动镜像使用 1080668160 字节，增加约 186 MiB。软件包从 476 个增至 549 个，包含多媒体插件及其依赖。Shell 可执行文件占 64 KiB，Venus 私有插件目录约 688 KiB。

### 2026-12-16 横竖屏首帧测量

在 81 上执行 [latency.sh](../desktop/tests/latency.sh)。独立的 headless labwc、Pixman、GTK Cairo 和私有 WayVNC 连接使用测试应用目录。每次更改尺寸后重新启动测试用 WayVNC 并检查输出尺寸。启动从创建 Shell 进程前计时，手势从发送释放事件前计时。grim 在面板左侧采样 16×40 像素，以背景色出现或消失判断首帧，打开面板时同时核对 Shell 诊断日志。结果包含输入传输、截图和轮询时间，未覆盖实体触摸控制器、面板扫描和冷启动。

| 操作 | 每方向次数 | 竖屏中位数 / 最大值 ms | 横屏中位数 / 最大值 ms |
|---|---:|---:|---:|
| Shell 启动至应用列表出现 | 5 | 411.0 / 419.3 | 402.9 / 420.9 |
| 短下拉显示工具栏 | 10 | 77.9 / 97.2 | 78.4 / 96.1 |
| 从左向右收起工具栏 | 10 | 67.6 / 77.1 | 50.5 / 81.2 |
| 长下拉显示控制中心 | 10 | 165.5 / 201.4 | 168.0 / 203.8 |
| 从左向右收起控制中心 | 10 | 65.0 / 66.9 | 65.8 / 69.1 |

复测命令为 ssh root@99.99.1.81 bash < desktop/tests/latency.sh。样本量小，按最近秩计算的 P95 等于最大值。

### 2026-12-16 短时亮屏观察

原有十分钟一次的桌面健康检查会漏掉两次采样之间的亮屏。在 81 上另行启动临时服务 thinksmart-panel-watch，运行 [panel-watch.py](../desktop/tests/panel-watch.py) 七天，重启即结束。每两秒只读 DSI-1 的 DPMS，状态变化、间隔超过四秒或连续十分钟无变化时写入记录。超过四秒的间隔计入 unknown。仅统计相邻有效采样的 Off 到 On，短于采样周期的变化可能漏记。日志不能确定唤醒原因，需结合现场无人时段判断误唤醒。该工具不随系统镜像常驻。

81 的日志在 /var/lib/thinksmart/panel.VhrAM0/power.jsonl。设备时间 06:44:00 记录的首次唤醒来自测试命令 wtype -k Shift_L，排查误唤醒时应排除。06:46:02 再次读到 Off，累计亮屏 122.1 秒，采样缺口为零。期间未改超时、接近阈值或重启桌面服务。

### 2026-12-16 NSGo Gallery 返回与侧栏

使用 [Gallery 补丁](../desktop/nsgo/gallery.patch) 在 v0.6.1-nightly.20261212 的独立源码副本中构建。Gallery 原有启动代码显式指定 WindowMaterialSidebar，测试版改为 WindowMaterialNone。是否消除所有透视现象还需要在实体桌面叠窗核对。

从仓库根目录构建，src 指向该版本的一份干净副本。设备上需已有 Gallery 字体、资源、Venus 包装器和原用户级桌面入口。

~~~sh
patch -d "$src" -p1 <desktop/nsgo/gallery.patch
(cd "$src" && CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -trimpath -ldflags='-s -w' -o gallery-nav ./examples/gallery)
scp "$src/gallery-nav" root@99.99.1.81:/opt/nsgo-gallery/gallery-nav.new
ssh root@99.99.1.81 'cd /opt/nsgo-gallery && mv gallery-nav.new gallery-nav'
ssh root@99.99.1.81 bash <desktop/nsgo/install-gallery.sh
ssh root@99.99.1.81 bash <desktop/tests/gallery-back.sh
~~~

用户级入口 dev.oneo.nsgo.gallery.desktop 通过 THINKSMART_GALLERY=1 指定 Gallery 身份，继续调用 thinksmart-venus。原入口用 Hidden=true 遮蔽，原程序保留。81 上回退时将 /var/backups/thinksmart-gallery.sZjL1Y/nsgo-gallery.desktop 恢复至 /root/.local/share/applications/，移走同目录的 dev.oneo.nsgo.gallery.desktop。已运行的旧进程不会自动换版。

应用通过引擎队列执行 Back，优先交给浮层、模态窗口、页面处理器或导航栈。GTK 主线程不等待引擎。Text 示例打开设置后直接调用返回 handled，再次调用返回 at-root。股票示例在 headless Cairo 下有超过 210 ms 的请求，返回 unsupported，Shell 回到应用列表。该页的应用内返回仍未通过，不能用 Text 结果代替。测试使用空配置，不覆盖日常用户数据，也未验证新应用 ID 下旧配置的迁移。

### 2026-12-16 Gallery 侧栏透视对照

[gallery-opacity.sh](../desktop/tests/gallery-opacity.sh) 在 81 上隔离的 labwc 会话中启动 foot，背景依次切换红、绿、红。前台 Gallery 显示 Text。用 grim 读取左侧栏从 (20,100) 开始的 150×600 区域，共 270000 个 RGB 通道值。原版在 800×1280 和 1280×800 下各有 179478 个通道随背景改变。关闭 WindowMaterialSidebar 的版本在两个方向变化均为 0。两次红色背景间的差异都为 0。验证仅覆盖该区域、该页面和 Cairo 渲染路径。

### 2026-12-16 NSGo 股票页返回性能

股票页每 500 ms 更新模拟市场，单次图表动画约 700 ms。实验版本在设置打开时跳过市场更新。通过鼠标点击打开设置后有两次测试返回 handled，但通过快捷键触发的测试仍超时，关闭弹窗后连续五次调用也返回 unsupported。未证实该改动能稳定解决问题，未纳入正式补丁或部署入口。12 秒 Go CPU 采样中约 86% 累计时间在 serveLoop 调用链，原生库符号不全，不能据此确定是引擎排队、原生绘制还是其他等待导致超时。

### 2026-12-16 可配置自动息屏

- 81 使用更新后的设置、中文翻译与息屏服务。旧文件在 /var/backups/thinksmart-idle.cVL7ia/old/。移动桌面仅在语言为 C.UTF-8 且没有显式消息语言时默认显示中文。原有短时、自定义和禁用配置首次打开仍按原值显示。改选六档之一后常规列表不再显示旧值。
- 设置修改写入 /etc/thinksmart/screen.conf 的 idle_timeout_ms，服务热加载并重新计时。持续靠近时保持亮屏，离开后按选定时长息屏。旋转监听 Wayland 输出方向，首次上报、重复上报相同方向、固定方向时晃动机身均不续时。息屏状态下服务不会仅因方向变化主动请求唤醒。
- [idle-settings.sh](../desktop/tests/idle-settings.sh) 在 81 的隔离桌面上通过 GTK 下拉框测试六档，横竖各一轮。12 次配置读回均匹配。选中 1 小时后重开设置，下拉框文字区域截图一致，读回 3600000。仅测写入与持久化，未逐档等待 5 至 60 分钟。
- [idle-activity.py](../desktop/tests/idle-activity.py) 与 multitouch.py 放在同一目录，在空闲测试机执行。临时超时 8 秒，通过 uinput 鼠标移动和触摸、wlr-randr 旋转到 90、180 和正常方向，逐次跨越旧期限后仍亮屏。临时降低阈值模拟靠近，保持超过 8 秒，恢复后第 5 秒仍亮、第 11 秒已灭。最终恢复原配置。测试期间有主动唤醒，统计误唤醒时排除该时段。
- 仅重启 thinksmart-screen，原有桌面观察按实例变更重计，保留历史。先前 mobile-venus.oiAUKr 镜像早于这次修改。NSGo 后续优化按用户要求停止。
- 恢复 120000 后于设备时间 07:35:25 观察到 DSI-1 为 Off，距配置写入约 120 秒。

### 2026-12-16 含六档自动息屏的系统镜像

在 mobile-venus.oiAUKr 的副本上更新息屏服务、设置程序和中文翻译。产物位于 build/mobile-idle.lvv07I，保留共享音频与 Venus 播放组件。components.sha256 中的三个文件和 Shell 均与 81 一致。verify.sh --clean 通过，原始镜像与压缩包通过 SHA-256 校验，解压内容与原始镜像一致。镜像尚未刷写和冷启动验证，沿用前版 q6asm-dai 的实机验证要求。

在仓库根目录运行 bash desktop/tests/idle-deadline.sh，直接使用守护进程的配置解析、方向回调和超时计算函数。六档分别验证清零、到期前 1 ms、到期和到期后 1 ms，涵盖旋转、接近与输入发生先后的变化，结果均通过。这个测试使用合成时间，不能替代长时间实机测量。

### 2026-12-16 长时档位的实时时钟回归

[长时测试](../desktop/tests/idle-realtime.sh) 在 81 上为每档建立独立挂载命名空间和 headless labwc。测试使用已部署的 thinksmart-screen，独立的 /run、配置、输入与背光目录，关闭测试会话的接近检测。通过虚拟 Shift 触发计时，要求到期前一秒输出仍开启，目标时刻前 250 ms 至后 5 秒内收到输出关闭回执，再发 Shift，确认一秒内恢复。通过 Wayland 协议追踪核对完整的 1→0→1 状态序列。该测试使用真实经过时间，覆盖软件时钟和虚拟输出，物理屏幕保持日常两分钟策略。不要用额外的 wlopm 查询替代回执，在当前合成器下第二个电源管理客户端可能收到 failed 并误报 Off。

单档复测可在仓库根目录执行 `ssh root@99.99.1.81 'bash -s -- 5' <desktop/tests/idle-realtime.sh`。参数支持 smoke、2、5、10、20、30 和 60。81 的本次记录目录为 /var/lib/thinksmart/idle-realtime.NFVOAk，单元名 ts-idle-test-分钟数.service，临时服务完成后查看各档日志末尾的 PASS。8 秒预检于 8.017 秒观测到关屏且复亮成功。07:43:15 启动五档并行测试，各自已向合成器注册对应的毫秒值。
- 5 分钟档在 300.018 秒观测到关屏，随后 Shift 唤醒通过。
- 10 分钟档在 600.017 秒观测到关屏，随后 Shift 唤醒通过。
- 20 分钟档在 1200.018 秒观测到关屏，随后 Shift 唤醒通过。该组虚拟会话启动于热加载修复之前。
- 新增修复了一个配置热加载边界。若屏幕已经关闭时将超时改为更长时间，旧实现销毁 idle notification 后会丢失下一次 resumed 事件。现在先保留原监听完成唤醒，再在亮屏后换成新时长。smoke、deadline、鼠标、触摸、旋转、接近和实体“关屏后改 1 小时再按键唤醒”均通过。

### 2026-12-16 热加载修复版复测

- 完整镜像目录 build/mobile-idle.niqyyk，替代 mobile-idle.lvv07I。已通过 verify.sh --clean、IMG 和 IMG.GZ 校验及解压比对。81 的运行中息屏进程和镜像内的程序 SHA-256 均为 65e077c899d5a08017657a3f9562bb897d9e068512221f8d674a7ec1d7fa4673。尚未刷机。08:00:36 观察记录显示息屏服务实例因更新发生变化，Shell 与 labwc 实例未变。
- 增强后的 idle-realtime.sh 记录每个运行进程的可执行文件校验值。在虚拟输出关闭时改成 1 小时（原 1 小时组改成 2 分钟），确认未意外唤醒，检查首次输入复亮及新期限注册。隔离会话结果在 /var/lib/thinksmart/idle-reload.DfbRHn/，各组 08:06:24 启动，服务名 ts-idle-reload-分钟数。8 秒预检实测 8.018 秒，复亮后越过旧期限未再次熄屏。
- 2 分钟档实测 120.018 秒。已确认改为 1 小时后首次虚拟按键唤醒成功，并收到新时长的注册记录。
- 热加载修复版 5 分钟档在 300.017 秒关屏，改为 1 小时后首次虚拟按键唤醒并注册新期限。更新前启动的 30 分钟对照组在 1800.019 秒关屏并通过唤醒测试。

### 2026-12-16 同一应用多窗口回归

[最近任务测试](../desktop/tests/last-window.sh) 在 81 独立 labwc 会话中打开两个相同 app_id 的 foot 窗口，用独立输入记录确认焦点。横竖屏下先后切换两次，点击当前任务的关闭按钮后第二个窗口退出，保留的第一个窗口仍能接收输入。两个窗口分别只收到 ace 和 bd。关闭按钮随任务标题宽度移动，测试据绘制位置点击。初次固定坐标误点了第二项，改用实际位置后两种方向均通过。同轮还验证了最后窗口关闭、Vim 插入状态保留和六种模拟应用标识的返回按键路由。

### 2026-12-16 通知交互与空闲计时

- [通知回归](../desktop/tests/notifications.sh) 在 81 的独立用户总线、headless labwc 和私有 WayVNC 下通过 800×1280、1280×800 两轮。使用 busctl 调用通知接口，dbus-monitor 校验动作 ID、动作键和关闭原因。覆盖替换后撤销旧计时器、到期、移除、应用主动关闭、31 条通知淘汰最早一条、批量清除其余 30 条。勿扰打开后无顶部弹出，控制中心仍能调用该通知的动作。关闭勿扰后恢复顶部弹出。复测命令为 ssh root@99.99.1.81 bash <desktop/tests/notifications.sh。
- 热加载修复版 10 分钟档记录 600.018 秒，息屏期间改为 1 小时后未立即复亮，首次虚拟按键唤醒并注册新时长。实体面板记录中设备时间 07:40:32 至 07:42:34 亮屏的原因未确认。07:55:41 至 08:15:42 的采样无新唤醒，采样缺口为零。没有同步人员记录，不能据此计算误唤醒率。
- 热加载修复版 20 分钟档在 1200.019 秒关闭虚拟输出，息屏期间改为 1 小时、首次按键复亮与新期限注册均通过。实体屏仍使用 2 分钟，07:55:41 至 08:25:42 无新增唤醒或采样缺口。

### 2026-12-16 六档自动息屏实时时钟验收

09:07 核对 81 上 idle-reload.DfbRHn 六份日志，运行文件摘要均与正式版一致，每档均以 PASS 结束。下表为独立 labwc 虚拟输出关闭回执的实际耗时。每档均在息屏后修改时长，确认未自行亮屏、首次虚拟按键复亮并注册新时长。未再等待第二轮完整期限。

| 选择时长 | 关闭回执（秒） | 息屏期间改为 |
|---|---:|---|
| 2 分钟 | 120.018 | 1 小时 |
| 5 分钟 | 300.017 | 1 小时 |
| 10 分钟 | 600.018 | 1 小时 |
| 20 分钟 | 1200.019 | 1 小时 |
| 30 分钟 | 1800.018 | 1 小时 |
| 1 小时 | 3600.019 | 2 分钟 |

修复前启动的 idle-realtime.NFVOAk 对照组 1 小时档在 3600.018 秒通过。09:07 实体面板为 Off，仍配置 120000 ms，面板监测累计唤醒 9 次、采样缺口 0。真人接近距离及误唤醒率仍待现场验收。

### 2026-12-16 默认接近阈值与完整两分钟复测

在仓库根目录执行 `ssh root@99.99.1.81 'bash -s -- presence' <desktop/tests/idle-realtime.sh`。测试在私有挂载命名空间内模拟 VCNL4200 的 IIO 小数读数，运行已部署的息屏服务和独立 headless labwc，使用默认 55/42 阈值。虚拟输出在 120.018 秒关闭。54 counts 保持两秒没有唤醒，55 counts 后 0.618 秒复亮，持续 122 秒未关闭。读数降至 43 保持四秒，再降至 42，之后 120.152 秒关闭。完整电源回执 1→0→1→0 通过。原 smoke 分支同步复测通过。物理传感器距离、实体触摸与实际屏幕朝向仍需现场验证。

### 2026-12-16 自动旋转与窗口尺寸联测

81 使用正式版 Shell 和现有 labwc 窗口规则，运行 [独立旋转测试](../desktop/tests/rotation-headless.sh)。通过 [测试连接器](../desktop/tests/rotation-connector.c) 将单个虚拟输出暴露为 DSI-1，测试目录内的 wlr-randr 把旋转请求转给 HEADLESS-1。私有挂载中的 BMA253 读数和 rotation.conf 仅在本次会话有效。复测时在仓库根目录执行以下命令。


```bash
set -eu
file=$(mktemp)
remote=$(ssh root@99.99.1.81 mktemp)
trap 'rm -f "$file"; ssh root@99.99.1.81 rm -f "$remote"' EXIT
clang --target=aarch64-linux-gnu -shared -fPIC -nostdlib -fuse-ld=lld desktop/tests/rotation-connector.c -o "$file"
scp "$file" root@99.99.1.81:"$remote"
ssh root@99.99.1.81 bash -s -- "$remote" <desktop/tests/rotation-headless.sh
```

同一 foot 窗口贯穿四次独立 Shell 启动。无配置时 normal → 90 → 180 → 270 → normal 通过。在 90 度时先平放再斜放均保持 90 度，未多发旋转请求。预置 portrait 与 landscape 后分别锁定 normal 和 90 度，倒置读数未改变方向。预置 auto 后从 270 转至 180。每一步均核对合成器 transform、grim 截图尺寸和 foot 最新的 xdg_toplevel.configure，横屏 1280×800、竖屏 800×1280。该项验证启动读取和方向响应，未操作实体传感器，也未通过界面写入配置。

### 2026-12-16 旋转后的逻辑边缘与 WayVNC 回归

上方复测命令最后一行改为 `ssh root@99.99.1.81 ROUNDS=30 bash -s -- "$remote" <desktop/tests/rotation-headless.sh` 可执行完整回归。默认每方向一轮。每次转向后重连独立 Unix socket 上的 WayVNC，核对帧尺寸，并等 foot 收到新指针的进入或移动事件后开始按下。早期脚本在指针重建时立即下拉，180 度首次操作两次未收到面板事件。增加指针就绪检查后，一轮和 30 轮两种测试均通过。未验证设备刚接入、指针尚未就绪时的操作。

90、180、270、正向四个方向分别通过短下拉 30/30、长下拉 30/30、左边缘向右滑关闭面板 60/60。按 Shell 诊断的面板状态逐次检查，foot 在这 480 个手势期间没有收到鼠标左键按下事件。每方向另测右侧、底部、右上角和左下角各一次拖动，共 16 次，每次 foot 恰好收到一个按下事件，Shell 面板记录未变化。此项覆盖虚拟指针和系统面板返回，实体触摸与应用内导航另验。

### 2026-12-16 面板展开期间的边缘透传

扩展 rotation-headless.sh 后使用 ROUNDS=1 复测。每个方向分别覆盖无面板、工具栏、控制中心及应用列表。每种状态均从右侧第 12 像素、底部第 18 像素、右上角、左下角和右下角发起拖动。四方向共 80 次，foot 的 Wayland 日志每次恰好收到一对左键按下和释放，Shell 未切换面板。应用列表随后均能从左边缘右滑关闭。这一轮使用虚拟指针，未重复上一轮的 30 次手势统计。

### 2026-12-16 桌面与面板观察时段对齐

更新息屏服务后，连续健康样本从开机时间 83849 秒重新起算。原面板监测从 79206.86 秒开始，预计会提前约 77 分钟结束。保留原服务，在 81 上增加临时 thinksmart-panel-tail.timer，开机后 683407 秒触发，预计 12 月 23 日 06:33:14。接续任务运行 7200 秒，写入同一目录的 tail.jsonl。预计两段重叠约 600 秒。定时器已启用，尚未触发。重启或再次重置时须重新核对覆盖时段。

等两段结束后，确认同一启动周期、系统未挂起、健康观察起点未变，再从仓库执行以下命令。若实际观察窗口变化，应换用实际单调时钟起止值。


```bash
ssh root@99.99.1.81 'cd /var/lib/thinksmart/panel.VhrAM0 && python3 - --audit power.jsonl tail.jsonl 83849 688649' <desktop/tests/panel-watch.py
```

合并检查在两段状态一致时切换，避免重复计数。日志覆盖不足会拒绝计算，存在采样缺口或未知状态时不报亮屏次数。已用模拟交错采样和 81 现有日志拆分重叠复测，后者得到 9 次亮屏。此数包含主动操作，无法直接推断误唤醒率。

### 2026-12-16 移动和经典镜像的桌面依赖复核

加强 image/verify.sh 的移动分支，检查 rofi 与 waybar 未安装、常规路径无二进制、labwc 不自动启动旧 UI 或 watchdog。另检查 Shell 失败时关联恢复服务、KillMode=process、恢复配置含 foot 和 Home 打开应用列表。此处是静态检查，实际故障恢复耗时见此前的运行测试。

以只读方式执行 verify.sh --clean，移动镜像 mobile-idle.niqyyk 和经典镜像 classic.vsoSWH/out 均输出 VERIFY OK，日志分别在 build/verify-ui.29j6vw 和 build/verify-ui.BIC70N。移动镜像保留旧主题配置和回退脚本，未安装这两个程序。经典镜像保留 rofi 1.7.5-0.1+b2 和 waybar 0.12.0-1。两个镜像均未安装 nm-connection-editor。

81 实机的已安装包与移动镜像不同。采样时移动 Shell 进程为 76071，未运行 Waybar、rofi 或旧 watchdog。实机恢复服务仍会在检测到两个旧程序时使用经典路径，观察期内保留该回退能力。

### 2026-12-16 Home 在启动器不可用时的恢复

移动镜像默认不装 rofi。旧 Home 脚本在 Shell 文件丢失时仍执行 rofi，且 show-apps 失败后无恢复动作。更新后，Shell 服务启动失败、show-apps 返回失败或两个启动器都不可用时执行 foot。经典桌面仍走 rofi。81 原文件备份在 /var/backups/thinksmart-home.Racwfj，替换脚本未重启桌面或息屏服务。

[六种脚本分支](../desktop/tests/home-recovery.py) 在仓库、81 和新镜像上通过。执行 ssh root@99.99.1.81 bash <desktop/tests/home-no-shell.sh，私有挂载和 headless labwc 中隐藏两个启动器，直接执行 81 已部署的 Home，验证进程为 /usr/bin/foot、应用标识与 Wayland 缓冲区提交。未按实体音量键。

最新移动镜像 build/mobile-home.f4dE0A 由 mobile-idle.niqyyk 更新 Home 脚本生成。verify.sh --clean、两个产物 SHA-256 校验和解压内容比对通过。尚未刷机或冷启动。七天稳定性与现场硬件验收仍需继续。

### 2026-12-16 返回请求超时及焦点切换

扩展 desktop/tests/last-window.sh，使用 81 上独立的 labwc、用户总线和 Settings 实例。暂时暂停该实例，dbus-monitor 确认收到 Navigation.Back 请求。原窗口保持前台时，WayVNC 发送释放事件后 352 ms 记录到应用列表打开，包含输入传输与键盘状态检查，协议超时仍为 300 ms。第二轮在发出请求后通过 Alt+Tab 切到预先打开的 foot，终端在释放后 185 ms 收到首个测试字符。超时后恢复 Settings，等待其响应 D-Bus Ping，再发送末尾字符。终端仅收到 az，全程没有额外打开任务列表。另一次临时新建终端的测试在 291 ms 收到首字符，常规回归改用预先启动的终端以降低调度影响。仅测试此应用及本次切换路径。

### 2026-12-16 控制中心背光与功放读回

在 81 无播放会话时用 desktop/tests/slider-level.c 链接正式版 desktop/src/mobile/controls.c，直接驱动 GTK4 滑条。测试程序在带 GTK4 开发文件的 ARM64 构建环境可用下列命令编译。将产物放入测试机 /tmp/slider-level 后再通过 SSH 运行。测试会短时把功放设到最大，期间保持所有音频客户端关闭。


```bash
cc desktop/tests/slider-level.c desktop/src/mobile/controls.c $(pkg-config --cflags --libs gtk4) -o slider-level
ssh root@99.99.1.81 bash -s -- /tmp/slider-level <desktop/tests/slider-levels.sh
```

亮度 10% 至 100% 每 10% 一档，actual_brightness 依次为 409、819、1228、1638、2047、2457、2866、3276、3685、4095。功放请求 0%、50%、100%，左右声道均对应 0、42、85。50% 读回 49%，与 amixer 输出相同。结束后读回亮度 2047（50%）、双声道 54（64%）、DPMS Off。此次验证配置和驱动数值，不覆盖面板实际观感或扬声器听感。初次构建误链接整个 Shell，未产生滑条读数，修正为仅链接控件与测试入口后完成本轮。

### 2026-12-16 SSH 转发和 USB 恢复前置检查

两次执行 python3 desktop/tests/recovery-vnc.py root@99.99.1.81，均通过临时私有 Unix socket 转发到 81 的 127.0.0.1:5900，完成共享 RFB 握手并读回 800×1280。未发送输入或获取画面，检查后 DPMS 为 Off。

当前 SSH 回程走 wlan0。81 上 thinksmart-usbnet.service 使用 thinksmart-usbnet.sh，为 usb0 配置 172.16.42.1/16；systemd-networkd 未运行。NCM 功能存在，但 USB 控制器为 not attached，carrier 为 0。不要假定旧系统会为主机分配地址。现场连接数据线后，如未分到地址，可只为主机的 USB 网卡配置 172.16.42.2/16，不添加默认路由。新镜像 mobile-home.f4dE0A 的离线验证记录为 172.16.42.1/24，启用 networkd DHCP，不下发网关和 DNS。

有 USB 链路后先用 root@172.16.42.1 重跑转发检查，核对 USB 会话回程为 usb0。保持该会话后再测试真实 Wi-Fi 断开、重连和新的 WLAN SSH 会话。没有改动 81 的网络配置。此次未验收物理 USB 和真实断网。

### 2026-12-16 音频模块差异与播放恢复基线

只读挂载 mobile-home.f4dE0A，核对 q6asm 与 q6asm-dai 两个模块。两个文件均与 driver/q6asm 下的构建产物逐字节一致，两个 .text 均与 81 不同。81 的已加载模块 build ID note 分别与其磁盘模块相符。q6asm 的 build ID 从实机 3db65cd1 变为镜像 9e3c8217，q6asm-dai 从 cce01f66 变为 ee104069（仅列前八位）。在副本逆序撤销 0001–0006 后，通过未打补丁的 source.sha256 校验，重新以零 fuzz 应用六个补丁后与工作区源码一致。

81 原有模块上静音执行 restart-test.py，48 kHz、480 帧 × 4。停止后重新准备、断流 XRUN 恢复、排空及 100 次重启全部通过，每次一周期后可用帧数均为 1440。未测试录音。记录在 build/audio-id.Nzyz4N/restart-live.log。

新镜像冷启动后，在仓库根目录用以下命令验证磁盘文件与已加载模块，再在播放设备空闲时重复静音基线。另需验证实际听感。校验文件仅适用于本次镜像。

    ssh root@99.99.1.81 'sha256sum -c -' <../build/mobile-home.f4dE0A/audio-modules.sha256
    ssh root@99.99.1.81 'timeout 45 python3 - --quiet --cycles 100' <driver/q6asm/restart-test.py
    ssh root@99.99.1.81 bash <desktop/tests/shared-playback.sh

### 2026-12-16 通知弹出期间的前台输入与返回

扩展 [通知回归](../desktop/tests/notifications.sh)，用隔离会话的 foot 记录四个合成字符。81 上 800×1280 和 1280×800 均通过。第一条横幅显示时输入 a，左边缘向右滑返回后面板状态变为 0，输入 b。再次打开控制中心，仍可使用该条历史通知的操作按钮，收到匹配 ID 的 ActionInvoked 和关闭原因 2。第二条横幅显示时输入 c，等待六秒后确认自动隐藏，输入 d。终端各轮仅收到 abcd。该项检查通知显示期间的焦点及手动和自动收起，未验证实体键盘。直接运行 ssh root@99.99.1.81 bash <desktop/tests/notifications.sh 可复测。

### Neon High 代码审查复核

按用户指定使用 agy 的 gemini-4-neon-high，对 tracked diff、桌面 Shell、新增测试、息屏服务、设置、镜像及 Venus 补丁分组审查。审查快照和报告位于 build/neon-review.EVJTa9/。该次运行没有向 agy 授予命令权限，模型只审查随提示发送的代码。XHigh 初次调用曾被 CLI 拒绝，没有采用其结果。

逐条核对后，移除不适用意见：用户已取消底部上滑；Shell/设置以 root 会话运行，/etc/thinksmart 可写；show-apps 通过现有单实例激活路径处理；HOME 在镜像验证环境有定义；build.sh 对 Venus core 的检查与安装器要求一致。确认并修复息屏按键释放再次唤醒、idle resumed 与音量键事件竞态、外部 DPMS 唤醒未刷新空闲期限、SIGCHLD 忽略继承给子进程，以及 DPMS 息屏时亮度配置写入背光等问题。idle-deadline.c 增加了相应事件和信号行为回归。

另修复控制中心在 200 ms 防抖期限内收起时旧滑块回写过期值的问题。切换面板前提交未完成的滑块值。81 上真实背光立即提交读回 37%/1515；功放即时提交 37% 映射为硬件 31/85、回显 36%，与步进取整一致。测试后恢复亮度 50%、功放左右声道 54/85。

复核 Settings 时修复 Wi-Fi 连接对话框重复打开、返回键无法关闭、扫描定时器重复注册或窗口关闭后继续扫描的问题。窗口关闭时先提交待保存的亮度值。APPS 面板中任务标题变化只刷新最近任务列表，保留 launcher 的滚动状态。Settings 构建、中文翻译格式检查、Wi-Fi 模拟逻辑回归、即时滑块读写验证均通过。81 上 `last-window.sh` 的隔离 labwc 会话完整通过，覆盖相同 app ID 窗口、横竖屏、Vim 输入状态、浏览器按键路由及导航超时。

另修复 `panel-watch.py` 合并两份观察日志时只尝试第二份日志时间戳的问题。两份日志的状态转换若落在不同采样间隔内，原逻辑可能找不到实际存在的共同状态。现在会检查重叠区两份日志的所有采样时刻，新增错开转换时刻的回归用例。

息屏期限、触摸坐标单元测试、接近读数解析、Panel Watch 日志合并测试、GTK4 Shell 构建均通过。改动尚未部署到正式 Shell 或息屏服务，以免打断正在进行的七天稳定性观察。音量键/外部 DPMS 路径通过状态级回归测试，未在实体按键或真实外部 DPMS 客户端上单独复测。

该审查更新的完整移动镜像位于 `build/mobile-review-final.20261216/`。将复核后的 Shell、screen、Settings 和中文目录安装到基础镜像后，运行 `image/verify.sh --clean` 得到 `VERIFY OK`。镜像与 gzip 包的 SHA-256 均通过校验，解压 gzip 后与镜像哈希一致。`components.sha256` 记录本次桌面组件哈希。后续恢复诊断日志契约后重建 Shell，更新镜像中的 Shell，镜像复验仍为 `VERIFY OK`，压缩包校验通过。Shell 哈希为 `1d5d8abe34bee03fbace11241d50d5cf907febfa5748cc9e118db8b4505e0561`。该镜像仍未刷入 81，需按部署步骤先完成 USB 回程确认、备份和冷启动验收。

复跑 81 headless 回归时发现 `last-window.sh` 依赖 `--diagnostics` 在任务变化时记录面板和 app id。上轮清理临时日志时一并移除了 `tasks_changed` 的诊断输出，导致测试等待不到事件，并非任务列表功能失败。恢复这条仅记录 app id 与面板状态的诊断后，使用当前 Shell 二进制 SHA-256 `1d5d8abe34bee03fbace11241d50d5cf907febfa5748cc9e118db8b4505e0561` 重跑，800×1280 和 1280×800 同 app id 多窗口、Vim 输入焦点、六种 app id 键盘路由、浏览器返回以及导航超时和焦点切换全部通过。失败时保留临时日志的清理逻辑也加入测试脚本，便于后续定位。

使用最新 `thinksmart-screen` 二进制在 81 私有挂载、headless labwc 中运行默认 proximity 的完整两分钟回归。120.019 秒息屏，55 counts 在 0.620 秒唤醒，靠近保持 122 秒仍亮屏，降到 42 后 120.165 秒再息屏。运行未重启正式服务或影响正式面板。

修正 [screen-hotplug.py](../desktop/tests/screen-hotplug.py) 的瞬时唤醒误判。测试现在以 10 ms 间隔检查唤醒，并要求面板持续亮 500 ms。81 实机运行 5 轮，五次第一触摸均唤醒成功。测试后 idle_timeout_ms 恢复为 120000，面板状态为 Off，正式 screen、观察服务仍 active。监测到的唤醒数增加包含本次合成触摸。

[Wi-Fi 弹窗 Back 回归](../desktop/tests/settings-wifi-back.sh) 使用 81 当前网络列表中的加密网络，在隔离 D-Bus、私有 headless labwc 会话中打开密码对话框。Wayland 截图确认弹窗出现，调用 `org.thinksmart.Navigation.Back` 返回 `handled`，弹窗关闭且 Wi-Fi 页面仍在。只扫描网络，没有发起连接或改动 NetworkManager profile。测试所用 Settings 是本次构建的 81 ARM64 二进制。

截至 2026-12-16 18:47 CST，81 的面板监测、七天 Shell 观察、screen 服务和面板接续计时器均 active。Shell 观察重新开始于最终 Shell 和 screen 部署后，已连续健康 1202 秒。较早 screen 重启及本次最终版本切换导致连续健康计时累计中断 3 次。面板日志未出现采样空档，记录包含本轮合成触摸唤醒。接续面板计时在新观察起点校准后仍预计于 2026-12-23 06:33:14 CST 运行。

### 2026-12-16 Settings 快速关闭保存与部署

在仓库运行 `ssh root@99.99.1.81 bash <desktop/tests/settings-brightness.sh`。脚本使用私有 /run 和 /etc/thinksmart，隔离 labwc、配置、守护进程 PID 和系统总线。USB 服务查询会报告系统总线不可用。每个方向独立启动 WayVNC 并核对输出尺寸。指针选中亮度滑块后等待上次写入结束，确认配置与目标不同，再用 End 或 Home 改值，60 ms 后发起正常关闭。要求从开始发送按键到进程正常退出少于 450 ms，并通过 thinksmart-screen 读回目标值。

旧版 b7aa79a0 竖屏退出后仍读到 50%，复现丢失。候选版两个方向通过后，备份到 81 的 /var/backups/thinksmart-settings.eiXybc/，核对 SHA-256、ldd、--help 后原子替换 /usr/local/bin/thinksmart-settings。正式路径 SHA-256 为 01552a4f3e78d92cf783b94d74b2fc0581175bcee837566f9e1cf7be7d51d6df。竖屏 216 ms 退出读回 100%，横屏 169 ms 退出读回 1%。正式配置仍为 50%，面板 Off。使用正式安装路径重测 settings-wifi-back.sh 通过。未重启 Shell、labwc 或 screen。18:01 观察摘要连续 36051 秒，仍在运行。Shell 和 screen 的审查改动尚未切换到正式进程。

### 2026-12-16 审查版本部署到正式服务

部署前分别备份 `/usr/local/bin/thinksmart-shell`、`/usr/local/sbin/thinksmart-screen`、Settings 和 screen.conf 到 `/var/backups/thinksmart-final.3bJkYI/`。Settings 另有原版备份 `/var/backups/thinksmart-settings.eiXybc/`。在 81 上核对候选二进制 SHA-256、`ldd` 依赖及 `--help`/`--list`，使用内容哈希命名文件并原子切换符号链接。仅重启用户级 Shell 与 `thinksmart-screen.service`，没有重启 labwc 或杀应用。重启后正式 Shell 的 `/proc/PID/exe`、screen 二进制分别为 `1d5d8abe34bee03fbace11241d50d5cf907febfa5748cc9e118db8b4505e0561` 和 `3da899f861e05775cec170b7fef6934bd65cf1fc16ba8bf0180f886ce06b77e2`。两服务 active、NRestarts=0。labwc、Gallery 和四个 foot PID 未变化。设置仍为自动旋转、2 分钟、接近阈值 55/42、亮度 50%，面板 Off。

最终 Shell 的 `last-window.sh`、两方向 notifications、`idle-realtime.sh smoke` 均通过。最终 screen 的状态机六档期限测试通过。正式版本还通过 `screen-hotplug.py` 五轮首次触摸唤醒和 `idle-activity.py` 鼠标、触摸、横屏、倒置、竖屏活动续期及靠近保持测试。后者恢复 screen.conf 与 rotation.conf，最终 DPMS 为 Off。Settings 的快速关闭滑块保存和 Wi-Fi Back 隔离测试也均通过。面板、Shell 健康及日志合并的单元回归通过。

最终版本部署令之前的七天 Shell 健康样本按设计重置，因为观察器跟踪二进制摘要和 systemd invocation。自该版本启动以来的连续时长必须重新满 604800 秒。为覆盖这个版本，原接续 timer 替换为 `thinksmart-panel-final2.timer`，计划在 2026-12-23 06:33:14 CST 启动 7200 秒的 `final.jsonl` 采样。面板主观察服务保持运行。

截至 2026-12-16 19:16 CST，观察服务、面板主观察、final2 timer、screen 和 Shell 均 active。Shell 观察器记录最终版本连续健康 3004 秒，剩余 601796 秒，最近采样哈希与最终 Shell 一致，shell/screen/labwc 的 NRestarts 均为 0。81 对镜像组件清单的五项 SHA-256 校验全部通过。面板监测持续运行且采样无空档。USB 数据链路仍为 not attached，设备机身旋转、实体触摸和按键、三次冷启动及真实音视频仍待现场验证。最新镜像尚未刷入设备。

最终 Shell 息屏空闲资源连续采样 300 秒，主进程 PID 103154，CPU 增加 276 个时钟 tick，即 2.76 CPU 秒，约 0.92% 单核。RSS 两端均为 67408 KiB，PSS 两端均为 41862 KiB，DPMS 保持 Off。短样本中 tick 量化和系统其它进程可能影响 CPU 百分比，内存两点相同不代表期间没有瞬态分配。
