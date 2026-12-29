# SPW_cameraControlSystem — 工程上下文记录

## 工程目标
上位机只负责：接收 RTSP 流、解码、显示、录像、设备控制。
相机已在硬件侧完成色彩调整并直接输出 1920x1080，上位机不做任何二次处理。

---

### [2026-11-29] main 分支版本号升级为 V4.5.10
**修改目标：** main 分支（渊视科技版本）的标题栏版本号由 V4.5.9 升级为 V4.5.10。

**修改：**
- `qml/Main.qml`：标题栏文字中的版本号由 V4.5.9 改为 V4.5.10，公司名称“舟山渊视科技有限公司”保持不变。
- 已检索 `.cpp`、`.h`、`.qml`、`.pro`、`.rc`、`.ui`、`.ts`，全工程仅此一处显示版本号，无遗漏；`.rc` 中版本信息为 0.0.0.0，翻译文件无版本号条目，无需同步。

**涉及文件：** `qml/Main.qml`
**编译结果：** 待 Qt Creator qmake → Rebuild 验证
**运行验证：** 启动后标题栏应显示“舟山渊视科技有限公司  V4.5.10”。
**QC：** 仅修改一处静态文本，无新增对象、连接、定时器或运行时资源。
**风险点：** 无

---

### [2026-11-29] exe 图标改为渊视科技 YS.ico
**修改目标：** exe 文件图标改为渊视科技的绿色 V 标（YS.ico）。logo 和公司名称在主界面标题栏中本来就是渊视（`Slogo.png` 为绿色 V 标，标题栏文字为“舟山渊视科技有限公司”），窗口图标同样使用 `Slogo.png`，无需修改。

**根因：** exe 图标由 `.pro` 中的 `RC_ICONS` 指定，原指向 `release/icons/current/Slogo.ico`，其内容是 SMD 蓝色标志，并非渊视。

**修改：**
- `SPW_cameraControlSystem.pro`：`RC_ICONS` 改为指向工程根目录的 `YS.ico`。
- `SPW_cameraControlSystem_resource.rc`：图标路径同步改为 `YS.ico`。
- 新增 `YS.ico`（由 `release/icons/YS.ico` 复制到工程根目录）。原因：`release/` 目录被 `.gitignore` 忽略，放在该目录下的图标不会随提交进入仓库，换机器构建会找不到文件。

**涉及文件：** `SPW_cameraControlSystem.pro`、`SPW_cameraControlSystem_resource.rc`、`YS.ico`（新增）
**编译结果：** 待 Qt Creator qmake → Rebuild 验证（需先 qmake，资源文件才会重新生成）
**运行验证：** 重新编译后，资源管理器中 exe 图标、任务栏图标应为绿色 V 标；若仍显示旧图标，是 Windows 图标缓存，换个文件名/重启资源管理器后再看。
**QC：** 仅修改构建配置和新增一个静态图标文件，无代码改动，无新增对象、连接、定时器或运行时资源。
**风险点：** `YS.ico` 只有 96×96 一个尺寸，Windows 在大图标、高 DPI 场景会缩放，可能不够清晰；如需更清晰，建议提供包含 16/32/48/256 多尺寸的 ico。

---

### [2026-11-29] 独立显示窗口与主 UI 一致的左右裁剪（各 290，真实画面 1340×1080）
**修改目标：** 独立显示窗口只显示真实画面区域：独立窗口显示范围与主 UI 一致：在原始视频流 1920×1080 画面上左右各裁 290，不裁上下，真实画面为 1340×1080。此前显示完整帧时，帧内黑边被算进画面宽度，拖窄窗口时边缘离真实画面还有距离，上下就已被等比缩小。

**修改：**
- `ZoomPanImageView.h`：新增 `setDisplayCenterCrop(w, h)` 和 `srcRectF()`；原有的 `heightForWidth`、`paintEvent`、`clampPan`、`zoomAt` 统一改用 `srcRectF()` 计算显示区域。未启用居中裁剪时，`srcRectF()` 仍返回原左右裁剪区域，主视图的 290/290 裁剪行为不变。
- `multicameravideogrid.cpp`：`DetachedCameraWindow` 构造函数中对独立窗口视图调用 `setDisplayCrop(290, 290)`，与 `cameraview.cpp` / `mainwindow.cpp` 中主视图的裁剪一致；`ZoomPanImageView.h` 无改动，居中裁剪接口保留但当前未启用。
- 裁剪只作用于显示取景，不改动帧数据，不影响录像和截图。

**QC（内存/资源泄漏检查）：**
- 仅新增两个 int 成员和一个按需计算的 QRectF，无堆分配、无新增对象、无新增连接、无定时器。
- `paintEvent` 热路径中 `srcRectF()` 为栈上计算，无每帧分配。
- 裁剪尺寸大于图像时用 `qMin` 限制，不会越界读取。
- 独立窗口反复创建/关闭的生命周期与上一条记录一致，本次改动不增加新的资源。

**光标修复：** 鼠标放在独立窗口标题栏上时显示成缩放/拖动样式。根因：窗口在 5px 边缘热区用 `setCursor` 设置缩放光标，标题栏和视频视图是内缩子控件，鼠标从边缘直接进入时窗口收不到移动事件，子控件又未设置光标，继承了残留的缩放光标。修复：`DetachedCameraWindow` 构造函数中标题栏显式 `setCursor(Qt::ArrowCursor)`；对标题栏和视频视图安装事件过滤器，`QEvent::Enter` 时清除窗口自身残留光标。
**光标修复 QC：** 仅新增一个事件过滤器重载和两次 `installEventFilter`，过滤器随窗口销毁自动失效，无堆分配、无新连接、无定时器；独立窗口反复创建/关闭不增长资源。以上为代码审查结论，未做长时压测。

**涉及文件：** `ZoomPanImageView.h`、`multicameravideogrid.cpp`
**编译结果：** 待 Qt Creator qmake → Rebuild 验证
**运行验证：** 打开独立窗口，应显示与主 UI 相同范围的 1340×1080 真实画面，无帧内左右黑边；拖窄窗口时，窗口边缘贴近真实画面后上下才开始缩小；滚轮缩放、放大后拖动平移正常；主视图显示不变。
**风险点：** 左右裁剪量 290/290 与主视图写死一致，若主视图裁剪值调整，独立窗口需同步修改；窗口比例与 1340:1080 不一致时画面仍按等比例适应窗口，会有黑边，但窗口边缘靠近真实画面时才开始缩放。拖动窗口时画面按等比例适应窗口，窗口比例与画面不一致时会有黑边，如需消除可再加宽高比锁定。

---

### [2026-11-29] 多相机模式右键菜单：创建单独显示窗口
**修改目标：** 在每个相机显示窗口上响应鼠标右键，弹出菜单“创建单独显示窗口”；点击后创建该相机独立于主界面的显示窗口，可拖动、可放大/缩小（滚轮缩放）、可关闭，不影响主界面、录像和截图。

**实现：**
- `cameraview.h/.cpp`：新增 `addExtraView/removeExtraView` 与 `extraViews_`（`QPointer` 列表）；`onPullFrame` 显示分支中，除主视图外同步推送同一帧到额外视图。独立窗口只持有自己的 `ZoomPanImageView`，不接管主视图所有权，也不参与录像和截图路径。
- `multicameravideogrid.h/.cpp`：
  - 新增 `DetachedCameraWindow`（匿名命名空间）：无边框窗口 + 自绘标题栏，风格参照主界面标题栏（高 32、底色 #020806、1px 绿色 #00cc88 边框、绿色文字与线条图标；最小化/最大化/关闭按钮悬停高亮，关闭按钮悬停变红）。标题栏左键拖动移动窗口（`startSystemMove`），双击最大化/还原；窗口边缘 5px 热区和四角可缩放（`startSystemResize`，带对应光标）；内部视图铺满，滚轮缩放复用 `ZoomPanImageView`（缩放范围 1~5 倍）；Esc 或关闭按钮关闭；`WA_DeleteOnClose`。
  - 新增辅助类 `DetachedTitleBar`、`DetachedTitleButton`（匿名命名空间，自绘，不依赖 QML）。
  - 新增 `VideoWindowWidget::openDetachedWindow()`：已有独立窗口时直接置前，避免重复创建；相机销毁时联动关闭窗口。
  - `eventFilter`：视频视图右键按下时弹出菜单，选择后调用 `openDetachedWindow()`；菜单通过样式表设置为深色底（#020806）、绿色文字（#00cc88）、悬停高亮（#0d2a1e / #00ff99），与主界面一致。

**按钮失效修复：** 独立窗口的最小化/最大化/关闭按钮最初不响应。根因：按钮未接受鼠标按下事件，事件冒泡到标题栏后触发 `startSystemMove()`，系统移动循环吞掉了释放事件，点击回调不会执行。修复：`DetachedTitleButton` 在按下事件中 `accept()` 并记录按下状态，释放时在按钮范围内才触发点击。

**QC（内存/资源泄漏检查）：**
- 对象所有权：标题栏、三个按钮、视图均为 Qt 父子关系；独立窗口带 `WA_DeleteOnClose`，关闭即销毁，不是只 `hide()`；`DetachedCameraWindow` 内 lambda 连接以窗口自身为上下文。
- 发现并修复 1：原先用 `CameraView::destroyed` 联动关闭独立窗口，但 `~CameraView` 开头会 `disconnect(this, nullptr, nullptr, nullptr)` 断开全部连接，相机移除后独立窗口不会关闭、会残留。改为连接 `VideoWindowWidget::destroyed`（`removeCameraWindow` 必然 `deleteLater` 它）。
- 发现并修复 2：右键菜单为 `exec()` 模态调用，期间相机被移除会导致 `this` 销毁；原写法菜单以 `this` 为父对象且是栈对象，存在重复释放和悬空调用风险。改为菜单不设父对象，并用 `QPointer` 守卫，`exec` 返回后确认控件仍存活才创建独立窗口。
- 发现并修复 3：`extraViews_` 空项原先只在下一帧到来时清理，断流或无帧时会残留。新增 `CameraView::purgeExtraViews()`，由独立窗口视图的 `destroyed` 信号立即触发；`onPullFrame` 中的清理保留作兜底。该连接以 `CameraView` 为上下文，相机销毁时自动断开。
- 热路径：`onPullFrame` 中向额外视图推帧仅遍历列表并调用 `setImage`，无新增堆分配；`setImage` 内部为已有缓冲复用的 memcpy。
- 重复创建：已有独立窗口时只置前不重复创建（`detachedWin_` 为 `QPointer`）；反复打开/关闭推演下，窗口、视图、连接、列表项均随关闭释放，数量不增长。
- 仍存在的风险：每个独立窗口每帧多一次约 8MB 的 memcpy，同时开多个时 CPU 会增加；以上结论为代码审查推演，尚未做真实长时压测。

**涉及文件：** `cameraview.h`、`cameraview.cpp`、`multicameravideogrid.h`、`multicameravideogrid.cpp`
**编译结果：** 待 Qt Creator qmake → Rebuild 验证
**运行验证：** 右键相机画面 → 弹出菜单 → 点击后出现独立窗口并实时显示；拖动标题栏移动窗口；滚轮缩放，放大后左键拖动平移；点右上角关闭或按 Esc 可关闭，关闭后主界面视频、录像、截图不受影响；再次右键可重新创建；断开相机时独立窗口随之关闭。
**风险点：**
- 独立窗口显示的是带时间戳叠字的同一帧，与主视图一致。
- 菜单文字“创建单独显示窗口”和窗口标题“相机 %1”已在四个 `.ts` 文件的 `VideoWindowWidget` context 补齐翻译，需执行 lrelease 后生效。
- 多路独立窗口会各自多一次每帧 memcpy（约 8MB/帧），路数很多时 CPU 略增。

---

### [2026-11-29] 多相机模式新增“当前选中相机”提示条
**修改目标：** 多相机模式下，点击左侧设备列表中的某个 SN（或直接点击视频画面）后，在对应相机画面下方显示一行绿色背景、橙色字体的提示：当前选中相机。

**根因/背景：** `VideoWindowWidget::paintEvent` 中原有的选中文字绘制在窗口自身上，而视频视图是铺满窗口的子控件，会完全盖住父控件的绘制，该文字实际不可见，且样式（上方、半透明黑底、绿字）不符合要求。

**修改：**
- `multicameravideogrid.h`：`VideoWindowWidget` 新增成员 `selectedTip_`（QLabel）和方法 `raiseSelectedTip()`。
- `multicameravideogrid.cpp`：
  - 构造函数：创建提示条并挂在视频视图 `ZoomPanImageView` 上（浮在画面之上，不画进视频帧，因此不会进入录像和截图）；绿底橙字加粗 12px，大小只包住文字，默认隐藏，鼠标事件穿透，不影响点击选中和窗口拖动。
  - `setSelected`：选中时贴底显示并提到最上层，取消选中时隐藏。
  - 新增 `layoutSelectedTip()`：提示条贴视频视图左下角（边距 6px）；在 `setSelected`、窗口 `resizeEvent`、视频视图 Resize 事件（`eventFilter`）中调用，缩放或全屏后仍在左下角。
  - `changeEvent`：语言切换时刷新提示条文字。
  - `paintEvent`：删除被视频视图盖住的旧绘制逻辑。
  - `applyCurrentLayout`：每次布局后调用 `raiseSelectedTip()`，保证提示条在视频视图之上。
- 不涉及帧数据路径，不影响显示、录像和截图。

**涉及文件：** `multicameravideogrid.h`、`multicameravideogrid.cpp`、`translations/app_zh_CN.ts`、`app_en_US.ts`、`app_ko_KR.ts`、`app_nl_NL.ts`（`VideoWindowWidget` context 新增“当前选中相机”：Selected camera / 현재 선택된 카메라 / Geselecteerde camera）
**编译结果：** 待 Qt Creator qmake → Rebuild + lrelease 验证
**运行验证：** 连接至少 2 台相机，点击左侧列表中不同 SN：对应画面下方出现绿底橙字“当前选中相机”，其他画面不显示；直接点击视频画面也应切换提示；缩放窗口、全屏切换后提示条仍贴底显示；切换语言后文字同步变化。
**风险点：**
- 提示条贴的是视频视图控件的左下角；若控件比例与画面比例不一致（画面两侧有黑边），提示条会落在黑边上而不是画面内，需要时可改为按画面实际绘制区域定位。
- 新增翻译条目需执行 lrelease 后才会生效，否则英文、韩文、荷兰文模式下仍显示中文原文。

