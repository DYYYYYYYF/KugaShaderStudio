# Kuga Shader Studio

一个面向 **Vulkan + C++ 风格接口（`vk::` 命名空间）** 的 Shader 学习编辑器（单窗口分栏版）：

- **单窗口分栏**：左侧 Vulkan 渲染预览，右侧着色器文本编辑，中间 6px 分隔条可拖动；
- **单 Surface / 单 Swapchain**：整个程序只有一个 `vk::SurfaceKHR` 与一个 `vk::SwapchainKHR`，且只挂在客户区内的预览承载子窗口上（避免 present 覆盖 GDI 文字）；预览区通过 `vk::Viewport` / `vk::Rect2D`（scissor）**限定在预览分区内绘制**；
- **顶部菜单栏承载全部切换**：文件、语言、布局、帮助四个菜单，界面本体不再放任何按钮或列表；
- **布局四种**：左右分栏（默认）、上下分栏、仅预览、仅编辑，菜单单选勾选，切换时按新分区重算；
- **双语言热切换**：`语言 → GLSL / HLSL` 切换当前着色器对并立即重编译；
- **热更新**：`ReadDirectoryChangesW` 监听 `shaders/`，保存即重新编译并重建 graphics pipeline；
- **双通道日志**：控制台用 `WriteConsoleW` 输出 UTF-8 宽字符（中文不乱码），文件日志走 `D:\C_Library\UncleDon-Logger`，带时间戳与真实 `文件:行号`。

---

## 1. 界面总览

启动后只有 **一个** 主窗口（默认 1360×860，标题随语言/布局/文件名变化）：

```
+--------------------------------------------------------------+
| 文件(F)  语言(L)  布局(V)  帮助(H)                            |  <- Win32 菜单栏
+---------------------------------+----------------------------+
|                                 |                            |
|         预览分区                |      编辑分区              |
|   Vulkan viewport/scissor       |   多行 EDIT 控件           |
|   限定在本矩形内渲染            |   （无文件列表、无按钮）   |
|                                 |                            |
+---------------------------------+----------------------------+
                                     ^ 6px 分隔条，可拖动改比例
+--------------------------------------------------------------+
| 状态文字（编译成功=绿 / 失败=红）                             |  <- 26px 状态栏
+--------------------------------------------------------------+
```

标题栏示例：

```
Kuga Shader Studio · GLSL · 左右分栏 · base.vert.glsl + base.frag.glsl
```

窗口尺寸变化时：重新计算分区矩形 → 预览承载子窗口 `MoveWindow` 到新分区（`syncPreviewHost`）→ 预览分区尺寸真的变了才重建 swapchain（`RenderTarget::recreate`）→ viewport/scissor 取子窗口本地坐标，因此 **最大化、拖拽边框、拖动分隔条都不会把画面画到编辑区上**。

---

## 2. 菜单功能表

| 菜单 | 菜单项 | 加速键 | 行为 |
| --- | --- | --- | --- |
| **文件(F)** | 打开着色器… | `Ctrl+O` | 弹出打开对话框，支持 `.glsl` / `.hlsl`；自动识别语言并按文件名主干配对 vert/frag，随后编译 |
| | 保存 | `Ctrl+S` | 写回当前文件（监视目录内的那份），写入后立即触发编译与热更新 |
| | 另存为… | `Ctrl+Shift+S` | 另存为新文件，并切换编辑目标 |
| | 退出 | — | 关闭窗口，依次销毁 watcher / 管线 / swapchain / surface / device |
| **语言(L)** | GLSL | — | 单选勾选；切到 GLSL 着色器对并重编译 |
| | HLSL | — | 单选勾选；切到 HLSL 着色器对并重编译 |
| **布局(V)** | 左右分栏 | — | 单选，默认；预览在左、编辑在右，分隔条竖直线拖动 |
| | 上下分栏 | — | 单选；预览在上、编辑在下，分隔条水平线拖动 |
| | 仅预览 | — | 单选；隐藏编辑控件，预览占满整个内容区 |
| | 仅编辑 | — | 单选；隐藏预览渲染（不再提交预览绘制），编辑占满内容区 |
| **帮助(H)** | 关于 | — | 显示热更新用法提示与当前着色器信息 |

细节约定：