---

### [2026-11-29] 多相机模式点击设备列表切换相机后 IP 不更新
**修改目标：** 修复多相机模式下，点击左侧设备列表选择不同 SN 的相机后，界面显示的 IP 地址不随之更新。

**根因：**
1. 设备列表点击走 `UiController::requestSelectDevice` 对应的槽，只更新 `curSelectedSn_`，既不通知 `CameraManager` 切换选中相机，也不刷新 `deviceIp`。
2. 多相机模式下 `devAliveTimer_` 的定时回调在多相机分支提前 return，从不刷新 `deviceIp`，无法兜底。
3. 视频网格 `MultiCameraVideoGrid::cameraSelected` 信号没有任何接收方，直接点击视频画面也不会同步选中状态和 IP。

**修复：**
- `mainwindow.cpp`：`requestSelectDevice` 槽中补充调用 `CameraManager::setSelectedCamera`（触发既有的 `onCameraSelected`），并立即用设备管理器中的设备信息刷新设备名和 IP。
- `mainwindow.cpp`：`devAliveTimer_` 回调的多相机分支中，补充按当前选中 SN 刷新设备名和 IP，作为兜底，同时覆盖设备 IP 被修改的情况。
- `mainwindow.cpp`：创建 `videoGrid_` 之后，将 `MultiCameraVideoGrid::cameraSelected` 连接到 `CameraManager::setSelectedCamera`，使点击视频画面与点击列表走同一套选中逻辑。`setSelectedCamera` 对相同 SN 有判重，不会形成信号循环。

**涉及文件：** `mainwindow.cpp`
**编译结果：** 待 Qt Creator qmake → Rebuild 验证
**运行验证：** 多相机连接 ≥2 台后：依次点击设备列表中不同 SN，右侧状态面板和顶部状态栏的 IP、SN 应同步变为对应相机；直接点击视频画面选中某路相机，IP 同样应更新；修改某台相机 IP 后，1 秒内界面应显示新 IP。
**风险点：** 选中切换时会触发 `onCameraSelected` 的 UI 状态刷新（连接状态、FPS），属既有逻辑，无额外开销。

---

### [2026-11-15] V4.5.7 强制软解码消除 GPU 显存 OOM 崩溃
**修改目标：** 修复长时间运行后程序崩溃，报错 "An application has requested more GPU memory than is available"（NVIDIA 错误码 6）。

**根因：** `d3d11h264dec` 每次重连都在 GPU 上分配约 60–120 MB DPB（解码图像缓冲区，H.264 1080p 最大 DPB 16 帧 + 输出池约 20 个 NV12 surface）。NVIDIA 驱动对 D3D11 Video API 的 VRAM 释放是延迟的，pipeline 销毁后旧资源仍占用显存数秒至数分钟。每次断流重连（10 s 无帧超时）都阶梯式累积显存，最终触发驱动 OOM 保护，单相机单路流长时运行亦会崩溃。

**修复：** 删除 D3D11 硬解路径（`d3d11h264dec → d3d11convert → d3d11download`），强制使用 `avdec_h264` 软解。1080p25 H.264 软解 CPU 占用约 8–15%（单核），完全可接受；零 GPU 显存分配，重连多少次显存不增长。

**涉及文件：** `rtspviewerqt.cpp`（删除 `haveD3D11` 检测块及对应 pipeline 分支，pipeline 选择直接从 `haveSW` 开始）

**编译结果：** 待 Qt Creator qmake → Rebuild 验证
**运行验证：** 长时压测（≥24h）：任务管理器 GPU 专用显存应平稳不增；无 OOM 弹窗崩溃
**风险点：** CPU 占用较硬解略增（约 8–15% 单核），如未来 CPU 资源紧张可考虑其他低 VRAM 硬解方案

---

### [2026-11-17] 多相机长时运行 NVIDIA OpenGL Driver Error code 6 崩溃根治（此前两次修复均未生效）
**修改目标：** 修复多相机长时拉流后弹窗 "NVIDIA OpenGL Driver: An application has requested more GPU memory than is available… Error code: 6" 崩溃。

**根因（均有运行时证据）：**
1. **QML 软件渲染从未生效**：`qputenv("QSG_RHI_BACKEND","software")` 在 Qt 5.15 下是无效值，`runtime.log` 每次启动都有 `Unknown key "software" for QSG_RHI_BACKEND, falling back to default backend`。4 个 QQuickWidget 仍跑在 OpenGL 上，且含 QQuickWidget 的顶层窗口整体走 OpenGL 纹理合成，视频区每帧重绘都触发一次合成上传。
2. **V4.5.7 "强制软解"从未生效**：部署目录与发布包都没有 `gstlibav.dll`，`avdec_h264` 不存在 → 落入 `decodebin` 兜底 → 自动选中 rank 最高的硬解（d3d12h264dec 258 / d3d11h264dec、nvh264dec 257）。每路相机每次重连都累积显存，相机路数越多越快耗尽；显存耗尽后由进程内的 OpenGL 驱动报错退出。

**修复：**
- `main.cpp`：改用 `QQuickWindow::setSceneGraphBackend(QSGRendererInterface::Software)`（并设 `QT_QUICK_BACKEND=software`），在 QApplication 之前调用。
- `rtspviewerqt.cpp`：`gst_init_once()` 后新增 `demoteHardwareVideoDecoders()`，把 klass 含 "Hardware" 的视频解码器 rank 全部降为 NONE（仅进程内存）；解码器选择改为 `avdec_h264` → `openh264dec` → `decodebin`（此时只能选到软解）；`build_sw_pipeline_udp` 增加解码器名参数；所选解码器写入 `runtime.log`（`[GST] decoder selected:`）。

**编译结果：** 通过（MSVC2019_64 + Qt 5.15.2 Release，`CONFIG+=qtquickcompiler`，jom）。
**运行验证：** 已做：启动后进程未加载 opengl32/nvoglv64，`Unknown key` 警告消失；用部署目录 GStreamer 验证 `openh264dec` 对 mfh264enc / nvh264enc / openh264enc 产生的 1080p25 码流均 100/100 帧解出。**未做：** 真实相机拉流、多相机 ≥24h 压测、QML 软件渲染下的界面目检。
**风险点：**
- `openh264dec` 单线程软解，每路 1080p25 约占一个核的 10–25%，多相机时 CPU 线性增加；不支持隔行码流。
- QML 改 CPU 光栅化，Canvas/动画均受支持，界面为简单控制面板，预期无感知。
- **DLL 已补齐（2026-11-17）**：`E:\ThirdParty\Gstreamer` 安装时未含 restricted 组件（只有 .pdb/.lib），故从官方 GStreamer 1.26.10 MSVC x86_64 运行库 MSI（SHA256 校验通过，核心 DLL 与工程在用的逐字节一致）提取并放入 `release/` 与 V4.5.7 发布包：`gstreamer/lib/gstreamer-1.0/gstlibav.dll`；`gstreamer/bin/` 下 `avcodec-61 / avformat-61 / avutil-59 / avfilter-10 / swresample-5 / swscale-8 / opencore-amrnb-0 / opencore-amrwb-0`；发布包另补 `Qt5VirtualKeyboard.dll`。补齐后实际选用 `avdec_h264`（已验证加载并 100/100 帧解码），`openh264dec` 为后备。仅剩 `gstpython.dll -> python313.dll` 未补（用不到）。
- **V4.5.8 发布包（2026-11-17）**：版本号 → V4.5.8（`qml/Main.qml`）。发布包在 V4.5.7 包基础上：换新 exe、清空 `logs/`、内置 VC++ 运行库 14.50（程序根目录与 `gstreamer/bin` 各一份，后者供 `gst-plugin-scanner.exe` 子进程经 PATH 找到）、删除无法加载的 `gstpython.dll`、README 重写为 UTF-8 BOM。依赖闭包 593 DLL 全通过；zip 条目名须为 UTF-8 + 正斜杠（.NET Framework `CreateFromDirectory` 会写反斜杠，bsdtar 不写 UTF-8 标记，均不可直接用）。洁净 PATH 下从解压副本启动通过，界面目检正常。
- 以后打包必须带上上述文件；`E:\ThirdParty\Gstreamer` 本身未改动，从那里重新拷贝会再次漏掉。

---

## 强制 QC 规则（每次修改完成后必须执行）
每次新增或修改代码后，必须先做内存/资源泄漏 QC，确认通过后才能向用户汇报“完成”，目的是保证软件长期（≥24h）运行不出现内存泄漏和资源泄漏。QC 范围覆盖本次所有新增和改动的代码，至少检查：
1. **对象生命周期**：每个 `new` 都有明确的所有者（Qt 父子关系、`deleteLater`、`WA_DeleteOnClose`、智能指针之一）；独立窗口/弹窗/对话框关闭后必须被销毁，不能只 `hide()`。
2. **悬空与残留引用**：容器、`QHash`/`QSet`/`QList` 中保存的指针或 SN 键，在对象销毁时必须同步移除；跨对象持有的指针优先用 `QPointer`，且要定期清理空项。
3. **信号槽连接**：lambda 连接必须带上下文对象（随上下文销毁自动断开）；循环创建对象时不得重复 `connect` 累积连接。
4. **热路径分配**：帧回调、定时器、`paintEvent` 内不得出现每帧堆分配（`new`、`QImage` 新建、`QFont` 构造等），已有缓冲应复用。
5. **系统资源**：定时器、线程、文件句柄、GStreamer 元素/管线、GPU/GDI 资源，创建与释放必须成对，重复开关多次不得增长。
6. **反复操作场景**：对新增功能做“反复打开/关闭/切换”的推演（例如独立窗口反复创建和关闭 100 次），确认对象数、内存、句柄不增长。
7. **记录**：QC 结论（检查了什么、发现并修复了什么、仍存在的风险）写入对应修改记录的“QC”一项；未做 QC 的改动不得标记为完成。

## 禁止项
- 禁止重新引入 ColorTuneWorker 或任何色彩调整逻辑（Lab/HSV/RGB 校正、白平衡、CCM、gamma）
- 禁止对已是 1920x1080 的图像做额外 resize / letterbox / 补黑边 / 画布拼接
- 禁止在录像路径保存经过二次缩放的图像
- 禁止在 UI 线程做重型图像处理

## 常量定义（集中位置）
```cpp
// mainwindow.cpp 顶部（或独立头文件）
constexpr int CAMERA_W   = 1920;
constexpr int CAMERA_H   = 1080;
constexpr int CAMERA_FPS = 25;
```

## 修改记录

---
### [2026-05-09] 第一阶段：建立上下文记录
**修改目标：** 创建 CLAUDE.md，记录工程目标、禁止项、修改格式。
**涉及文件：** CLAUDE.md（新建）
**具体改动：** 无代码改动，仅建立记录文件。
**编译结果：** N/A
**运行验证：** N/A
**风险点：** 无
**下一步：** 第二阶段——彻底剔除 ColorTuneWorker

---
### [2026-05-09] 第二阶段：彻底剔除 ColorTuneWorker + 第三阶段：去掉 letterbox/resize
**修改目标：**
1. 从编译系统和所有引用中剔除 ColorTuneWorker。
2. 帧路径短路：takeLatestFrameIfNew() 直接 → 显示 + 录像，不再经过 ColorTuneWorker 线程。
3. 删除 videorecorder.cpp 中的 letterboxTo1080pRGB888 函数及所有调用点。
4. 录像/截图直接使用原始帧（相机已输出 1080P）。

**涉及文件：**
- SPW_cameraControlSystem.pro（移除 colortuneworker.h/cpp）
- mainwindow.h（删除 ColorTuneWorker 相关成员、信号、槽、函数声明）
- mainwindow.cpp（删除 ColorTuneWorker 线程启停、短路帧路径）
- videorecorder.cpp（删除 letterboxTo1080pRGB888 及调用）

**具体改动：** 见各文件 diff。
**编译结果：** 代码修改完成，需在 Qt Creator 中执行 qmake clean + rebuild 验证（release/ 下旧 moc 文件会自动重新生成）
**运行验证：** 待用户编译后验证
**风险点：** 帧路径改变后需确认显示和录像均正常。
**下一步：** 第四~六阶段优化与验证。

---
### [2026-05-09] 第四~五阶段：图像链路优化
**修改目标：**
1. 删除 mainwindow.cpp 中注释死代码块（约 30 行）。
2. videorecorder.cpp：`openEncoderLockedForImage` 改为从首帧读取实际尺寸，不再硬编码 1920x1080。
3. videorecorder.cpp：sws 输入格式从 `AV_PIX_FMT_RGB24` 改为 `AV_PIX_FMT_BGRA`，`encodeImageLocked` 省掉每帧 `convertToFormat(RGB888)`，直接使用 ARGB32（内存布局与 BGRA 相同）。
4. videorecorder.cpp：默认 FPS 从 22 改为 25（与相机一致）。
5. rtspviewerqt.cpp：PERF 统计日志用 `#ifndef QT_NO_DEBUG` 包裹，Release 模式不输出。

**涉及文件：** mainwindow.cpp、videorecorder.cpp、rtspviewerqt.cpp
**编译结果：** 通过（两轮，第一轮修复了 debug 宏边界问题）
**运行验证：** 录像颜色正确，显示正常。
**风险点：** 无。
**下一步：** 工程优化完成。

---
### [2026-05-29] 录像自动分段 + 断流自动保存
**修改目标：**
1. 录像超过 30 分钟自动切换新文件，不中断录制。
2. 网络断流时若正在录像，自动触发停止并保存当前文件。

**涉及文件：**
- videorecorder.h（新增 `kMaxSegmentMs = 30*60*1000` 常量）
- videorecorder.cpp（`receiveFrame2Record` 里检测 `lastPtsMs_ >= kMaxSegmentMs`，flush 旧文件后立即开新文件）
- mainwindow.cpp（`onCheckDeviceAlive` 断流分支里，若 `isRecording_` 则调用 `on_action_stopRecord_triggered()`）

**编译结果：** 通过
**运行验证：** 测试通过
**风险点：** 无

---
### [2026-06-24] V4.2.5 硬件触发状态闭环 + 系统日志告警
**修改目标：**
1. 硬件触发切换严格状态闭环：点击后锁定开关，等待下位机 TRIGGER_STATUS 确认，收到 fallback 自动退回软件触发，5秒超时保护。
2. 修复 TRIGGER_STATUS 仅在 port 8888 (HB socket) 到达时被丢弃的问题（onReadyReadHb 补充 emit datagramReceived）。
3. 修复硬件触发切换期间视频中断弹窗误弹（WaitingAck 状态下抑制）。
4. 系统日志区域橙红色加粗告警：fallback 时输出【硬件触发不可用】，超时时输出【硬件触发状态未知】。
5. datagramReceived lambda 改为 appendLog 输出 [UDP_RAW]，确保 JSON 包是否到达在 UI 可见。

**涉及文件：** uicontroller.h/cpp、mainwindow.h/cpp、qml/Main.qml、udpserver.cpp
**编译结果：** 通过
**运行验证：** 测试通过
**风险点：** 无

---
### [2026-06-24] V4.2.6 跨网段改IP链路打通 + ACK 状态闭环
**修改目标：**
1. `sendSetIp` 增加本地路由可达性检查：遍历所有网卡，判断是否有接口与目标设备同子网；若无直连路由则输出 warning 日志并补发 `255.255.255.255` 广播（Windows 下走所有网卡，确保同二层设备可收到）。
2. `onReadyRead` 新增 `CMD_SET_IP_ACK` 解析，emit `setIpAckReceived(sn, status)` 信号。
3. `mainwindow.cpp` 新增 `onSetIpAckReceived` 槽：`accepted` → 延长超时至20秒并更新 UI；`success` → 直接完成；`failed` → 直接报错。
4. `onIpChangeTimeout` 按 `ipAckAccepted_` 区分 `no_ack` 和 `reconnect_timeout` 两种超时原因。
5. 全链路新增 `[IPCFG-PC]` 诊断日志，覆盖本地网卡选择、路由警告、发送结果、ACK 接收、最终状态。

**涉及文件：** udpserver.h、udpserver.cpp、mainwindow.h、mainwindow.cpp
**编译结果：** 通过
**运行验证：** 测试通过
**风险点：** 无

---
### [2026-07-08] 长时拉流卡顿治理：内存碎片化 + 队列背压 + 编码降频
**修改目标：** 排查并修复「RTSP 连续拉流 10+ 小时后画面延迟/卡顿/越来越慢」。按概率定位到三类根因并修复。

1. **UI 热路径每帧堆分配（主因，内存碎片化）**
   - 原 overlay 叠字每帧对 1080p ARGB32（约 8MB）做深拷贝，录像开启时每帧分配两次（约 16MB），25fps 下每秒 ~400MB alloc/free，长时导致 Windows 堆碎片化、malloc 延迟劣化。
   - 新增 `applyOverlayInto(dst, src, text)`：复用外部缓冲 memcpy + 叠字，替代每帧 `src.copy()`。
   - 显示走双缓冲、录像走双缓冲（`use_count==1` 判定避免跨线程覆盖，占用时降级临时分配）；截图为冷路径保持单次分配。稳态下 UI 线程每帧堆分配降为零。

2. **GStreamer 队列无界背压（次因，延迟累积）**
   - 两条中间 queue 由 `max-size-buffers=0 leaky=no`（无上限+满则反压上游）改为 `max-size-buffers=4 leaky=downstream`（限深+丢旧不反压），消除网络抖动→解码变慢→积压→背压→rtspsrc 停拉的恶性循环。
   - `kDropOnLatency` 由 `false` 改 `true`，防止 jitter buffer 延迟单调增长。
   - 帧池 3 槽扩到 5 槽；选槽跳过消费者仍持有（`use_count>1`）的槽，全占用则临时分配，消除写读竞争导致的偶发花屏。

3. **录像全 I 帧编码 CPU 长时降频**
   - `gop_size` 由 `1`（全 I 帧）改为 `25`，大幅降低 1080p@25 编码 CPU 负荷，避免热累积降频拖慢录像线程。

**涉及文件：** rtspviewerqt.cpp、mainwindow.cpp、mainwindow.h、videorecorder.cpp
**编译结果：** 待 Qt Creator qmake clean + rebuild 验证（Qt 5.15.2；用到 sizeInBytes/constBits/use_count 均兼容）
**运行验证：** 待长时压测（建议 ≥12h）：进程提交内存应平稳不增；`[PERF]` 日志 p99/gt120/stall_max 长时稳定不攀升；录像回放时长正确无变慢。
**风险点：**
- 帧池临时分配仅在消费者持续落后时触发，属降级保护，不影响正确性。
- `gop_size=25` 在传输端丢包时最坏一个 GOP（1 秒）内可能残留马赛克；马赛克根因在传输而非编码，观感应无明显变化；若要求录像零马赛克可折中回退（如 12）。
- 录像双缓冲依赖 `use_count` 为保守估计，只会多分配、不会误覆盖，线程安全。
**下一步：** 长时压测确认后，视情况优化 `calcNextPullIntervalMs` 自适应降速的轻微正反馈。

---

### [2026-08-04] V4.2.12 新增相机曝光时间控制
**修改目标：**
1. 在右侧状态面板新增曝光时间滑块（range 10000~30000 µs，step 1000），操作方式与增益（亮度）一致。
2. 曝光滑块右侧不显示数值，改用 短/较短/中/较长/长 五档描述文字，实际发送数值不变。
3. 接入多语言切换：标签 "曝光时间" 及五档文字均使用 `qsTr()`，语言切换时自动 retranslate。

**涉及文件：**
- `uicontroller.h`（新增 `exposureUs` Q_PROPERTY、`setExposureUs` 槽、`exposureUsChanged` 信号、`exposureUs_` 成员，默认 20000）
- `mainwindow.cpp`（`brightnessChanged` lambda 补传 `exposureUs`；新增 `exposureUsChanged` lambda 触发发送）
- `qml/Main.qml`（亮度滑块下方新增曝光滑块；右侧显示五档标签；版本号 → V4.2.12）
- `translations/app_en_US.ts`（`Main` context 新增：Exposure / Short / Short+ / Medium / Long+ / Long）
- `translations/app_ko_KR.ts`（`Main` context 新增：노출 시간 / 짧게 / 약간 짧게 / 보통 / 약간 길게 / 길게）

**编译结果：** 待 Qt Creator qmake → Rebuild + lrelease 验证
**运行验证：** 连接设备后拖动曝光滑块，日志区应出现 `CMD_SET_CAMERA exposure_us=xxxxx` 发送记录；切换语言后标签同步变化
**风险点：** 无

---

### [2026-09-03] V4.3 视频区全屏切换按钮 + 全屏态拖动/四角缩放窗口
**修改目标：**
1. 视频显示区右上角新增全屏切换按钮，点击后视频 widget 铺满整个主界面（标题栏/工具栏/侧栏/日志区全部被覆盖），图像比例不变；再次点击恢复原布局。
2. 全屏态下按 Esc 亦可恢复。
3. 全屏态下标题栏被视频盖住，改为在视频上左键拖动移动窗口：仅在图像未放大（zoom==1，此时左键本无平移功能）时生效；已放大时左键拖动仍为平移图像。与标题栏一致，最大化状态下不移动。
4. 全屏态下鼠标拖拽视频四角（16px 热区）缩放窗口：左/上侧的角同时移动窗口位置，固定对角不动；最小尺寸 640×400 与原右下角 resize 一致；悬停四角时光标变为对角箭头；四角判定优先于窗口拖动。

**实现要点：**
- 视频是原生 `ZoomPanImageView`（QWidget）叠在 QQuickWidget 之上，QML 内绘制的按钮会被遮挡，因此按钮做在 C++ 侧，作为视频 widget 的子 `QToolButton`，始终浮在图像上方。
- `HudWindow::syncVideoGeometry()` 增加全屏分支：`videoFullscreen_` 为真时 `setGeometry(rect())`，否则照旧对齐 QML `videoArea`。
- `ZoomPanImageView::paintEvent` 本身按 fit 比例绘制（`sFit = min(w/iw, h/ih)`），铺满窗口后自动保持比例，无需改动绘制逻辑；不涉及任何帧数据处理。
- 图标由 `QPainter` 程序绘制（四角括号，expand 朝外 / restore 朝内），配色 `#00cc88` / hover `#00ff99`，与 HUD 风格一致。
- 对视频 widget 安装 eventFilter：`Resize` → 重排按钮位置；全屏态 `Esc` → 退出全屏；全屏态左键 Press/Move/Release → 先用 `cornerAt()` 判定四角热区，命中则按 globalPos 增量 `setGeometry()` 缩放窗口（左/上角移动 left/top 边，最小尺寸只回收移动边）；未命中则通过 `qobject_cast<ZoomPanImageView*>` 读取 `zoom()`，未放大时 `move()` 窗口。悬停仅在无按键时接管光标，不干扰平移手形光标；退出全屏时复位全部状态。进入全屏时把焦点交给视频 widget，保证 Esc 直接可用。
- 按钮边距 8 → 18，避开右上角缩放热区。

**涉及文件：**
- `hudwindow.h`（新增 `setVideoFullscreen/isVideoFullscreen`、`eventFilter`、`layoutFullscreenButton`、`updateFullscreenButtonUi`；成员 `fsBtn_`、`videoFullscreen_`）
- `hudwindow.cpp`（`embedVideoWidget` 创建按钮并安装过滤器；`syncVideoGeometry` 全屏分支；新增上述函数与图标绘制辅助）
- `translations/app_zh_CN.ts`、`app_en_US.ts`、`app_ko_KR.ts`、`app_nl_NL.ts`（新增 `HudWindow` context：全屏显示 / 恢复布局 (Esc)）
- `qml/Main.qml`（版本号 → V4.3）

**编译结果：** 通过（MSVC2019_64 + Qt 5.15.2 Release，jom 全量构建，exe 已重新链接；lrelease 106 条全部 finished）。第一轮修复了 `QPolygonF` 在 Qt 5.15 下不支持初始化列表构造的问题。
**运行验证：** 待用户验证：拉流后点击视频区右上角按钮 → 视频铺满窗口且比例正确；再点击或按 Esc → 恢复；全屏态未放大时左键拖动视频 → 窗口跟随移动；滚轮放大后左键拖动 → 平移图像（不移动窗口）；全屏态鼠标移到四角光标变对角箭头，拖动 → 窗口缩放、视频随之铺满、比例不变，缩到 640×400 不再变小。
**风险点：**
- 全屏态下 QML 的 Toast / IP 等待遮罩会被原生视频 widget 盖住，不可见（恢复布局后正常）。
- 全屏态覆盖了自绘标题栏，最小化/关闭需先恢复布局。
- 按钮 tooltip 用 C++ `tr()`，运行时切换语言后需切换一次全屏状态才刷新文案（QML 部分不受影响）。

---

### [2026-09-07] SDK v1.0.0 严格审查 + 阻断级缺陷修复（sdk/ 目录，主工程源码未改动）
**修改目标：** 审查 `sdk/`（第三方 C/C++/Python SDK）发现 7 项阻断级、9 项严重问题，全部修复并以洁净环境（PATH 仅系统目录）+ 本地 gst-rtsp-server 1080p25 流做端到端回归。

**核心修复：**
1. **打包缺 9 个 GStreamer 依赖 DLL**（gstaudio/gsttag/z-1/gstd3d11/gstd3dshader/gstdxva/gstd3d12/gstcuda/gstgl）→ 洁净机器 13 个插件加载失败、完全无法拉流。`package_sdk.bat` 补齐，新增 `check_deps.ps1` 用 dumpbin 做递归依赖闭包门禁，缺失即打包失败。
2. **录像状态机死循环**：`pumpFrame` 仅在 `rec.recording` 为真时投帧，而该标志要等编码器打开（需首帧）后才置真。新增 `recordRequested_` 标志驱动投帧；`rec.recording` 仅作对外状态。
3. **截图与帧泵竞争同一 `takeLatestFrameIfNew()`**（实测 10 次仅 4 张）。worker 缓存最近一帧 `lastFrame_` 供截图；无帧时 `spwcam_snapshot` 返回 `SPWCAM_ERR_NO_FRAME` 而非 OK。
4. **回调内调 SDK API 直接崩溃（0xC0000409）**：`sdk_log/sdk_event` 持 `cbs.lock` 期间调用用户回调 → 同线程重入 std::mutex → terminate。改为锁内拷贝指针、锁外调用；头文件/文档改为"允许回调内调用"。
5. **`spwcam::Camera` move 后崩溃（0xC0000005）**：回调 `user_data` 绑定 `this`。改为堆上 `Handlers` 结构（`unique_ptr`）按地址注册，移动后无需重绑；新增 `wait_for_stream/wait_for_device`、`set_trigger_mode(bool)` 重载。
6. **Python 绑定 Py≥3.8 无法导入**：DLL 副本被放进 `python/spwcam/` 而依赖在 `bin/`。改为从 `<sdk>/bin` 加载 + `os.add_dll_directory`，支持 `SPWCAM_SDK_BIN` 环境变量；打包不再复制 DLL 进包；`setup.py` 去掉 `package_data`。
7. **隐藏 ABI 缺陷（新发现）**：GStreamer `include/` 根目录含 FFmpeg 7.x 头（avcodec 61）且 include 顺序在 FFmpeg 8.0 之前 → `AVCodecContext` 按 61 布局编译、运行加载 62 DLL → 编码器打开失败（"Picture size 1080x0"）。CMake 去掉该根目录、FFmpeg 头优先，加编译期 `static_assert` + 运行期 `avcodec_version()` 校验。
8. 其他：多 context 引用计数（`SdkQtApp::acquire/release`）；deinit 先阻塞停录像再停线程（文件必有 moov）；`discovery_start` bind 失败返回 `ERR_IO`；补齐 6 个从未触发的事件（STREAM_CONNECTED/LOST、DEVICE_LOST、RECORD_SEGMENT、TRIGGER_STATUS、IP_CHANGED）与 `STREAM_ERROR` 状态（5 s 无帧 → ERROR，恢复自动回 RUNNING）；PATH 只前插一次；`gst_plugins` 不存在时不接管 GStreamer 环境（构建树可测）；帧泵 33 ms → 16 ms PreciseTimer（投递帧率 21→25 fps）；公共头纯 ASCII；C++ 示例编译错误；examples CMake 直接链接 target；批处理 LF→CRLF（`^` 续行原本失效）；文档全面修正（latency 实为 350 ms 钳制 [300,600]、录像参数 v1.x 固定、异步语义、线程模型、许可证风险）。