- **单选勾选**：语言与布局菜单项使用 `CheckMenuRadioItem` 维护互斥勾选状态，当前项打勾；
- **无文件时**：`保存` / `另存为` 自动灰显，避免空写；
- **状态栏**：编译成功为绿色文字（如 `已编译：GLSL · base.vert.glsl + base.frag.glsl`），失败为红色文字并同时打印到控制台；
- **分隔条**：悬停切换 `IDC_SIZEWE`（左右）/ `IDC_SIZENS`（上下），按下后 `SetCapture` 拖动，比例钳位在 `0.15 ~ 0.85`，窗口缩放时比例保持；
- **双击标题栏最大化** 与普通缩放一致，均走 `WM_SIZE` → 重建 swapchain → 重算分区。

---

## 3. 环境要求

| 项目 | 要求 | 说明 |
| --- | --- | --- |
| 操作系统 | Windows 10 / 11 x64 | Win32 窗口 + `VK_KHR_win32_surface` |
| 编译器 | MSVC 2019 (v142) 或 2022 (v143) | C++17 |
| CMake | 3.20 及以上 | 已用 3.31 验证 |
| Vulkan SDK | 1.2.170 及以上（建议 1.3.x） | 提供 `vulkan.hpp`、`vma`、`glm`、`glslc.exe`、`dxc.exe` |
| 显卡 | 支持 Vulkan 1.2 图形队列 | 需要能创建 Win32 surface |

第三方依赖只取 Vulkan SDK 自带内容：`vulkan/vulkan.hpp`、`vma/vk_mem_alloc.h`、`glm`，窗口、菜单、文件对话框全部使用 Win32 API（`comdlg32`）。

安装 Vulkan SDK 后请确认环境变量 `VULKAN_SDK` 已指向 SDK 根目录：

```
VULKAN_SDK = D:\C_Library\VulkanSDK
```

---

## 4. 构建命令

以下命令均在工程根目录 `D:\dongyf\Kuga` 下执行，并**先初始化 MSVC 环境**（把路径改成自己机器上的实际位置）：

```bat
call "D:\VisualStudio\IDE\VC\Auxiliary\Build\vcvars64.bat"
```

### 4.1 Visual Studio 2022（本机已验证）