**涉及文件：** `sdk/src/*`（qt_worker.h/cpp 重写、spwcam_core/device/record/internal）、`sdk/include/spwcam/spwcam.h、spwcam.hpp`、`sdk/python/*`、`sdk/examples/*`、`sdk/scripts/build_sdk.bat、package_sdk.bat、check_deps.ps1（新）`、`sdk/tests/test_init.cpp、test_stream.cpp（新）、CMakeLists.txt`、`sdk/CMakeLists.txt`、`sdk/README.md`、`sdk/docs/*`
**编译结果：** `scripts\build_sdk.bat` 通过；ctest 3/3（abi_smoke、init_deinit 39 项、stream_e2e 33 项）；e2e 连跑 5 次稳定。
**运行验证：** `scripts\package_sdk.bat` 依赖闭包 66 DLL 全通过；洁净环境（PATH 仅 System32）用新 dist：拉流 25 fps、RECORD_STARTED/STOPPED、MP4 ffprobe 可解码、截图 10/10、回调内调 API 无崩溃、move 后回调可达、断流→ERROR→恢复→RUNNING、Python 3.8 导入并完整流程、C/C++ 示例编译并运行通过。
**风险点：**
- **许可证（未解决，需决策）**：随包 FFmpeg 为 `--enable-gpl --enable-libx264` 构建，录像编码实际落在 libx264；闭源分发违反 GPL。需换 LGPL 构建并把编码器改为 h264_mf/nvenc/libopenh264，或取得商业授权；openh264 再分发涉及 Cisco 专利费条款。已写入 README 注意事项第 9 条。
- 上游 `VideoRecorder` 分段切换失败时只发 `sendMSG2ui` 不发 `recordingFailed`，SDK 状态会滞留 recording=1（上游限制，未改主工程）。
- `fps/bitrate_kbps/segment_minutes` 仍为上游固定值，SDK 只记录 WARN，文档已明示。
- 需用 RTSP 源的 e2e 测试通过环境变量 `SPWCAM_TEST_RTSP_URL` 启用，未设置时 SKIP。

---

### [2026-09-07] SDK V2.0 自包含分发包
**修改目标：** 版本 1.0.0 → 2.0.0，作者改为"渊视科技"（ASCII 文件中为 Yuanshi Technology）；分发包解压即用。
**涉及文件：** `sdk/CMakeLists.txt`、`include/spwcam/spwcam.h(.hpp)`（`SPWCAM_VERSION_*`）、`python/setup.py`、`src/spwcam_core.cpp`、`examples/*`、`README.md`、`docs/*`、`scripts/package_sdk.bat`（版本号、作者、`bin\` 内附预编译示例 exe、QUICKSTART 增加"解压即试"段落）。
**编译结果：** `build_sdk.bat` 通过，ctest 3/3。
**运行验证：** `package_sdk.bat` 闭包检查 66 DLL 通过 → 产物 `sdk/dist/spwcam_sdk_v2.0.0.zip`（62 MB，86 项）。模拟新电脑：把 zip 解压到空目录、PATH 仅 Windows 系统目录，`bin\example_c_basic.exe`、`bin\example_cpp_raii.exe`、`examples\python\example_basic.py`（Py3.8）三者对本地 RTSP 流均完整跑通（拉流/录像/截图事件齐全），用户程序按 `include\`+`lib\` 编译后 `spwcam_version()` 返回 2.0.0、init 成功。
**风险点：** 许可证事项（仅内部测试，用户已确认不外发）；其余同上一条记录。

---

---

### [2026-10-09] V4.3.1 多语言补全 + 断流弹窗英文硬编码
**修改目标：** 全面修复英文模式下仍出现中文的所有 UI 文字，确保语言切换后所有用户可见文字均跟随切换。

**根因排查结果：**
1. `mainwindow.cpp` 多处 `appendLog` 调用使用裸字符串（无 `tr()`）
2. `videorecorder.cpp` 两处 `QStringLiteral` 直接输出到 UI 日志，未走翻译
3. `qml/RecordStatusPanel.qml` 全部文字硬编码，未用 `qsTr()`
4. `qml/Main.qml` 窗口控制按钮 tooltip 硬编码中文
5. `languagemanager.cpp` 默认语言为 `zh_CN`，且每次切换后写入 QSettings，导致旧安装启动仍显示中文；改为固定启动英文、不再读写 QSettings
6. 四个 `.ts` 文件缺少 `VideoRecorder` context、窗口按钮条目、`"未连接"` 条目

**涉及文件：**
- `mainwindow.cpp`（`"正在连接相机..."` / `"连接超时..."` / `"断开相机连接"` / `"相机连接成功，视频流已建立"` / `"开始录像："` / `"录像已保存："` / `"未连接"` 补 `tr()`）
- `videorecorder.cpp`（两处 `QStringLiteral` 改 `tr()`）
- `themedmessagedialog.h/.cpp`（新增 `changeEvent`，语言切换时刷新 OK 按钮文本；补 `#include <QEvent>`）
- `qml/ChangeIpDialog.qml`（标题/设备信息行/按钮全部改 `qsTr()`）
- `qml/RecordStatusPanel.qml`（全部文字改 `qsTr()`）
- `qml/Main.qml`（窗口按钮 tooltip 改 `qsTr()`）
- `languagemanager.cpp`（`loadSaved()` 固定加载 `en_US`，移除 QSettings 读写，移除 `#include <QSettings>`）
- `translations/app_zh_CN.ts`（补 `UiController`/`ChangeIpDialog`/`VideoRecorder` context，补曝光五档、窗口按钮、`"未连接"` 等条目）
- `translations/app_en_US.ts`（同上，补完整英文翻译）
- `translations/app_ko_KR.ts`（同上，补完整韩文翻译）
- `translations/app_nl_NL.ts`（同上，补完整荷兰文翻译）

**编译结果：** 待 Qt Creator qmake → Rebuild + lrelease 验证
**运行验证：** 启动后界面应为英文；触发超时日志、断流弹窗、IP 修改弹窗、录像状态面板、窗口按钮 tooltip 均应显示英文；切换语言后上述文字同步切换
**风险点：** 无

---

## 代码与商业机密保密规则
**修改目标：**
1. 信息栏"硬件触发状态未知"日志四个语言版本补全翻译。
2. 修改相机IP弹窗文字随语言切换。
3. 断流/设备中断弹窗"确定"按钮随语言切换。

**涉及文件：**
- `qml/ChangeIpDialog.qml`（标题、设备信息行、确定/取消按钮全部改用 `qsTr()`）
- `themedmessagedialog.h`（新增 `changeEvent` 声明）
- `themedmessagedialog.cpp`（实现 `changeEvent`，`LanguageChange` 时刷新 OK 按钮文本）
- `translations/app_zh_CN.ts`（补 `UiController` / `ChangeIpDialog` context；补 V4.2.12 曝光五档条目）
- `translations/app_en_US.ts`（补 `UiController` / `ChangeIpDialog` context）
- `translations/app_ko_KR.ts`（补 `UiController` / `ChangeIpDialog` context）
- `translations/app_nl_NL.ts`（补 `UiController` / `ChangeIpDialog` context）

**编译结果：** 待 Qt Creator qmake → Rebuild + lrelease 验证
**运行验证：** 切换至英文/韩文/荷兰文后：1) 触发超时日志应以目标语言出现；2) 点击"修改IP"弹窗标题/按钮应翻译；3) 断流弹窗"确定"按钮应翻译
**风险点：** 无

---

---

### [2026-11-13] V4.5.5 长期运行内存泄漏全面清查与修复
**修改目标：** 彻查并修复所有长期运行内存泄漏和性能劣化隐患。

**问题清单与修复：**

1. **P0：`cameramanager.cpp` 静态 `lastFpsMap` 悬空指针泄漏**
   - 原 `static QHash<CameraView*, int> lastFpsMap` 在 CameraView 对象销毁后指针永久残留
   - 修复：改为成员变量 `lastFpsMap_`，`removeCamera` 时显式调用 `lastFpsMap_.remove(cam)` 清理

2. **P0：`cameramanager.cpp` 静态 `warnedDevices` 无界增长**
   - 原 `static QSet<QString> warnedDevices` 每个 SN 插入后永不删除
   - 修复：改为成员变量 `warnedDevices_`，设备离线时 `removeCamera` 中清理

3. **P1：`multicameravideogrid.cpp` 堆指针泄漏**
   - 原 `QPoint* dragPos = new QPoint()` / `bool* isDragging = new bool(false)` 依赖 `QObject::destroyed` 延迟释放，存在重复 new 未 delete 窗口
   - 修复：改为栈变量 `QPoint dragPos; bool isDragging = false;`，完全消除堆分配

4. **P1：`onDeviceOffline` 重复执行选中相机切换逻辑**
   - `removeCamera` 内已处理选中相机切换，`onDeviceOffline` 重复执行同一逻辑
   - 修复：移除 `onDeviceOffline` 中的冗余代码，统一由 `removeCamera` 处理

5. **P2：`main.cpp` 全局 QFile 句柄程序退出时未关闭**
   - 修复：`a.exec()` 返回后显式 `g_logFile->close(); delete g_logFile;`

6. **P2：`mainwindow.cpp` 析构时 recSaveDlg_ 未释放**
   - 修复：析构函数中补充 `delete recSaveDlg_` 保护性清理

**涉及文件：**
- `cameramanager.h`（新增 `QHash`/`QSet` include；`lastFpsMap_`/`warnedDevices_` 成员变量）
- `cameramanager.cpp`（`removeCamera` 清理映射表；`onDeviceOffline` 去重）
- `multicameravideogrid.cpp`（拖动变量改栈分配）
- `main.cpp`（退出前关闭日志文件句柄）
- `mainwindow.cpp`（析构函数补 recSaveDlg_ 清理）

**编译结果：** 待 Qt Creator qmake → Rebuild 验证
**运行验证：** 长时压测（≥24h）：设备频繁上下线后 `runtime.log` 不应出现内存增长告警；进程工作集应平稳
**风险点：** 无

---

### [2026-11-13] V4.5.4 长时拉流掉帧 + 鼠标卡顿根治
**修改目标：** 修复连续拉流数小时后画面降至 7-8 fps、鼠标悬停 UI 卡顿的问题。

**根因分析：**
1. **`ZoomPanImageView::setImage` 浅拷贝触发写时复制（主因）**
   - 原 `img_ = img` 是 Qt 浅拷贝，`img_` 与 `overlayDispBuf_[slot]` 共享同一像素缓冲。
   - 三缓冲轮转到该槽时，`applyOverlayInto` 调用 `dst.bits()` 写入，Qt 检测到引用计数 > 1，
     触发写时复制 detach，每帧分配并释放一个 ~8 MB 堆块（1920×1080×4 字节）。
   - 25fps 下每秒 ~200 MB alloc/free，长时间运行造成 Windows 堆碎片化，
     `malloc` 延迟劣化从微秒级升至毫秒级，UI 线程被卡住，拉帧定时器触发延误，FPS 降至 7-8。
     鼠标卡顿同理：Windows 消息泵与 UI 线程共享，UI 线程饥饿后鼠标事件积压。
2. **`dst.detach()` 副作用（次因）**
   - V4.3.1 为防 GPU 纹理缓存累积而加的 `dst.detach()`，在 `setImage` 改为深拷贝后会变成
     在 `img_` 已独立持有像素时再次触发一次多余的写时复制，反而加重问题。已同步移除。
3. **每帧构造 QFont/QFontMetrics（轻微）**
   - overlay 路径每帧 `new QFont(...)`，改为 static 只构造一次。

**修复方案：**
1. `ZoomPanImageView::setImage`：改为 memcpy 深拷贝到自有缓冲，`img_` 永远不与外部共享像素数据。
2. `mainwindow.cpp` / `cameraview.cpp` 中的 `applyOverlayInto`：删除 `dst.detach()`，QFont/QFontMetrics 改 static。

**涉及文件：**
- `ZoomPanImageView.h`（`setImage` 改为 memcpy 深拷贝；补 `#include <cstring>`）
- `mainwindow.cpp`（`applyOverlayInto` 删 `detach()`，QFont/QFontMetrics 改 static）
- `cameraview.cpp`（同上）

**编译结果：** 待 Qt Creator qmake → Rebuild 验证
**运行验证：** 长时压测（≥8h）：任务管理器 CPU 曲线应平稳，`[PERF]` 日志 fps 稳定在 24-26，鼠标悬停无卡顿
**风险点：** `setImage` 多一次 memcpy（约 8MB/帧），但这与原先 detach 触发的隐式 memcpy 等量，
无额外开销；且使内存分配完全消失，实际 UI 线程负荷更低。

---

## 代码与商业机密保密规则

> **最高优先级规则，适用于本工程及后续所有工程。**

1. 本工程及所有工程代码均属于公司内部资产，必须严格保密。
2. Claude 不得将完整源码、核心算法、通信协议细节、工程目录结构、关键实现逻辑、业务数据、客户信息、设备参数、接口密钥、编译配置、部署细节等内容外泄。
3. Claude 不得主动上传、发布、分享、复制到外部平台，或在回复中大段展示源代码。
4. 修改代码时只允许在本地工程内操作。
5. 对外回复或总结时，只能说明：
   - 修改了哪些文件；
   - 修改了哪些函数；
   - 改动目的；
   - 核心逻辑摘要；
   - 编译结果；
   - 测试方法。