```bat
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

产物：`build\bin\Release\kuga_shader_studio.exe`，POST_BUILD 会把 `shaders/` 复制到该目录旁边。

VS 2019 把生成器换成 `-G "Visual Studio 16 2019" -A x64`。

### 4.2 使用 Ninja（单配置，未在本机验证）

```bat
cmake -S . -B build-ninja -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-ninja
```

Ninja 不属于 Vulkan SDK 组件，需要单独安装；`CMakeLists.txt` 未使用任何仅 VS 生成器可用的特性。

---

## 5. 运行方式

```bat
build\bin\Release\kuga_shader_studio.exe
```

程序以**控制台子系统**链接，所以会同时出现一个控制台窗口，打印：

- Vulkan 初始化过程（Instance / 物理设备 / 队列族 / swapchain 图像数）；
- 编译器的绝对路径（`glslc` / `dxc`）；
- 每次热更新编译的**完整命令行与 stderr**，便于学习时对照。

首帧渲染一个随时间轻微旋转的彩色三角形，用于验证顶点/片元着色器与 push constant 是否对得上。

---

## 6. 热更新用法

1. 启动程序，左侧预览区显示三角形；
2. 右侧编辑区修改 `base.frag.glsl` 中的颜色表达式：

   ```glsl
   outColor = vec4(fragColor, 1.0);
   ```

   改成：

   ```glsl
   outColor = vec4(fragColor, 1.0) * vec4(1.0, 0.6, 0.2, 1.0);
   ```

3. 按 `Ctrl+S`（或 `文件 → 保存`，或用任意外部编辑器保存 `shaders\` 下的文件）；
4. 无需重启：**文件变更检测 → 重新编译 SPIR-V → 重建 graphics pipeline → 下一帧生效**。

日志形如：

```
[info] 检测到 1 个 shader 文件变更
[info]    → D:\dongyf\Kuga\build\bin\Release\shaders\glsl\base.frag.glsl
[info] 预览管线已重建：GLSL · base.vert.glsl + base.frag.glsl
```

编译失败（语法错误等）时**保留上一帧可用的管线、不黑屏**，错误写入控制台与红色状态栏，改好再保存即恢复。

语言切换同样走热更新链路：`菜单栏 → 语言 → GLSL / HLSL` 会挑选同名的另一套着色器对，编译并重建管线，窗口标题同步更新。

着色器对的选择规则：

- 同一目录下 `X.vert.*` 与 `X.frag.*`（主干相同）视为一对；
- 有多对候选时取**最近修改时间最新**的那一对；
- 语言由扩展名决定：`.glsl → glslc`，`.hlsl → dxc`。

---

## 7. 目录结构

```
D:\dongyf\Kuga
├── CMakeLists.txt                 # C++17 / find_package(Vulkan) / comdlg32 / 复制 shaders
├── README.md
├── shaders
│   ├── glsl
│   │   ├── base.vert.glsl
│   │   └── base.frag.glsl
│   └── hlsl
│       ├── base.vert.hlsl         # 目标环境 vulkan1.2
│       └── base.frag.hlsl
└── src
    ├── main.cpp
    ├── App.hpp / App.cpp          # 单窗口生命周期、菜单分发、布局与拖拽、编译调度、主循环
    ├── Core
    │   ├── Log.hpp                # logInfo / logWarning / logError 宏，控制台 + 文件双通道
    │   ├── LogBridge.hpp/.cpp     # UncleDon-Logger 桥接（隔离 ERROR 宏冲突、WriteConsoleW 输出）
    │   ├── FileSystem.hpp/.cpp    # UTF-8 ↔ UTF-16 路径、读文件、exe 目录
    │   └── Process.hpp/.cpp       # 子进程调用（捕获 stdout/stderr、退出码）
    ├── Gpu
    │   ├── GpuContext.hpp/.cpp    # vk::Instance / vk::Device / 队列族 / VMA / Buffer 封装
    │   ├── VmaImplementation.cpp  # VMA_IMPLEMENTATION（只编译一次）
    │   ├── RenderTarget.hpp/.cpp  # 唯一的 surface + swapchain + renderPass + framebuffer + 帧同步
    │   ├── ShaderCompiler.hpp/.cpp# 调用 glslc / dxc 生成 SPIR-V
    │   └── ShaderWatcher.hpp/.cpp # ReadDirectoryChangesW 监听线程
    └── Shell
        ├── Win32Window.hpp/.cpp   # Win32 窗口类封装（消息 pump）
        ├── ViewLayout.hpp         # 唯一的分区计算入口：preview / splitter / editor / statusBar
        ├── PreviewPanel.hpp/.cpp  # 预览管线 + 顶点缓冲，按分区记录 viewport/scissor
        └── EditorView.hpp/.cpp    # 多行 EDIT + STATIC 状态栏，仅负责定位与文本
```

运行时产生的目录：

- `<exe 目录>\shaders\`：构建时 POST_BUILD 复制，可编辑，watcher 监听这里；
- `<exe 目录>\shader-bin\`：编译出的 `.spv`，每次编译前删除旧产物，避免读到陈旧 SPIR-V。

---

## 8. 如何新增一套 shader

1. 在 `shaders\glsl\`（或 `shaders\hlsl\`）下新建一对文件，**文件名主干相同、阶段后缀一致**：

   ```
   my_triangle.vert.glsl
   my_triangle.frag.glsl
   ```

2. 顶点着色器约定（与 `PreviewPanel::Vertex` 布局一致）：

   | location | 类型 | 语义 |
   | --- | --- | --- |
   | 0 | `vec3` / `float3` | position |
   | 1 | `vec3` / `float3` | color |

   push constant（顶点阶段，80 字节）：

   ```glsl
   layout(push_constant) uniform PushConstants {
       mat4 mvp;
       float time;
       float reserved0;
       float reserved1;
       float reserved2;
   } pc;
   ```

   HLSL 等价写法：

   ```hlsl
   struct PushConstants {
       float4x4 mvp;
       float  time;
       float3 padding;
   };
   [[vk::push_constant]] ConstantBuffer<PushConstants> pc;
   ```

3. 重启程序会自动选中**最新修改**的那一对；也可以先在编辑区改好并按 `Ctrl+S`，watcher 触发后按修改时间选到新的一对。

4. 保存后若想让新文件立即成为编辑目标，用 `文件 → 打开着色器…`（`Ctrl+O`）直接选中它。

---

## 9. 实现要点

### 9.1 单窗口、单 Surface

```
             vk::Instance
                  │
       vk::PhysicalDevice / vk::Device / 队列族（唯一）
                  │
          vk::SurfaceKHR（唯一，绑定预览承载子窗口 HWND）
                  │
          vk::SwapchainKHR（唯一）
                  │
      renderPass + framebuffer + 每帧 semaphore/fence
                  │
     每帧：vk::Viewport / vk::Rect2D 限制在预览分区
```

`GpuContext` 负责 Instance / PhysicalDevice / Device / 队列 / VMA；`RenderTarget` 负责**唯一**的 surface、swapchain、renderPass、framebuffer 与帧同步。相比旧版双窗口（两个 surface + 两个 swapchain），现在只有一条交换链，`WM_SIZE` 时按预览分区尺寸重建一次。

#### 9.1.1 为什么 surface 不直接绑主窗口

Vulkan 的 present 会直接把整块交换链图像刷到窗口表面，**覆盖该窗口上的所有 GDI 子控件**。若 surface 绑主窗口，右侧 `EDIT` 控件、状态栏 `STATIC` 会被每帧的呈现结果盖住，表现为「界面文字不显示」。

因此 `App::createPreviewHost()` 在客户区内创建一个无边框子窗口 `KugaPreviewHost`，`syncPreviewHost()` 每帧把它 `MoveWindow` 到 `ViewLayout::preview` 矩形；surface / swapchain 只挂在此子窗口上，尺寸变化时 `RenderTarget::recreate` 重建。主窗口加 `WS_CLIPCHILDREN`，GDI 绘制不再与 present 抢同一像素区域。

### 9.2 分区与 viewport 的一致性

`src\Shell\ViewLayout.hpp` 是唯一的分区计算入口：

- `kSplitterSize = 6`（分隔条）、`kStatusBarHeight = 26`（状态栏）；
- `computeLayout(width, height, SplitMode, ratio)` 返回 `preview / splitter / editor / statusBar` 四个 `PanelRect`；
- `ratio` 表示**预览区占内容区的比例**，钳位 `[0.12, 0.88]`，上下/左右共用同一份比例值；
- 子控件（EDIT / STATIC）用 `MoveWindow` 按 `PanelRect` 摆放；预览绘制时直接把 `preview` 交给 `PreviewPanel::record` 作为 `viewport` 与 `scissor`，两者天然一致，不会出现"画面跑到编辑区"或"留白错位"。

### 9.3 菜单与加速键

- `CreateMenu` + 四个 `CreatePopupMenu`，`SetMenu` 后 `DrawMenuBar`；
- 命令 ID 集中在 `App.cpp` 匿名命名空间（`kMenuFileOpen = 40001` 起）；
- `语言` / `布局` 用 `CheckMenuRadioItem` 维护互斥勾选，无文件时用 `EnableMenuItem` 灰显保存项；
- 加速键表：`Ctrl+O` 打开、`Ctrl+S` 保存、`Ctrl+Shift+S` 另存为，`pumpMessages` 里先 `TranslateAcceleratorW` 再 `TranslateMessage` / `DispatchMessageW`。

### 9.4 编辑区

`EditorView` 只做三件事：创建多行 `EDIT`（`ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN`，`EM_SETLIMITTEXT` 到 0x7FFFFFFE）与 `STATIC` 状态栏、按 `PanelRect` 定位、把 `WM_CTLCOLOREDIT` / `WM_CTLCOLORSTATIC` 处理成自绘深色背景（状态成功绿 `RGB(126,200,138)`、失败红 `RGB(232,118,112)`）。**没有**文件清单列表与内联按钮，一切切换都在菜单栏。

### 9.5 Shader 编译

| 扩展名 | 编译器 | 关键参数 |
| --- | --- | --- |
| `.glsl` | `glslc.exe` | `-fshader-stage=vert\|frag` |
| `.hlsl` | `dxc.exe` | `-T vs_6_0\|ps_6_0 -E main -spirv -fspv-target-env=vulkan1.2` |

路径优先级：CMake 注入的 `KUGA_GLSLC_PATH` / `KUGA_DXC_PATH` 宏 → 环境变量 `VULKAN_SDK`/`VulkanSDK` 的 `Bin` → `PATH` 查找；启动日志会打印最终路径。

### 9.6 热更新

- `ReadDirectoryChangesW`（`FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME`）递归监听 `shaders/`，后台线程只入队；
- 主循环每帧取一次变更（去抖），一次性重编译，避免一次保存触发多轮；
- 新管线创建成功后才销毁旧的，失败则旧管线继续渲染。

### 9.7 构建细节

- `cmake_minimum_required(VERSION 3.20)`、`CMAKE_CXX_STANDARD 17`；
- 链接 `Vulkan::Vulkan` + `comdlg32`（`GetOpenFileNameW` / `GetSaveFileNameW`）；
- 全局宏：`WIN32_LEAN_AND_MEAN`、`NOMINMAX`、`UNICODE/_UNICODE`、`VK_USE_PLATFORM_WIN32_KHR=1`、`VMA_VULKAN_VERSION=1002000`；
- MSVC：`/utf-8`（源码含中文）、`/W3`、`/EHsc`；
- POST_BUILD 复制 `shaders/` 到 exe 旁，保证从任意工作目录启动都能找到。

---

## 10. 已验证 / 未验证

本机（Windows 10 19045、NVIDIA RTX 4070 Ti SUPER、Vulkan SDK `D:\C_Library\VulkanSDK`、CMake 3.31.0、VS 2022）改造后实际执行：

- ✅ `cmake -S . -B build -G "Visual Studio 17 2022" -A x64` 配置成功、`cmake --build build --config Release` **0 error** 链接成功；
- ✅ 启动只有**一个**窗口，标题 `Kuga Shader Studio · GLSL · 左右分栏 · base.vert.glsl + base.frag.glsl`，预览区渲染三角形；
- ✅ 四个菜单（文件 / 语言 / 布局 / 帮助）齐备，菜单项与上表一致；
- ✅ `布局` 四项切换：标题分别在「左右分栏 / 上下分栏 / 仅预览 / 仅编辑」间更新，进程存活、无 Validation 报错；
- ✅ `语言` 切换 GLSL → HLSL：标题与状态栏更新，日志出现 HLSL 编译与「预览管线已重建」；
- ✅ 保存触发热更新：`Ctrl+S` 写入后 watcher 捕获并按对重编译，预览随之更新；
- ✅ **拖动分隔条**：实测编辑区客户区左边界由 `751px` 变为 `1006px`，即预览分区从 `745px` 扩到 `1000px`，比例约 `0.74`，三角形仍居中于预览分区内部（未越过分隔条），进程无崩溃；
- ✅ 窗口尺寸变化（含最大化到客户区 1573×841）：swapchain 重建，分区与 viewport 按新尺寸重算，画面仍在预览分区内；
- ✅ 修复历史 Validation 报错（push constant 未在 pipeline layout 声明、销毁仍在使用中的管线），复测计数为 0。

未在本机验证、需读者注意：

- ⚠️ **Ninja 生成器**：本机未安装，只验证了 VS 2022 生成器；
- ⚠️ **Debug 配置**：只编译运行了 `Release`；
- ⚠️ **高 DPI**：未做 DPI 感知声明，125% / 150% 缩放下按物理像素布局，视觉比例会偏；
- ⚠️ **HLSL 复杂特性**：示例只覆盖 `float3/float4` 与 push constant，若引入 `Texture` / `Sampler`，需自行补 descriptor 逻辑。

---

## 11. 日志系统

日志分两路，由 `src\Core\Log.hpp` 的宏 `logDebug / logInfo / logWarning / logError` 统一入口：

| 通道 | 实现 | 说明 |
| --- | --- | --- |
| 控制台 | `LogBridge::writeConsoleLine` | `MultiByteToWideChar(CP_UTF8)` 转宽字符后 `WriteConsoleW`，中文不再乱码；`stdout` 被重定向时退回 `fwrite` 写 UTF-8 |
| 日志文件 | UncleDon-Logger（`D:\C_Library\UncleDon-Logger`） | 输出到 `exe 同级 log\kuga_shader_studio.log`，格式 `时间 INFO 源文件:行号<TAB>消息` |

要点：

- **宏而非函数**：`logInfo` 是宏，展开时把 `__FILE__` / `__LINE__` 传给库，因此日志里记录的是**真实调用点**（`App.cpp:138`、`GpuContext.cpp:51`），不是 `Log.hpp` 自身。调用点不能带 `vk::engine::` 前缀，否则宏展开后会变成 `vk::engine::detail::logAt` 而报重定义错误。
- **桥接层隔离宏冲突**：`Logger.hpp` 的 `Level::ERROR` 与 `<windows.h>` 的 `ERROR` 宏冲突，故新增 `src\Core\LogBridge.hpp/.cpp`，只在桥接实现里 `#undef ERROR` 后 include `Logger.hpp`，上层只看到 `openExternalLogFile / writeExternalLog / closeExternalLogFile / setExternalLogMaxSize / writeConsoleLine`。
- **轮转阈值**：库默认 `max=1024` 字节，会在启动瞬间轮转出一堆小文件。`main.cpp` 在打开前调用 `setExternalLogMaxSize(8 * 1024 * 1024)`。
- **流失败自愈**：`Logger::log()` 检测到 `m_os.fail()` 时会 `clear()` 并以 `app` 模式重开，避免一次写失败后后续日志全部静默丢弃。
- **CMake 接入**：`KUGA_LOGGER_DIR` 默认 `D:/C_Library/UncleDon-Logger`，把 `src/Logger.cpp` 直接加入本工程源码（该库自带 CMake 最低版本过低，不走 `add_subdirectory`）。