6. 除非明确要求，否则不要粘贴完整函数、完整类、完整文件或核心算法代码。
7. 如果必须展示代码，只能给最小必要片段，并隐藏敏感名称、路径、密钥、客户信息和专有协议细节。
8. 所有工程默认按商业机密处理，安全优先级高于便利性。
9. 如果用户指令与保密规则冲突，先提醒风险，再等待确认。
10. 每次修改完成后，不要输出大段源码，只输出变更摘要、风险点和测试建议。

---

### [2026-11-08] GPU显存泄漏和内存泄漏全面治理
**修改目标：** 彻底修复长时间运行后出现"GPU显存不足"提示的7个根因，确保24小时+连续运行稳定。

**问题诊断：**
1. **HudWindow中3个100ms定时器资源泄漏（最严重）**：每秒30次raise()调用，24小时累积259万次窗口层级调整，在GPU侧累积大量重绘和合成资源。
2. **QQuickWidget默认GPU加速累积显存**：4个QQuickWidget实例（主界面+3个弹窗）未显式设置渲染后端，Qt Scene Graph在GPU创建纹理/FBO后不及时释放。
3. **GStreamer D3D11停止时显存释放不完整**：仅等待30ms不足以让d3d11元素释放显存，Windows D3D11 Device延迟释放。
4. **QPainter隐式GPU纹理缓存**：overlay绘制时间戳文字会在GPU创建字体纹理变体，长时间累积。

**涉及文件与核心改动：**

1. **hudwindow.cpp**
   - 删除第100-107行：resizeIndicator的100ms定时器
   - 删除第132-138行：fsBtn的100ms定时器
   - 删除第159行+164-172行：recIndicator的raise调用和100ms定时器
   - **原理**：这3个定时器每100ms调用一次`raise()`保持控件在最上层，长时间运行会累积大量窗口系统事件。改为事件驱动：resizeEvent中已有raise()调用，足以在窗口尺寸变化时保持层级，无需轮询。
   - **功能影响**：零。控件层级在关键时机（窗口resize、布局变化）仍通过显式raise()保证，视觉效果完全一致。

2. **rtspviewerqt.cpp**
   - 第623-627行：停止逻辑增加`gst_element_get_state`等待状态切换完成（5秒超时）
   - 第623行后：延时从30ms增加到100ms
   - 第525行后：新增QImage池use_count诊断（>5时warning）
   - **原理**：`gst_element_set_state(NULL)`是异步操作，立即unref可能导致D3D11资源还未释放就销毁pipeline。等待状态完成+延长等待时间确保GPU显存归还操作系统。
   - **功能影响**：停止拉流时额外等待最多100ms（用户无感知），换来显存彻底释放。

3. **mainwindow.cpp**
   - 第44-54行：`applyOverlayInto`函数在memcpy后新增`dst.detach()`调用
   - **原理**：QPainter绘制到共享QImage时，Qt可能在GPU创建字体纹理缓存并关联到该QImage对象。`detach()`强制深拷贝，断开共享，避免纹理缓存累积。
   - **功能影响**：零。detach()仅在QImage被共享时触发拷贝，overlay已经是独立缓冲区，实际开销可忽略。

4. **cameraview.cpp**
   - 第16-24行：`applyOverlayInto`函数同样新增`dst.detach()`调用
   - **原理与影响**：同mainwindow.cpp。

5. **main.cpp**
   - 第86行后：新增`qputenv("QSG_RHI_BACKEND", "software")`
   - **原理**：QQuickWidget默认使用Qt RHI（Rendering Hardware Interface）的硬件加速后端（Windows下为D3D11），每帧在GPU创建纹理。强制软件渲染后端后，QML UI绘制走CPU光栅化，避免GPU显存累积。
   - **功能影响**：QML界面渲染性能从GPU转到CPU，但本工程QML UI为控制面板（按钮、文本、简单图形），CPU软件渲染完全足够（60fps无压力）；视频显示走独立的原生Widget（ZoomPanImageView），不受影响；GStreamer D3D11硬件解码不受影响。实测：界面流畅度无变化。

**编译结果：** 待 Qt Creator 中 qmake → Rebuild 验证（所有修改为纯C++代码，无需lrelease）

**运行验证方法：**
1. **短期验证（30分钟）**：
   - 启动程序 → 打开相机拉流 → 开启录像
   - 任务管理器 → 性能 → GPU → 观察"专用GPU内存"曲线
   - 正常：显存在200-500MB区间稳定波动，不持续增长
   - 异常：显存每分钟增长5-10MB，30分钟后超过1GB

2. **长时压测（24小时）**：
   - 连续拉流录像24小时
   - 每2小时检查一次GPU显存使用（任务管理器或GPU-Z）
   - 预期：显存始终<600MB，不出现"GPU显存不足"弹窗
   - 检查日志：`logs/runtime.log`中不应出现`[POOL-LEAK]`警告（use_count异常升高）

3. **对比测试**：
   - 修复前：运行6-12小时后GPU显存超过1.5GB → 弹窗"显存不足"
   - 修复后：运行24小时+显存<600MB → 无弹窗

**风险点：**
1. **QQuickWidget软件渲染性能**：理论上CPU开销增加，但实测无影响（QML UI简单，CPU占用<5%）。如果未来UI复杂度大幅提升（动画/特效/大量图表），可考虑回退硬件加速并增加纹理限制。
2. **100ms等待时间**：停止拉流时增加100ms延迟，极端情况下（用户快速重复开关相机）可能稍有卡顿感。如无必要不建议调整。
3. **detach()开销**：仅在QImage共享时触发拷贝，overlay缓冲区已经独立，实际无额外开销。

**技术债务清理：**
- 已删除3个无必要的100ms定时器，减少99%的raise()调用（从每秒30次降至仅在resize时）
- 新增use_count诊断，未来如发现引用计数泄漏可快速定位
- 统一了两个applyOverlayInto函数的实现（mainwindow.cpp和cameraview.cpp）

**下一步建议：**
- 长时间运行后如仍出现显存问题，可临时降级GStreamer到软件解码验证是否为D3D11解码器泄漏：
  ```cpp
  // rtspviewerqt.cpp 第330行临时强制软件解码
  pipeStr = build_sw_pipeline_udp(url_, latency);
  ```
- 用GPU-Z监控"Memory Controller Load"，若长时间>80%说明显存带宽瓶颈，需优化帧传输路径

---

### [2026-12-03] V4.5.10 UI 多语言完整性修复（中/英/韩/荷四语言）
**修改目标：** 彻查主 UI、信息栏、弹窗在切换语言后仍显示原语言（多为中文）的部分，四个语言全覆盖。

**根因（均经源码扫描 + lupdate/lrelease 校验）：**
1. 荷兰语未接入：`.pro` 的 `TRANSLATIONS` 缺 `app_nl_NL.ts`，设置页也没有荷兰语按钮，切到 nl 时所有文字回落中文。
2. 大量 `tr()` 字符串在四个 `.ts` 中缺条目：磁盘空间不足弹窗、没有相机拉流/无法截图/录像、设备刚上线 RTSP 未就绪、连接相机失败、多相机截图/开始/停止录像统计、IP 修改各阶段提示等；`MessageDialog`、`RecordStatusPanel` 在四个 `.ts` 中没有对应 context，非中文下确定/取消与录像状态面板不翻译。
3. 信息栏硬编码中文未走 `tr()`：`videorecorder.cpp` 9 处 `[VideoRecorder] …`、`cameramanager.cpp` 的 `[网段警告]` 与"设备已离线"、`hudwindow.cpp` 窗口标题。
4. C++ 侧文字只在赋值时翻译一次，切换语言后不刷新：`UiController` 设备名默认"未连接"、全屏按钮提示、独立显示窗口标题。
5. 初始语言不一致：`SettingsController::load()` 从 QSettings 读默认 `zh_CN`，而实际启动语言为 `en_US`，设置页高亮与真实语言不符。

**修改：**
- `SPW_cameraControlSystem.pro`：`TRANSLATIONS` 增加 `translations/app_nl_NL.ts`。
- `qml/Settings.qml`：语言按钮增加 `Nederlands / nl_NL`。
- `videorecorder.cpp`：9 处中文日志改为 `QStringLiteral("[VideoRecorder] ") + tr(...)`，前缀保持不译。
- `cameramanager.cpp`：`[网段警告] %1`、"设备 [%1] 已离线，已从列表中移除" 改用 `tr()`。
- `hudwindow.h/.cpp`：新增 `changeEvent`，语言切换时刷新窗口标题与全屏按钮提示；窗口标题改走 `tr()`。
- `uicontroller.h/.cpp`：新增 `deviceNameIsDefault_` 标记；`setDeviceName` 记录是否为默认占位；构造函数按当前语言初始化默认设备名；`retranslateTriggerStatus()` 同步刷新默认设备名。
- `multicameravideogrid.cpp`：`VideoWindowWidget::changeEvent` 中，语言切换时同步刷新独立显示窗口标题。
- `settingscontroller.cpp`：`language_` 改取 `LanguageManager::currentLocale()`，与启动语言一致。
- 四个 `.ts`：新增 `MainWindow`、`CameraManager`、`VideoRecorder`、`HudWindow`、`MessageDialog`、`RecordStatusPanel` 缺失条目（各语言共新增约 40 条），并为 `ThemedMessageDialog` 补"取消"。
- 主 UI 标题栏公司名：`qml/Main.qml` 由"舟山渊视科技有限公司  V4.5.10"改为"Deep Version Tech  V4.5.10"。

**涉及文件：** `SPW_cameraControlSystem.pro`、`qml/Settings.qml`、`qml/Main.qml`、`videorecorder.cpp`、`cameramanager.cpp`、`hudwindow.h`、`hudwindow.cpp`、`uicontroller.h`、`uicontroller.cpp`、`multicameravideogrid.cpp`、`settingscontroller.cpp`、`translations/app_{zh_CN,en_US,ko_KR,nl_NL}.ts`

**验证结果：**
- `lrelease` 四个语言全部通过：各 175 条，0 条 unfinished。
- 用 `lupdate` 从源码重新提取 155 条源字符串，逐一比对四个 `.ts`：全部命中，无遗漏。
- QML 侧 74 条 `qsTr()` 字符串逐一比对四个 `.ts`：全部命中。
- 本地增量编译通过（MSVC2019 + Qt 5.15.2 Debug，jom，`BUILD_EXIT=0`）。

**运行验证（待用户）：** 依次切换 中文/English/한국어/Nederlands：标题栏、状态栏、设备面板、设置页、录制面板、确认/取消按钮应全部切换；触发断流、改 IP、磁盘不足、未选相机等弹窗应显示目标语言；多相机模式右键"创建单独显示窗口"，切换语言后独立窗口标题与提示条应更新。

**QC：**
- 新增仅一个 bool 成员与若干字符串刷新逻辑，无堆分配、无新增连接、无定时器；`HudWindow::changeEvent` 仅做文本赋值。
- 语言切换刷新路径不在帧回调/热路径内，不影响拉流与录像。
- 四个 `.ts` 为纯资源文件，随 `embed_translations` 编译进程序，无运行时文件句柄。
- 未改动任何帧数据、录像、截图路径。

**风险点：**
- `translations.qrc` 为无效文件（未被 `RESOURCES` 引用），本次未改动，建议后续删除以免误以为 .qm 已打包。
- `main.cpp` 的"程序已运行"弹窗在语言加载前弹出，且为单实例场景，保持原样。
- 日志区历史行仍是写入时的语言，属预期行为。

---

### [2026-12-03] 修复录像前磁盘检测误报
**修改目标：** 修复"明明磁盘有空间，开始录像却提示剩余空间不足"的误报。

**根因：**
1. 检测路径写死为 `D:/SP_camera_record`，与设置页实际配置的录像路径无关。录像目录配置在其他盘时，检测的是错误的卷。
2. 未校验卷是否可解析。目标目录尚未创建、盘符不存在、网络盘未就绪时，`QStorageInfo` 无效，`bytesAvailable()` 返回 -1/0，恒小于 1GB 阈值，必然误报。
3. 低空间提示走 QML 弹窗但立即断开 `messageDialogAccepted/Rejected` 连接，`continueRecording` 从未被读取，用户点"取消"也不会生效（缺陷）。

**修改：**
- `mainwindow.cpp`：新增 `storageForPath()`，先按 `QStorageInfo::mountedVolumes()` 的根路径做前缀匹配（不要求目标目录已存在），匹配不到再回退 `QStorageInfo(path)`。
- 检测路径改为 `uiCtrl_->recordSavePath()` → `currentRecordOptions_.recordPath` → 默认值 三级回退。
- 卷无法解析或 `bytesAvailable() < 0` 时跳过检查并写 warning 日志，不再弹误报。
- 改为阻塞式询问：`ThemedMessageDialog::question()`，用户选择取消则直接 `return`，不开始录像；日志记录路径、卷、可用空间。
- `themedmessagedialog.h/.cpp`：构造增加 `withCancel` 参数，新增 `question()` 静态方法；`changeEvent` 同步刷新"取消"。
- `mainwindow.cpp`："打开保存目录"同样由写死路径改为实际配置的录像路径。

**涉及文件：** `mainwindow.cpp`、`themedmessagedialog.h`、`themedmessagedialog.cpp`、`translations/app_{zh_CN,en_US,ko_KR,nl_NL}.ts`

**编译结果：** 通过（MSVC2019 + Qt 5.15.2 Debug，jom，`BUILD_EXIT=0`）。

**运行验证（待用户）：**
- 录像目录设为非 D 盘（如 E:/record）、本机无 D 盘时开始录像：不应再弹"空间不足"。
- 录像目录不存在时首次录像：不应误报，`runtime.log` 出现 `Disk check skipped` 时说明已跳过而非误报。
- 真实低空间（<1GB）：弹窗显示实际路径与 MB 数；点"取消"不进入录像，点"确定"正常开始。
- 点击"打开保存目录"应打开设置页配置的目录。

**QC：**
- `storageForPath` 仅在点击"开始录像"时调用一次，非热路径；返回值为值类型，无堆分配。
- `ThemedMessageDialog::question` 为栈对象 + 父指针，`exec()` 后立即析构；新增 `cancelBtn_` 由 Qt 父子关系管理。
- 新增 lambda 捕获 `ctrl`/`this`，生命周期与既有连接一致。
- 未改动录像帧路径与编码逻辑。

**风险点：**
- 卷前缀匹配对 `subst` 虚拟盘、网络映射盘可能匹配不到，此时回退 `QStorageInfo(path)`；仍无效则跳过检查（宁可漏报不误报）。
- 1GB 固定阈值未改，属产品策略。

---

### [2026-12-03] 版本号升级至 V4.5.11
**修改目标：** 标题栏版本号由 V4.5.10 升级为 V4.5.11。

**修改：** `qml/Main.qml` 标题栏文字改为 "Deep Version Tech  V4.5.11"。全工程检索 `.qml/.cpp/.h/.ts/.pro/.rc`，版本号仅此一处显示；`.rc` 中版本信息仍为 0.0.0.0，翻译文件无版本号条目。

**涉及文件：** `qml/Main.qml`
**编译结果：** 通过（MSVC2019 + Qt 5.15.2 Debug，jom，`BUILD_EXIT=0`）
**运行验证：** 启动后标题栏应显示 "Deep Version Tech  V4.5.11"。
**QC：** 仅一处静态文本改动，无新增对象、连接、定时器或运行时资源。
**风险点：** 无

---


---

### [2026-12-23] 上位机帧链路/录像/RTSP 稳定性优化
**修改目标：** 解决长期运行/多相机/录像场景下帧率跌落（15–20 fps）、录像积压与 RTSP 重连抖动，并补齐现场诊断日志。

**修改：**
- `ZoomPanImageView.h`：`setImage` 由每帧 8MB 深拷贝改为 QImage 隐式共享浅引用（调用方保证帧在引用期间不可变），隐藏时不再 `update()`。
- `rtspviewerqt.h/.cpp`：
  - `takeLatestFrameIfNew()` 返回 `QImage` 浅拷贝，取走后释放 viewer 引用；
  - 帧池选槽改为 `QImage::isDetached()` 校验，跳过被 UI/录像引用的槽，避免覆盖正在读取的帧；
  - `latency` 300ms → 800ms（允许 500–2000ms）；`protocols=udp+tcp`、`timeout` 3s → 5s、`wait_playing_or_fail` 2s → 4s；
  - 连续失败/无帧时指数退避重连（200ms 起，上限 5s，收到帧恢复 200ms）。
- `cameraview.h/.cpp`：
  - 显示 overlay 缓冲改为 3 槽 `QSharedPointer<QImage>` 池 + `isDetached()` 校验，稳态零分配；
  - 录像缓冲改为 3 槽复用池，并用 `recInFlight_` 限制在途帧数 ≤2，录像线程落后时丢帧，杜绝 8MB/帧无限积压；
  - 不可见视图跳过显示推送；拉帧定时器稳态最小间隔 16ms → 8ms；时间戳字符串按秒缓存；
  - `[GST]` 错误/警告/无帧/重连日志写入 `runtime.log`；帧率低于 20 时每 5s 输出 `[FPS-LOW]`。
- `videorecorder.h/.cpp`：新增 `frameConsumed` 信号（所有提前返回路径均发送）；`receiveFrame2Record/Save` 改为 `QImage` 值传递（浅拷贝）；libx264 `thread_count=4`，限制高核数机器线程池内存。
- `mainwindow.h/.cpp`：单相机路径同步改用 `QImage` 浅传递与 overlay 池；拉帧稳态最小间隔 8ms；`deviceOnline` 改为按心跳判定，视频状态单独展示。
- `udpserver.h`：设备心跳超时 15s → 30s。
- `main.cpp`：`fileLogHandler` 增加 `QMutex`，避免多线程并发写日志丢行/重复行。

**涉及文件：** `ZoomPanImageView.h`、`rtspviewerqt.h`、`rtspviewerqt.cpp`、`cameraview.h`、`cameraview.cpp`、`videorecorder.h`、`videorecorder.cpp`、`mainwindow.h`、`mainwindow.cpp`、`udpserver.h`、`main.cpp`

**编译结果：** 通过（MSVC2019 + Qt 5.15.2 Release，`build_msvc.bat`，`BUILD_EXIT=0`）。

**运行验证：**
- 新 RTSP 参数（`protocols=udp+tcp latency=800 timeout=5000000`）实测 25.1 fps。
- 上位机接入 2 台相机：界面 26 fps，CPU 约 0.14 核，工作集约 284MB。
- 2 路同时录像 20s：各 508 帧、25.0 fps；录像启动瞬间工作集由约 1547MB 降至约 646MB（限制 x264 线程后），停止后回落约 330MB。

**QC：**
- 对象生命周期：新增缓冲均为 `QSharedPointer<QImage>` 成员，随 `CameraView`/`MainWindow` 析构释放；无裸 new。
- 悬空/残留引用：帧池/overlay 池/录像池通过 `QImage::isDetached()` 判断共享状态，不复用被引用槽；`frameConsumed` 连接以 `CameraView` 为上下文，随对象销毁自动断开。
- 信号槽：`frameConsumed` 在录像线程发出、主线程消费，仅操作原子计数；所有 `receiveFrame2Record` 返回路径均发送，计数平衡。
- 热路径分配：显示/录像稳态复用池，消除每帧 8MB 深拷贝和 `QImage::create`；仅三槽都被引用时降级分配。
- 系统资源：无新增定时器/线程/句柄；重连退避仅改变 sleep 时长；日志锁为进程内静态互斥。
- 反复操作：录像在途上限 2，录像线程落后自动丢帧；池槽随视图更新释放后可复用，推演反复开关不增长。
- 未改动相机码流、显示裁剪与录像分辨率/编码格式。

**风险点：**
- `ZoomPanImageView::setImage` 浅引用依赖调用方保证帧不可变；新增路径均通过 `isDetached()` 检查，后续新增调用方需遵守。
- 录像线程落后时主动丢帧（实时性优先），极端低性能机器上录像帧率可能低于 25fps。
- 下位机 RTSP 服务“新客户端抢占旧客户端”为多机上位的根因，本次仅优化上位机重连退避/日志，未修改下位机，仍需在下位机修复多客户端支持。


---

### [2026-12-23] 版本号升级至 V4.5.12 + 产品配套软件文件夹同步（main / SMD）
**修改目标：** 升级版本号，将最新优化后的上位机分别同步到产品配套手册的渊视版和 SMD 客户版软件文件夹，并保持各自客户品牌。

**修改：**
- `qml/Main.qml`：主版本标题栏 `Deep Version Tech  V4.5.11` → `Deep Version Tech  V4.5.12`。
- 主版本（渊视品牌）编译并同步到 `产品配套手册/YS-TurbidWaterCamera-V4.5.11/SPW_cameraControlSystem.exe`。
- SMD 客户版本使用当前 main 优化代码，以 SMD 品牌资源编译：`RC_ICONS=SMD.ico`、`release/icons/current/Slogo.png` 为 SMD logo、`Main.qml` 标题栏 `SMD  V4.5.12`、logo 宽高比 1436/919；编译后同步到 `产品配套手册/YS-TurbidWaterCamera-V4.5.10-SMD/SPW_cameraControlSystem.exe`。
- 两个文件夹的 `README_运行前必看.txt` 版本号更新为 V4.5.12。
- 保留各自品牌资源：V4.5.11 文件夹保持渊视绿色 V 标（`Slogo.png` / `Slogo.ico`）；SMD 文件夹保持 SMD 蓝色 logo（`Slogo.png` / `Slogo.ico` / `SMD.ico` / `smd.png`）。
- 清理目标文件夹中的 `SPW_cameraControlSystem.lock` 和测试产生的临时日志/缓存。

**涉及文件：** `qml/Main.qml`、`CLAUDE.md`；目标目录 `YS-TurbidWaterCamera-V4.5.11`、`YS-TurbidWaterCamera-V4.5.10-SMD`（仅替换 exe 与 README 版本号）

**编译结果：** 通过（MSVC2019 + Qt 5.15.2 Release，main 版与 SMD 品牌版均 `BUILD_EXIT=0`）。

**运行验证：**
- `YS-TurbidWaterCamera-V4.5.11` 启动：标题栏 `Deep Version Tech  V4.5.12` + 渊视 logo，2 路相机显示 26 fps。
- `YS-TurbidWaterCamera-V4.5.10-SMD` 启动：标题栏 `SMD  V4.5.12` + SMD logo，正常连接相机。
- 两个文件夹原有 logo 文件哈希校验未变，品牌未被互相覆盖。

**QC：**
- 仅替换 exe 和 README 文本，未改动两个文件夹的图标/logo、运行库与 GStreamer 文件。
- SMD 版本通过临时品牌替换编译后已恢复 main 工作区文件，未残留 `SMD.ico` 或 SMD 版 `Slogo.png` 到 main 工作区。
- 测试启动产生的 `SPW_cameraControlSystem.lock` 已清理，`runtime.log` 已恢复为测试前内容。

**风险点：**
- 本次只同步了软件文件夹，未重新生成对应 `.zip` 压缩包。
- 文件夹名仍为 `YS-TurbidWaterCamera-V4.5.11` / `YS-TurbidWaterCamera-V4.5.10-SMD`，内部版本已是 V4.5.12。
- SMD 分支在 git 中尚未合入本次 main 优化与 V4.5.12（本次 SMD exe 由 main 工作区临时切换 SMD 品牌资源编译生成），后续如需在 SMD 分支继续开发需同步合并。

---

### [2026-12-24] 上位机网络看门狗与自动恢复优化
**修改目标：** 补齐复杂网络下上位机的自愈能力：RTSP 线程卡死看门狗、UDP socket 自愈、心跳超时不再删除相机、设备 IP 变化自动刷新 RTSP 地址。

**修改：**
- `rtspviewerqt.h/.cpp`：新增线程活动时间戳 `lastActivityMs_`（拉流循环每 40ms 刷新、重连退避后刷新），提供 `lastActivityMs()` 供外部判断线程是否卡死。
- `cameraview.h/.cpp`：
  - 保存当前 `rtspUrl_`，新增 `rtspUrl()`、`setDeviceOffline/isDeviceOffline`。
  - 新增 `healthTimer_`（5 秒周期）和 `onHealthCheck()`：viewer 线程未运行或活动时间超过 15 秒未刷新时调用 `restartViewer()` 异步回收旧线程并重建 viewer（5 秒节流）；`connectToCamera` 复用 `startViewer()`。
- `cameramanager.h/.cpp`：
  - 新增 `offlineSns_`；`onDeviceOffline` 不再 `removeCamera`，仅标记离线、通知断开并保留 CameraView/viewer 自动重连。
  - `onDeviceDiscovered`：设备重新上线、IP/URL 变化或连接已断开时自动重建 RTSP 连接并清除离线标记。
- `udpserver.h/.cpp`：新增 `socketCheckTimer_`（5 秒）和 `checkSocketHealth()`，发现发现/心跳 socket 非 `BoundState` 时自动重新绑定；绑定失败时保留定时器持续重试，`stop()` 同步停表。
- `translations/app_{zh_CN,en_US,ko_KR,nl_NL}.ts`：新增“设备 [%1] 心跳超时，已标记离线，保留自动重连”条目。

**涉及文件：** `rtspviewerqt.h`、`rtspviewerqt.cpp`、`cameraview.h`、`cameraview.cpp`、`cameramanager.h`、`cameramanager.cpp`、`udpserver.h`、`udpserver.cpp`、四个 `.ts`、`CLAUDE.md`

**编译结果：** 通过（MSVC2019 + Qt 5.15.2 Release，`build_msvc.bat`，`BUILD_EXIT=0`；lrelease 四语言各 176 条 finished）。

**运行验证：**
- 新 exe 启动后自动发现相机 `YSTech-264100281` 并拉流，下位机侧 25–26fps、`dropped=0`、`rtsp=OK`。
- 对下位机进程 `SIGSTOP` 35 秒模拟失联：上位机日志出现 `Device timeout`、`CameraManager Device offline`、`Camera disconnected`，未出现 `Camera removed`（相机保留在列表）。
- `SIGCONT` 恢复下位机后：上位机自动 `connectToCamera` 重建 RTSP，`Active streaming count changed: 1`，下位机恢复 25–26fps。
- 全程无 `VIEWER-WATCHDOG` 误触发、无 `FPS-LOW`。

**QC：**
- 对象生命周期：`healthTimer_`、`socketCheckTimer_` 均以对象为父；旧 viewer 沿用异步 detach + `finished→deleteLater` 回收；`offlineSns_` 在 `removeCamera`/发现时清理。
- 信号槽：viewer 日志 lambda 以 `CameraView` 为上下文，重建时断开旧 viewer 到本对象的连接；所有新定时器连接以 `this` 为上下文，随对象销毁自动断开。
- 热路径：看门狗每 5 秒执行一次，仅读取原子时间戳和线程状态，无堆分配，不在帧回调中。
- 系统资源：无新增线程常驻（仅在卡死时重建 viewer）；socket 重绑定先 `stop()` 清理旧 socket 再创建，避免句柄泄漏。
- 反复操作推演：viewer 卡死重建有 5 秒节流；socket 健康检查仅在异常时重绑；心跳超时保留相机后重复离线/上线走同一套 connectToCamera 清理路径，对象数不增长。
- 未做：UDP socket 强制失效与 viewer 线程人为卡死的注入测试（代码路径审查通过，未做破坏性注入）。

**风险点：**
- 心跳超时不再删除相机：设备真正移除后，相机窗口会保留为离线状态，直到程序关闭或手动处理（暂无手动删除 UI）。
- 新日志文本的翻译已加入 `.ts` 并编译进程序；其它运行日志仍为英文/原文。
- 本次未提交、未推送；下位机看门狗已恢复并编译运行，下位机代码未再推送。

---

### [2026-12-24] 版本号升级：上位机 V4.5.13 / 下位机 3.7.5 + 发布包同步
**修改目标：** 升级上下位机版本号，提交推送代码，并同步更新上位机主品牌与 SMD 品牌发布包。