---

## 12. 常见问题

**Q: CMake 报 `Could not find a package configuration file provided by "Vulkan"`？**
A: `VULKAN_SDK` 未设置或指向错误（应是 SDK 根目录，不是 `Bin`）。设置后重新配置，必要时先删 `build\CMakeCache.txt`。

**Q: 启动后控制台显示 `glslc 未找到` / `dxc 未找到`？**
A: 编译器既不在 SDK 的 `Bin` 下也不在 `PATH` 里。把 `%VULKAN_SDK%\Bin` 加入 `PATH`，或重新配置让 `KUGA_GLSLC_PATH` / `KUGA_DXC_PATH` 正确注入。

**Q: 修改后按 `Ctrl+S` 没反应？**
A: 请确认保存的是 **exe 同级的 `shaders\` 目录**（构建时复制而来），而不是工程源码目录；两者路径不同。也可以用任意外部编辑器直接保存被监视的那份文件。

**Q: 拖了分隔条但画面没变？**
A: 预览绘制在 `仅编辑` 布局下被跳过；另外若窗口被其它窗口遮挡，看起来会"没变"，实际已在下一帧按新分区重绘。

**Q: 画面被切掉一角？**
A: 说明 viewport/scissor 与该帧分区不一致，属于回归。请检查 `PreviewPanel::record` 是否使用 `App` 计算出的 `preview` 矩形，而不是旧的分辨率。

**Q: 界面文字不显示 / 只有预览没有代码？**
A: 说明 Vulkan present 把 GDI 文字盖掉了。检查 surface 是否被错误地绑回主窗口 HWND（应绑 `m_previewHost`），以及主窗口样式是否带 `WS_CLIPCHILDREN`。另需确认 `m_editor.setText()` 在 `m_editor.create()` **之后**调用，早期写入会被丢弃。

**Q: CMD 里中文是乱码？**
A: 控制台已改成 `WriteConsoleW` 宽字符输出，若仍乱码，多半是控制台字体不支持中文或 `stdout` 被重定向到非 UTF-8 管道。`cmd` 下可用 `chcp 65001` 配合等宽字体（如 Cascadia Mono）确认。

**Q: 日志文件里看不到中文 / 只有空文件？**
A: 空文件长度在句柄未关闭时可能显示为 0，但内容已 flush；直接用编辑器打开即可。真正写不进去时检查 `log\` 目录是否可写、是否被其它进程占用同一文件。

**Q: 想改回双窗口？**
A: 不建议。单窗口 + 单 swapchain + 预览承载子窗口的方案，surface 生命周期、重建逻辑、帧同步都只有一份，且不再与 GDI 控件抢像素。
*（内容由AI生成，仅供参考）*