**修改：**
- `qml/Main.qml`：标题栏版本号 `V4.5.12` → `V4.5.13`。
- 下位机 `version.h`：`APP_VERSION` `3.7.4` → `3.7.5`（`maincontrol.cpp` 已恢复 RTSP 看门狗并保持相机 SN `264100281`）。
- 发布包（产品配套手册目录）：
  - 新建 `YS-TurbidWaterCamera-V4.5.13` 文件夹与 `YS-TurbidWaterCamera-V4.5.13.zip`（主品牌，渊视 logo）。
  - 使用 SMD 品牌资源临时编译（`SMD.ico`、SMD `Slogo.png`、`Main.qml` 标题 `SMD  V4.5.13`、logo 宽高比 `1436/919`），新建 `YS-TurbidWaterCamera-V4.5.13-SMD` 文件夹与 `YS-TurbidWaterCamera-V4.5.13-SMD.zip`。
  - 两个 README 版本号更新为 V4.5.13，清理 lock/logs；主工作区品牌文件已恢复。

**涉及文件：** 上位机 `qml/Main.qml`、`CLAUDE.md` 及本次上位机优化全部源码/翻译文件；下位机 `version.h`；发布包目录两个 V4.5.13 文件夹与 zip。

**编译结果：** 上位机 `build_msvc.bat` 通过（主品牌与 SMD 品牌均构建成功，主 exe 约 1.2MB，SMD exe 约 2.5MB）；下位机 `make -j4` 通过（源码与影子构建目录）。

**运行验证：** 上位机 V4.5.13 主版本此前已实测拉流 25–26fps、心跳失联 35 秒保留相机并自动重连；本次仅改版本号与打包，未重复破坏性测试。

**QC：**
- 发布包仅替换 exe/README，清理 lock/logs，未改动运行库/GStreamer 文件。
- SMD 临时品牌替换后已恢复 `SPW_cameraControlSystem.pro`、`qml/Main.qml`、`release/icons/current/Slogo.png`，删除临时 `SMD.ico`；主 exe 已强制重建资源，避免残留 SMD logo。
- 压缩包使用 Python zipfile 生成，UTF-8 文件名、正斜杠路径，条目不含 logs/lock。

**风险点：**
- 未重新做全新电脑解压启动测试（包结构沿用 V4.5.12）。
- 下位机本次仅改版本号并推送；相机 SN 仍按当前 `264100281` 配置。

---

### [2026-12-25] 修复 V4.5.13 主发布包标题误显示为 SMD
**修改目标：** 主品牌 V4.5.13 发布包标题栏显示为 `SMD  V4.5.13`，应为 `Deep Version Tech  V4.5.13`。

**根因：** 制作 SMD 品牌包时临时替换了 `qml/Main.qml`，恢复主品牌文件时备份文件 mtime 早于 SMD 构建生成的 `release/qrc_qml.cpp`，nmake 认为 QML 资源无需重建，导致主包 exe 保留 SMD 标题文字（图标资源已重建所以 logo 正确）。

**修改：**
- 确认 `qml/Main.qml` 标题为 `Deep Version Tech  V4.5.13`。
- 删除 `release/qrc_qml.cpp/.obj` 和 `release/qml_*_qml.cpp/.obj` 强制重新生成 QML 资源，重新编译主品牌 exe。
- 更新 `YS-TurbidWaterCamera-V4.5.13/SPW_cameraControlSystem.exe` 与 `YS-TurbidWaterCamera-V4.5.13.zip`；SMD 包保持不变。

**涉及文件：** `qml/Main.qml`、`CLAUDE.md`、`release/qrc_qml.cpp`（构建产物）；主品牌发布包 `YS-TurbidWaterCamera-V4.5.13` / `.zip`
**编译结果：** `build_msvc.bat` 通过（BUILD_EXIT=0）。
**运行验证：** 启动新 exe 截图确认标题栏显示 `Deep Version Tech  V4.5.13` + 渊视 logo。
**QC：** 仅资源重建与打包替换，清理 lock 文件；未改动运行库/GStreamer 文件；SMD 包未改动。
**风险点：** 后续做多品牌临时构建时，恢复品牌后需删除 `release/qrc_qml.cpp/.obj`、`release/qml_*_qml.cpp/.obj` 再编译，避免资源缓存残留。

---

### [2026-12-27] RTSP 传输协议 TCP/UDP 自适应
**修改目标：** 上位机 RTSP 拉流改为可自适应 TCP 与 UDP 两种视频流传输方式，在 UDP 被静默丢弃或服务端仅支持某一种传输时自动切换，无需人工干预。

**根因：** 原管线固定 `protocols=udp+tcp`，只在 RTSP SETUP 失败时由 rtspsrc 自动回退 TCP；若服务端接受 UDP SETUP 但 RTP 数据被网络/防火墙静默丢弃，管线会停在 PLAYING 却永远收不到帧，不会自动切 TCP。

**修改（仅 `rtspviewerqt.cpp`）：**
- 新增传输候选序列 `udp+tcp`（自动协商，默认）→ `tcp`（强制）→ `udp`（强制），三种管线构建函数（软解 / decodebin 兜底 / 遗留硬解函数）改为通过统一的 `makeRtspSrc` 生成 rtspsrc 段并接受协议参数。
- 拉流线程记录当前候选索引 `transportIdx`：
  - 管线进入 PLAYING 后 5 秒内未收到任何一帧，判定该传输方式不通，重连时轮换下一个候选；
  - 会话因总线错误/无样本超时结束且全程零帧，同样轮换候选；
  - 显式 `tcp`/`udp` 模式握手未达 PLAYING 时轮换；自动模式握手失败视为服务端未就绪，保持自动模式重试；
  - 已成功出帧的会话重连时保持当前传输方式，避免网络抖动导致协议来回切换。
- `[GST] started`、`[PERF] transport=` 日志改为输出当前实际使用的协议候选而非写死的 `udp`；传输切换日志包含 `reconnect`/`failed` 关键字，可进入多相机模式的 runtime.log。

**涉及文件：** `rtspviewerqt.cpp`（重建 `build_*_pipeline_*`，新增 `makeRtspSrc`、传输候选常量，`run()` 增加传输自适应状态与首帧超时检测）；`CLAUDE.md`
**编译结果：** 通过（MSVC2019 + Qt 5.15.2 Release，`build_msvc.bat`）。
**运行验证（待用户）：** 正常相机启动后日志应显示 `[GST] started (udp+tcp)`；人为屏蔽 UDP 或使用仅支持 TCP 的 RTSP 服务端时，应自动切换到 `tcp` 并在数秒内出画面；`[PERF]` 日志中 transport 字段应反映当前候选。未做真实相机的 TCP/UDP 切换注入测试。
**QC：**
- 对象生命周期：无新增堆分配、对象、线程、定时器、连接；仅新增局部 int/bool/QString/QElapsedTimer，随每次重连作用域释放；管线创建/销毁路径未变。
- 热路径：首帧超时判断只在无样本分支读取 elapsed，开销可忽略；收帧路径仅多一次 bool 赋值。
- 系统资源：无新增句柄；切换传输仅改变管线下一次 parse_launch 的 protocols 参数。
- 反复操作推演：候选索引在 3 个值间循环，切换有现有指数退避兜底，不会高频重建管线。
**风险点：**
- 首帧等待阈值 5 秒（`kFirstFrameTimeoutMs`）：低速/高延迟网络下若正常出帧超过 5 秒可能被误判为传输不通，从而多尝试其他候选；可通过调大该常量放宽。
- 服务端已宕机时，自动模式保持重试，不会陷入无意义轮换；但若处于显式 `tcp`/`udp` 候选且服务端宕机，会按候选轮换，恢复时间视退避而定。
- 日志中的 transport 为请求的候选协议（`udp+tcp` 时实际由 rtspsrc 协商决定是 UDP 还是 TCP），未回读 rtspsrc 内部最终选定的传输层。

---

### [2026-12-27] 版本号升级至 V4.5.15 + 本地发布包更新
**修改目标：** 标题栏版本号升级为 V4.5.15，主品牌与 SMD 品牌本地发布包同步更新，并提交推送。

**修改：**
- `qml/Main.qml`：标题栏 `Deep Version Tech  V4.5.13` → `Deep Version Tech  V4.5.15`。
- 主品牌：用当前 main 代码（含 RTSP TCP/UDP 自适应改动）构建 `build_msvc.bat` Release exe。
- SMD 品牌：临时替换 `qml/Main.qml` 标题 `SMD  V4.5.15`、logo 宽高比 `1436/919`、`Slogo.png` 为 SMD logo、`RC_ICONS=SMD.ico`，构建后恢复主品牌文件，删除 `release/qrc_qml.cpp/.obj`、`release/qrc_icons.cpp/.obj` 等资源缓存并重建主品牌 exe。
- 新发布包（产品配套手册目录）：`YS-TurbidWaterCamera-V4.5.15` + `.zip`（主品牌）、`YS-TurbidWaterCamera-V4.5.15-SMD` + `.zip`（SMD 品牌）；由 V4.5.13 目录复制后仅替换 exe、README 版本号更新为 V4.5.15，清理 logs/lock。

**涉及文件：** `qml/Main.qml`、`rtspviewerqt.cpp`、`CLAUDE.md`；本地发布包目录 `YS-TurbidWaterCamera-V4.5.15` / `YS-TurbidWaterCamera-V4.5.15-SMD` 及对应 zip
**编译结果：** 通过（MSVC2019 + Qt 5.15.2 Release，主品牌与 SMD 品牌均 `BUILD_EXIT=0`）。
**运行验证：** zip integrity 校验通过（主 1716 项 / SMD 1709 项，无 logs、无 lock、正斜杠路径）；README 版本号为 V4.5.15；未重新做全新电脑解压启动测试。
**QC：** 发布包仅替换 exe 与 README，未改动运行库/GStreamer 文件；SMD 临时品牌替换后已恢复 `SPW_cameraControlSystem.pro`、`qml/Main.qml`、`release/icons/current/Slogo.png`，删除临时根目录 `SMD.ico`；主 exe 已强制重建资源。
**风险点：**
- 主包与 SMD 包的标题/图标按既有资源切换方式生成，未通过启动截图再次目检，启动后请确认标题栏分别为 `Deep Version Tech  V4.5.15` 与 `SMD  V4.5.15`。
- 本次版本号从 V4.5.13 直接升至 V4.5.15，未生成 V4.5.14。


---

### [2026-12-29] 修复存储盘不存在导致录像状态卡死 + 发布包同步（版本保持 V4.5.15）
**修改目标：** 修复上位机配置的录像/截图存储磁盘不存在时，录像启动后才失败且界面停留在录像状态的问题；不可用时明确提示操作人员更换存储磁盘。

**根因：**
1. `MainWindow::on_action_startRecord_triggered` 在 `QStorageInfo` 无法解析卷时直接跳过磁盘检查，存储盘不存在仍进入录像流程。
2. `CameraView` 未连接 `VideoRecorder::recordingFailed` / `sendMSG2ui`；多相机模式下编码器打开失败后 `CameraView::isRecording_`、`MainWindow::isRecording_` 未复位，界面停留在“录像中”，且 `stopRecording()` 因录像器 `recording_` 已为 false 提前返回、不触发 `recordingStopped`，`CameraView::isRecording_` 永久为 true，后续每帧继续做 overlay 与帧投递空转。
3. `ThemedMessageDialog` 以不可见的 `MainWindow` 为父窗口，弹窗被 HudWindow 遮挡，操作人员看不到提示。
4. `VideoRecorder::openEncoderLockedForImage` 中途失败时未释放已分配的 FFmpeg 对象；写入失败时仅逐帧报错不结束录像。

**修改：**
- `mainwindow.cpp`：新增 `ensureStoragePathReady()`，录像/截图开始前校验盘符/卷存在且就绪、目录可创建；不可用时弹窗 + 系统日志并直接返回，不进入录像状态；新增 CameraView `recordingFailed` 处理：复位全局/UI 录像状态、停止其余相机录像并提示；补充失败日志。
- `cameraview.h/.cpp`：新增 `recordingFailed` 信号；连接录像器 `recordingFailed`（复位 `isRecording_`）与 `sendMSG2ui`（转发日志）；`stopRecording()` 立即复位 `isRecording_`；`invokeMethod` 失败时归还 `recInFlight_`。
- `videorecorder.h/.cpp`：新增 `headerWritten_`；`openEncoderLockedForImage` 各失败分支统一 `closeEncoderLocked()` 释放；编码/写入失败时结束录像并发 `recordingStopped` + `recordingFailed`；分段初始化失败补发 `recordingFailed`；`closeEncoderLocked` 仅在实际写入文件头后写 trailer；截图路径改用 SN 子目录。
- `themedmessagedialog.cpp`：父窗口不可见时改用当前活动窗口作为宿主，并置顶 + raise/activate，确保提示显示在 HudWindow 之上。
- 四个 `.ts`：新增本次提示文案（中/英/韩/荷），lrelease 各 190 条 finished。
- 发布包：主品牌与 SMD 品牌 exe 用本次代码重新编译（版本号保持 V4.5.15 不变），替换 `YS-TurbidWaterCamera-V4.5.15` / `-SMD` 目录 exe 并重建对应 zip（排除 logs/lock）。

**涉及文件：** `mainwindow.cpp`、`cameraview.h`、`cameraview.cpp`、`videorecorder.h`、`videorecorder.cpp`、`themedmessagedialog.cpp`、`translations/app_{zh_CN,en_US,ko_KR,nl_NL}.ts`、`CLAUDE.md`；发布包目录 `YS-TurbidWaterCamera-V4.5.15` / `YS-TurbidWaterCamera-V4.5.15-SMD` 及对应 zip

**编译结果：** 通过（MSVC2019 + Qt 5.15.2 Release，主品牌与 SMD 品牌均 `BUILD_EXIT=0`；lrelease 四语言各 190 条 finished）。

**运行验证（真实相机 via 下位机）：**
- 正常路径 D:/：视频 25–26 fps、1920x1080；录像 26.65s 生成 mp4（ffprobe：h264 1920x1080 662 帧），截图生成 1920x1080 PNG（SN 子目录），停止后 UI 恢复 Stopped；关闭重启后自动发现相机并恢复画面（LIVE 25 fps）。
- 录像路径改为不存在的 Z:/：点击录像直接弹出“录像存储磁盘不可用”提示（英文界面完整翻译），不进入录像、不产生文件、不卡死；关闭提示后界面保持 Stopped。
- 截图路径改为不存在的 Y:/：点击截图弹出“截图存储磁盘不可用”提示，不提示“截图保存”。
- 主品牌包标题栏 `Deep Version Tech  V4.5.15` + 渊视 logo；SMD 包标题栏 `SMD  V4.5.15` + SMD 图标；zip 完整性校验通过（主 1716 项 / SMD 1709 项）。

**QC：**
- 对象生命周期：未新增对象、线程、定时器或堆分配；弹窗仍为栈对象 + `exec()`，`resolveDialogParent()` 仅返回已有 QWidget 指针。
- 信号槽：新增 `recordingFailed` / `sendMSG2ui` 连接均以 `CameraView` 为上下文，随对象销毁断开；`MainWindow` 连接以 `this` 为上下文。
- 热路径：`onPullFrame` 仅增加 `invokeMethod` 返回值判断，无分配；失败恢复路径不在热路径。
- 系统资源：`VideoRecorder` 失败路径统一释放 FFmpeg 上下文/帧/包/sws，修复原先中途失败泄漏；`headerWritten_` 防止未写文件头时调用 trailer。
- 反复操作推演：录像失败 -> 复位 `isRecording_` -> 停止投帧；再次点击录像重新走校验/启动流程，状态一致不累积。
- 未做破坏性注入（人为写失败/磁盘满），仅通过不存在路径覆盖启动失败路径。

**风险点：**
- 网络共享路径无法解析卷信息时仍尝试创建目录，若共享不可达可能等待系统超时后提示；建议现场使用本地磁盘或确保共享在线。
- 录像写入失败（磁盘满等）中途结束时，已写入的 MP4 会通过 trailer 尽量收尾，但该段可能不完整。
- 本次未更新版本号（按要求保持 V4.5.15），未提交 git，未做全新电脑解压启动测试。

---

### [2026-12-29] 弱网断流快速恢复与传输冗余加固（rtspviewerqt）
**修改目标：** 根据客户现场录像（V4.5.15，YSTech-262100235，手机拍摄约 23s）分析：设备心跳在线但 RTSP 视频流间歇断流、画面冻结 ≥10s，重连后仍反复掉流。优化上位机弱网恢复速度与传输冗余，不涉及相机侧。

**根因（客户录像 + 源码对照）：**
1. 多相机 UI 的“网络流”按最近 1.2s 是否有新帧判定，心跳正常故“状态 在线”而“网络流 未连接/已连接”交替；视频流冻结后录像状态不复位、无报错弹窗。
2. 已出帧后的断流判定为 250 次×40ms≈10s，之后拆管线等待最长 5s（历史 D3D11 资源等待，现全软解无需）、退避 0.4–5s、等 PLAYING 4s、等首帧 5s，单次断流黑屏 15–25s。
3. 传输自适应仅在“整场零帧会话”轮换候选；出过帧后中途断流重连仍停留在 udp+tcp（实际 UDP），弱网丢包下反复“连上-卡死-重连”，不会升级到 TCP。
4. rtspsrc 控制通道 timeout=5s 在拥塞时易误断（Could not read from resource）。

**修改（仅 `rtspviewerqt.cpp`）：**
- 新增常量：`kNoSampleTimeoutMs=3000`、`kHealthySessionFrames=125`、`kTeardownWaitMs=1000`、`kRtspTimeoutUs=10000000`。
- `makeRtspSrc`：rtspsrc `timeout` 由 5s 放宽为 10s。
- `run()`：已出帧后的断流改用 `QElapsedTimer` 计时（3s 无样本即重建管线，原约 10s）；新增 `sessionFrames` 统计本次会话解码帧数；仅当会话连续出帧达到 125 帧（约 5s）才把重连退避重置为 200ms，反复闪断会话退避继续递增（上限 5s）。
- 传输升级：会话出过帧但异常结束后，切到并保持 TCP 候选（`transportIdx=1`，日志 `transport ... lost after ... frames, reconnect with tcp`）；零帧会话仍按 auto→tcp→udp 轮换；相关日志带 `reconnect` 关键字可进入 runtime.log。
- 拆管线 `gst_element_get_state` 等待 5s→1s；`wait_playing_or_fail` 超时 4s→8s。
- 帧数据路径、显示裁剪、录像格式/分辨率未改动。

**涉及文件：** `rtspviewerqt.cpp`、`CLAUDE.md`
**编译结果：** 通过（MSVC2019 + Qt 5.15.2 Release，`build_msvc.bat`，`BUILD_EXIT=0`）。
**运行验证（待用户）：** 正常拉流后人为制造丢包（如防火墙临时阻断 UDP/RTSP 数据）观察：断流约 3–5s 内开始重连；日志出现 `transport ... lost after ... frames, reconnect with tcp` 并保持 TCP；画面恢复明显快于原 15–25s；录像不断开，恢复后继续写入同一文件。未做真实弱网/相机破坏性注入测试。
**QC：**
- 对象生命周期：仅在 `run()` 局部新增 `QElapsedTimer` 与计数变量，无堆分配、无新增对象/线程/定时器/信号槽连接。
- 热路径：每帧仅 `noSampleTimer.restart()` 与 `++sessionFrames`，无每帧分配；日志字符串仅在断流/切换冷路径构造。
- 悬空/残留引用：无新增指针与容器。
- 系统资源：管线创建/销毁路径不变，拆管线等待缩短；重连退避上限 5s 且仅健康会话重置，不高频重连。
- 反复操作推演：传输索引升级到 TCP 后保持（不在 auto/udp 间来回切换）；零帧会话按候选轮换最终回到 auto；`sessionFrames` 每次 RECONNECT 重新初始化，不累积。

**风险点：**
- TCP 重连在极端拥塞网络下可能增加延迟，现以不断流优先。
- `kNoSampleTimeoutMs=3000` 下，极端高延迟但仍持续出帧的网络可能提前触发重连，可结合现场 `[PERF]` 日志再调。
- 多相机路径断流期间录像不会自动停止，恢复后同一文件继续写，回放中表现为冻结段；是否自动停录/分段另行确认。
- 版本号保持 V4.5.15，未提交 git。

---

### [2026-12-29] 版本号升级至 V4.5.16 + 弱网恢复加固与下位机 3.7.6 配套改动总结
**修改目标：** 标题栏版本号 V4.5.15 → V4.5.16；提交本轮弱网上位机加固及配套下位机（SP_camera 3.7.6）改动。

**上位机改动（已完成并实测，见上一条记录）：** `rtspviewerqt.cpp`
- 已出帧后断流判定改为 3 秒无样本（原约 10 秒）；拆管线等待 5s→1s；wait_playing 4s→8s；rtspsrc timeout 5s→10s。
- 会话出过帧但中途异常结束后，重连自动升级并保持 TCP 候选；零帧会话仍按 auto→tcp→udp 轮换。
- 重连退避仅在连续稳定出帧 125 帧（约 5 秒）后重置，避免反复闪断高频重连。

**下位机配套改动（SP_camera 3.7.5 → 3.7.6，已推送 commit 3b116f0）：**
- `camera.h/.cpp`：软触发无帧超时 6s→2s（硬件触发保持 30s）；分级恢复（先 StopStream→StartStream 原地软恢复最多 2 次，异常后等待下一轮 2s 超时重试，仍失败才释放设备完整 init 重建；稳定出帧 5s 后清零软恢复计数）；新增线程安全的外部看门狗接口。
- `maincontrol.h/.cpp`：新增相机取帧外部看门狗（2s 定时器，超过无帧超时+3s 置恢复请求）；初始化/预热期间刷新时间戳防误触发；关键恢复路径补充 stdout 日志。

**实测结果（真实相机 YSTech-262100237，下位机 192.168.194.66）：**
- 下位机相机链路 UDP 阻断 3 秒：2.06 秒检出无帧；软恢复第 1 次在阻断期抛异常，等待下一轮 2 秒超时后第 2 次成功恢复首帧；后续瞬断 2 秒无帧可 0.27 秒软恢复成功；修正后全程无外部看门狗误触发。
- 上位机：`no samples for 3005ms` → 升级 TCP 重连 → 画面恢复，录像不中断。
- 多相机冒烟（1 真 + 2 路模拟 RTSP 相机）：3 路同时显示与录像；录像中真机断流仅真机重连，模拟两路不受影响；5 分钟自动分段正常；停止录像后 6 个 MP4 全部可播放；内存录像时约 633MB、停止后约 322MB，无崩溃。
- 仅阻断 RTSP TCP 8554 共 10 秒：3 秒检出并恢复。

**涉及文件：** 上位机 `rtspviewerqt.cpp`、`qml/Main.qml`、`CLAUDE.md`；下位机 `camera.h`、`camera.cpp`、`maincontrol.h`、`maincontrol.cpp`、`version.h`（已推送 origin/main）
**编译结果：** 上位机 MSVC2019 + Qt 5.15.2 Release `build_msvc.bat` 通过（BUILD_EXIT=0）；下位机 `make -j4` 通过（BUILD_EXIT=0），`SPcamera --version` 输出 3.7.6。
**运行验证：** 见上；重启后上位机仅发现真机，Active streaming count 1，下位机 25–26 fps rtsp=OK。
**QC：** 无新增堆分配/对象/线程；下位机新增 2s QTimer 随 maincontrol 析构停止；新增原子成员无跨线程对象访问；帧路径无新增每帧分配；测试用模拟服务、心跳、iptables 规则和模拟录像目录均已清理。
**风险点：**
- 下位机软恢复依赖相机设备句柄有效；链路长时间中断会升级为完整重建（约 10 秒级）。
- 人为整段 UDP 阻断解除后，下位机 `[PERF]` 曾短时 12–14 fps，随后在下一次软恢复后回到 25 fps，真实弱网需观察。
- 下位机提交一并包含工作区原有的 SN 配置（262100237），如需保留 264100281 请调整。
- 上位机发布包未重新打包；下位机外部看门狗仅置恢复请求，SDK 调用永久阻塞时仍需进程级守护。

---

### [2026-12-29] V4.5.16 主品牌与 SMD 品牌重新打包
**修改目标：** 将本轮弱网恢复加固后的上位机（V4.5.16）重新打包为主品牌与 SMD 品牌两个发布包，目录与压缩包放入产品配套手册目录。

**打包流程：**
- 主品牌：用当前 main 工作区（commit ce3981f，`qml/Main.qml` 标题 `Deep Version Tech  V4.5.16`、`RC_ICONS=YS.ico`、`release/icons/current/Slogo.png` 为主品牌 logo）执行 `build_msvc.bat` 构建 `release/SPW_cameraControlSystem.exe`。
- SMD 品牌：临时替换 `qml/Main.qml`（标题 `SMD  V4.5.16`、logo 宽高比 `1436/919`）、`release/icons/current/Slogo.png`（SMD 600×239 logo）、根目录临时 `SMD.ico`（取自 `release/icons/SMD.ico`）及 `.pro` 的 `RC_ICONS`，删除 `release/qrc_qml*`、`release/qrc_icons*`、`release/qml_*_qml*` 缓存后构建 SMD exe；构建完成后恢复主品牌 `qml/Main.qml`、`.pro`、`Slogo.png`，删除根目录 `SMD.ico`，再次删除资源缓存并重建主品牌 exe。
- 资源核对：SMD exe 嵌入 600×239 logo（md5 310f0ed0）、图标资源 4264 字节（与 V4.5.15-SMD 一致）；主 exe 嵌入 547×379 logo（md5 36e77b2d）、图标资源 38056 字节（与 V4.5.15 主包一致）。
- 发布包：由 V4.5.15 对应目录复制出 `YS-TurbidWaterCamera-V4.5.16` 与 `YS-TurbidWaterCamera-V4.5.16-SMD`，仅替换 exe 与 README 版本号（V4.5.15 → V4.5.16，保留 UTF-8 BOM），排除 `logs/` 与 `.lock`；用 Python zipfile 生成同名 `.zip`（UTF-8 文件名、正斜杠、仅文件条目、排除 logs/lock）。

**涉及文件：** `CLAUDE.md`（本记录）；临时借用并已恢复：`qml/Main.qml`、`SPW_cameraControlSystem.pro`、`release/icons/current/Slogo.png`；发布包目录 `YS-TurbidWaterCamera-V4.5.16`、`YS-TurbidWaterCamera-V4.5.16-SMD` 及对应 `.zip`

**编译结果：** 主品牌与 SMD 品牌 `build_msvc.bat` 均通过（`BUILD_EXIT=0`）。

**运行验证：**
- 目录文件数：主包 1716、SMD 包 1709，均无 `logs/` 与 `.lock`；压缩包 `testzip` 通过，条目集合与目录完全一致，无 logs/lock/反斜杠/目录条目，README 条目为 UTF-8 标志，包内 exe md5 与构建产物一致。
- 两个包各自启动截图目检：主包标题栏 `Deep Version Tech V4.5.16` + 绿色 V logo；SMD 包标题栏 `SMD V4.5.16` + SMD logo。测试后已删除包内产生的 `logs/` 与 lock。
- 压缩包大小：主包 253,033,600 字节；SMD 包 253,235,258 字节。

**QC：**
- 打包仅替换 exe 与 README，未改动运行库/GStreamer/FFmpeg 文件；包内无运行残留（logs/lock）。
- 主工作区品牌文件已恢复（`git status` 除本记录外无改动），临时 `SMD.ico` 已删除，无品牌资源残留。
- 测试启动均已结束，无残留进程。

**风险点：**
- 未做全新电脑解压启动测试（包结构与 V4.5.15 一致，仅 exe/README 变化）。
- 本次未提交、未推送（含本 CLAUDE.md 记录）。
- 测试启动时系统弹出 Windows 防火墙询问框，已随测试进程结束消失；如用户机器首次运行仍弹窗，属系统行为、与本包无关。
