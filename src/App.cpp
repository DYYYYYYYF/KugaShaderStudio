#include "App.hpp"

#include <commdlg.h>
#include <windowsx.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <map>
#include <utility>

#include "Core/FileSystem.hpp"
#include "Core/Log.hpp"
#include "Core/LogBridge.hpp"
#include "Gpu/ShaderCompiler.hpp"
#include "Shell/EditorView.hpp"
#include "Shell/InspectorPanel.hpp"
#include "Shell/PreviewPanel.hpp"
#include "Shell/ViewLayout.hpp"
#include "Shell/Win32Window.hpp"

namespace vk::engine
{
    namespace
    {
        constexpr std::uint32_t kWindowWidth = 1360;
        constexpr std::uint32_t kWindowHeight = 860;

        constexpr float kSplitRatioMin = 0.15f;
        constexpr float kSplitRatioMax = 0.85f;

        const wchar_t* kShaderFileFilter =
            L"着色器源码 (*.glsl;*.hlsl)\0*.glsl;*.hlsl\0GLSL (*.glsl)\0*.glsl\0HLSL (*.hlsl)\0*.hlsl\0所有文件 (*.*)\0*.*\0\0";

        // -------------------------------------------------------------------------
        // 预览承载窗口
        //
        // Vulkan 在 Win32 上走 DXGI flip 模型，present 会覆盖整个客户区。
        // 因此交换链必须挂在「只覆盖预览分区」的子窗口上，
        // 否则同属主窗口的 EDIT / STATIC 子控件会被呈现画面盖住，表现为文字不显示。
        // -------------------------------------------------------------------------
        constexpr const wchar_t* kPreviewHostClass = L"KugaPreviewHost";

        // 预览子窗口过程是自由函数，拿不到 App 实例，用这个指针回跳
        App* g_previewOwner = nullptr;

        LRESULT CALLBACK previewHostProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
        {
            switch (message)
            {
            case WM_LBUTTONDOWN:
            case WM_MOUSEMOVE:
            case WM_LBUTTONUP:
            case WM_CAPTURECHANGED:
            {
                RECT client{};
                ::GetClientRect(hwnd, &client);
                const int hostWidth = client.right - client.left;
                const int hostHeight = client.bottom - client.top;
                const int pointerX = GET_X_LPARAM(lparam);
                const int pointerY = GET_Y_LPARAM(lparam);
                if (g_previewOwner != nullptr)
                {
                    if (message == WM_LBUTTONDOWN)
                    {
                        ::SetFocus(hwnd);
                        ::SetCapture(hwnd);
                        g_previewOwner->pointerDown(hostWidth, hostHeight, pointerX, pointerY);
                        return 0;
                    }
                    if (message == WM_MOUSEMOVE)
                    {
                        g_previewOwner->pointerMove(hostWidth, hostHeight, pointerX, pointerY);
                        return 0;
                    }
                    g_previewOwner->pointerUp();
                }
                if (message == WM_LBUTTONUP)
                {
                    ::ReleaseCapture();
                }
                return 0;
            }
            case WM_MOUSEWHEEL:
            {
                if (g_previewOwner != nullptr)
                {
                    g_previewOwner->zoomPreviewBy(static_cast<short>(HIWORD(wparam)));
                }
                return 0;
            }
            case WM_ERASEBKGND:
                // 底色由 Vulkan 呈现负责，这里直接吃掉擦除消息，避免闪白
                return 1;
            case WM_PAINT:
            {
                PAINTSTRUCT paint{};
                ::BeginPaint(hwnd, &paint);
                ::EndPaint(hwnd, &paint);
                return 0;
            }
            default:
                break;
            }

            return ::DefWindowProcW(hwnd, message, wparam, lparam);
        }

        bool ensurePreviewHostClass(HINSTANCE instance)
        {
            static bool registered = false;

            if (registered)
            {
                return true;
            }

            WNDCLASSEXW windowClass{};
            windowClass.cbSize = sizeof(windowClass);
            windowClass.style = CS_HREDRAW | CS_VREDRAW;
            windowClass.lpfnWndProc = previewHostProc;
            windowClass.hInstance = instance;
            windowClass.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
            windowClass.hbrBackground = nullptr;
            windowClass.lpszClassName = kPreviewHostClass;

            if (::RegisterClassExW(&windowClass) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            {
                return false;
            }

            registered = true;
            return true;
        }

        // SPIR-V 是 32 位字流，按字节读入后按 std::uint32_t 存放，直接喂给 vk::ShaderModuleCreateInfo
        bool readSpirv(const Path& filePath, std::vector<std::uint32_t>& code)
        {
            code.clear();

            std::ifstream stream(filePath, std::ios::binary | std::ios::ate);
            if (!stream.is_open())
            {
                return false;
            }

            const std::streamsize size = stream.tellg();
            if (size <= 0 || (size % static_cast<std::streamsize>(sizeof(std::uint32_t))) != 0)
            {
                return false;
            }

            stream.seekg(0, std::ios::beg);
            code.resize(static_cast<std::size_t>(size) / sizeof(std::uint32_t));
            stream.read(reinterpret_cast<char*>(code.data()), size);
            return stream.good();
        }

        std::filesystem::file_time_type lastWriteTime(const Path& filePath)
        {
            std::error_code error;
            const std::filesystem::file_time_type time = std::filesystem::last_write_time(filePath, error);
            if (error)
            {
                return std::filesystem::file_time_type{};
            }
            return time;
        }

        // "base.vert.glsl" -> "base"：文件名里第一个点之前的部分就是这一对着色器的 stem
        std::wstring fileStem(const Path& filePath)
        {
            const std::wstring filename = filePath.filename().wstring();
            const std::size_t dot = filename.find(L'.');
            if (dot == std::wstring::npos || dot == 0)
            {
                return std::wstring();
            }

            return filename.substr(0, dot);
        }

        // 与顶点着色器同目录同名的几何着色器：base.geom.glsl / base.geom.hlsl
        // 找不到返回空路径，调用方据此决定「不启用几何阶段」还是「编译失败」。
        Path findGeometryCompanion(const Path& vertexFile)
        {
            const std::wstring stem = fileStem(vertexFile);
            if (stem.empty())
            {
                return Path{};
            }

            const Path directory = vertexFile.parent_path();
            const std::wstring prefix = stem + L".geom.";

            // 先按同扩展名命中（GLSL 对 GLSL、HLSL 对 HLSL），再退回目录里的第一个
            const Path sameExtension = directory / (prefix + vertexFile.extension().wstring());
            if (pathExists(sameExtension))
            {
                return sameExtension;
            }

            std::error_code error;
            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(directory, error))
            {
                if (error)
                {
                    break;
                }

                if (!entry.is_regular_file(error) || error)
                {
                    continue;
                }

                const std::wstring filename = entry.path().filename().wstring();
                if (filename.rfind(prefix, 0) == 0)
                {
                    return entry.path();
                }
            }

            return Path{};
        }
    }

    App::~App()
    {
        shutdown();
    }

    // ---------------------------------------------------------------------------
    // 生命周期
    // ---------------------------------------------------------------------------
    bool App::initialize()
    {
        logInfo("Kuga Shader 学习编辑器启动（单窗口：左预览 / 右编辑，切换全部走顶部菜单）");

        if (!createMainWindow())
        {
            logError("主窗口初始化失败");
            return false;
        }

        if (!createRenderer())
        {
            logError("渲染器初始化失败");
            return false;
        }

        m_window.show(SW_SHOW);

        // 底部属性面板：材质 / 光照 / 模型，三组互斥
        if (!m_inspector.create(m_window.handle()))
        {
            logWarning("属性面板创建失败，界面仍可用但没有面板");
        }
        else
        {
            m_inspector.setVisible(true);
            m_inspector.setMode(m_inspectorMode);
            // 一次同步带够：数值 + 三张贴图路径 + 渲染侧加载状态
            syncInspectorFromState();
        }

        refreshLayout();
        m_editor.focus();
        m_initialized = true;

        if (!prepareShaderPipeline())
        {
            logWarning("初始着色器准备未完成，预览区将保持清屏色");
        }
        else
        {
            logInfo("已开始监听 shader 目录：%s", displayPath(m_shaderRoot).c_str());
        }

        SetForegroundWindow(m_window.handle());
        return true;
    }

    bool App::createMainWindow()
    {
        const bool created = m_window.create(L"Kuga Shader Studio · 单窗口分栏",
                                             kWindowWidth,
                                             kWindowHeight,
                                             [this](HWND window, UINT message, WPARAM wparam, LPARAM lparam)
                                             {
                                                 return handleMessage(window, message, wparam, lparam);
                                             });

        if (!created || m_window.handle() == nullptr)
        {
            logError("主窗口创建失败");
            return false;
        }

        if (!createMenuBar())
        {
            logError("菜单栏创建失败");
            return false;
        }

        createAccelerators();
        updateMenuChecks();
        updateWindowTitle();
        return true;
    }

    bool App::createRenderer()
    {
        // 预览分区由独立子窗口承载，交换链尺寸与预览分区一致
        if (!createPreviewHost())
        {
            logError("预览子窗口创建失败");
            return false;
        }

        const ViewLayout initialLayout = currentLayout();

        const std::uint32_t width = static_cast<std::uint32_t>(std::max<std::int32_t>(initialLayout.preview.width, 1));
        const std::uint32_t height = static_cast<std::uint32_t>(std::max<std::int32_t>(initialLayout.preview.height, 1));

        m_gpu.createInstance({ "VK_KHR_surface", "VK_KHR_win32_surface" });

        if (!m_gpu.instance())
        {
            logError("vk::Instance 创建失败");
            return false;
        }

        // 全机唯一的 surface：既用于挑选物理设备，也作为唯一的呈现目标。
        // 绑定在预览子窗口上，present 只覆盖该子窗口，不会遮挡编辑区与状态栏。
        const vk::SurfaceKHR surface = m_gpu.createSurface(m_previewHost);

        if (!surface)
        {
            logError("vk::SurfaceKHR 创建失败");
            return false;
        }

        m_gpu.createDevice(surface);

        if (!m_gpu.device())
        {
            logError("vk::Device 创建失败");
            return false;
        }

        // 一份 surface / swapchain / renderPass，整机唯一
        m_target.create(m_gpu, surface, width, height);

        if (!m_target.valid())
        {
            logError("渲染目标创建失败");
            return false;
        }

        logInfo("渲染目标就绪（%ux%u，整机唯一的 vk::SurfaceKHR / vk::SwapchainKHR）",
                m_target.extent().width,
                m_target.extent().height);

        if (!m_preview.create(m_gpu))
        {
            logError("预览渲染器初始化失败");
            return false;
        }

        // 预览区的第一帧就要有几何和光源：
        // 立方体是内置的，lighting.xml 缺失时由 loadOrCreateDefaultLighting 自动生成默认文件
        applyDefaultMesh();
        loadLightingFromDisk(false);
        loadMaterialFromDisk(false);

        if (!m_editor.create(m_window.handle()))
        {
            logError("编辑区初始化失败");
            return false;
        }

        // prepareShaderPipeline() 在 EDIT 控件创建之前就选好了当前文件，
        // 那时的 setText 因控件还不存在而被丢弃，这里补灌一次内容，
        // 否则编辑区永远是空白。

        refreshLayout();
        return true;
    }

    bool App::prepareShaderPipeline()
    {
        m_compiler.initialize();

        m_shaderRoot = resolveShaderRoot();
        if (m_shaderRoot.empty())
        {
            reportFailure("未能定位 shader 目录");
            return false;
        }

        logInfo("shader 根目录：%s", displayPath(m_shaderRoot).c_str());

        m_spirvDirectory = executableDirectory() / L"shader-bin";

        {
            std::error_code error;
            std::filesystem::create_directories(m_spirvDirectory, error);
            if (error)
            {
                logWarning("SPIR-V 输出目录创建失败：%s", error.message().c_str());
            }
            else
            {
                logInfo("SPIR-V 输出目录：%s", displayPath(m_spirvDirectory).c_str());
            }
        }

        if (!m_watcher.watch(m_shaderRoot))
        {
            logWarning("shader 目录监听启动失败，保存后不会自动重编译");
        }

        ShaderPair pair = selectShaderPair(ShaderLanguage::Glsl, std::wstring());
        if (!pair.valid())
        {
            pair = selectShaderPair(ShaderLanguage::Hlsl, std::wstring());
        }

        if (!pair.valid())
        {
            reportFailure("shader 目录下未找到成对的 .vert.* / .frag.* 文件");
            return false;
        }

        m_activePair = pair;
        m_language = pair.language;
        m_editingFile = pair.vertex;

        m_editor.setText(readTextFile(pair.vertex));
        updateWindowTitle();
        updateMenuChecks();

        logInfo("初始着色器对：%s", describeActivePair().c_str());
        return compileActiveShaderSet();
    }

    void App::shutdown()
    {
        m_running = false;

        m_watcher.stop();

        m_preview.destroy();
        m_editor.destroy();

        if (m_target.valid())
        {
            m_target.destroy();
        }

        destroyMenus();

        if (m_previewHost != nullptr)
        {
            ::DestroyWindow(m_previewHost);
            m_previewHost = nullptr;
        }

        m_window.destroy();
        m_gpu.destroy();

        m_initialized = false;
        logInfo("Kuga Shader Studio 已退出");

        // GUI 子系统没有控制台，stdout 里的日志没人看得见；
        // 这里显式关闭文件日志，保证退出前最后一行也已经落盘。
        detail::closeExternalLogFile();
    }

    // ---------------------------------------------------------------------------
    // 菜单
    // ---------------------------------------------------------------------------
    bool App::createMenuBar()
    {
        m_menuBar = CreateMenu();
        if (m_menuBar == nullptr)
        {
            return false;
        }

        HMENU fileMenu = CreatePopupMenu();
        AppendMenuW(fileMenu, MF_STRING, kMenuFileOpen, L"打开 shader(&O)...\tCtrl+O");
        AppendMenuW(fileMenu, MF_STRING, kMenuFileSaveAs, L"另存为(&A)...\tCtrl+Shift+S");
        AppendMenuW(fileMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(fileMenu, MF_STRING, kMenuFileSave, L"保存(&S)\tCtrl+S");
        AppendMenuW(fileMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(fileMenu, MF_STRING, kMenuFileExit, L"退出(&X)");

        HMENU editMenu = CreatePopupMenu();
        AppendMenuW(editMenu, MF_STRING, kMenuEditFormat, L"格式化(&F)\tCtrl+Shift+F");
        AppendMenuW(editMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(editMenu, MF_STRING, kMenuEditReloadHighlight, L"重新加载高亮配置(&R)");

        HMENU modelMenu = CreatePopupMenu();
        AppendMenuW(modelMenu, MF_STRING, kMenuModelCube, L"立方体(&C)");
        AppendMenuW(modelMenu, MF_STRING, kMenuModelLoadObj, L"加载 OBJ(&O)...");
        AppendMenuW(modelMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(modelMenu, MF_STRING, kMenuModelReset, L"重置(&R)");

        HMENU languageMenu = CreatePopupMenu();
        AppendMenuW(languageMenu, MF_STRING, kMenuLanguageGlsl, L"GLSL(&G)");
        AppendMenuW(languageMenu, MF_STRING, kMenuLanguageHlsl, L"HLSL(&H)");

        HMENU layoutMenu = CreatePopupMenu();
        AppendMenuW(layoutMenu, MF_STRING, kMenuLayoutSideBySide, L"左右分栏(&S)");
        AppendMenuW(layoutMenu, MF_STRING, kMenuLayoutStacked, L"上下分栏(&K)");
        AppendMenuW(layoutMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(layoutMenu, MF_STRING, kMenuLayoutPreviewOnly, L"仅预览(&P)");
        AppendMenuW(layoutMenu, MF_STRING, kMenuLayoutEditorOnly, L"仅编辑(&E)");

        HMENU lightingMenu = CreatePopupMenu();
        AppendMenuW(lightingMenu, MF_STRING, kMenuLightingReload, L"重新加载光源配置(&R)");

        HMENU helpMenu = CreatePopupMenu();
        AppendMenuW(helpMenu, MF_STRING, kMenuHelpAbout, L"关于(&A)...");

        // Compute 学习示例：四个互斥项（三种示例 + 禁用），勾选统一由 updateMenuChecks 打。
        // 四个 ID 必须落在 CheckMenuRadioItem 的 first..last 区间里，且与菜单顺序一致。
        HMENU computeFilterMenu = CreatePopupMenu();
        AppendMenuW(computeFilterMenu, MF_STRING, kMenuComputeFilterGray, L"灰度(&G)");
        AppendMenuW(computeFilterMenu, MF_STRING, kMenuComputeFilterSobel, L"Sobel 边缘(&S)");
        AppendMenuW(computeFilterMenu, MF_STRING, kMenuComputeFilterGaussian, L"高斯模糊(&U)");

        HMENU computeMenu = CreatePopupMenu();
        AppendMenuW(computeMenu, MF_STRING, kMenuComputeImage, L"图像处理(&I)");
        AppendMenuW(computeMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(computeFilterMenu), L"图像处理滤波(&L)");
        AppendMenuW(computeMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(computeMenu, MF_STRING, kMenuComputeParticles, L"粒子火焰(&F)");
        AppendMenuW(computeMenu, MF_STRING, kMenuComputeFluid, L"流体模拟(&D)");
        AppendMenuW(computeMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(computeMenu, MF_STRING, kMenuComputeDisable, L"禁用 Compute(&X)");

        // 面板菜单：材质 / 光照 / 隐藏 三选一（互斥），勾选统一由 updateMenuChecks 打
        HMENU panelMenu = CreatePopupMenu();
        AppendMenuW(panelMenu, MF_STRING, kMenuPanelMaterial, L"材质面板(&M)");
        AppendMenuW(panelMenu, MF_STRING, kMenuPanelLighting, L"光照面板(&L)");
        AppendMenuW(panelMenu, MF_STRING, kMenuPanelHidden, L"隐藏面板(&H)");

        AppendMenuW(m_menuBar, MF_POPUP, reinterpret_cast<UINT_PTR>(fileMenu), L"文件(&F)");
        AppendMenuW(m_menuBar, MF_POPUP, reinterpret_cast<UINT_PTR>(editMenu), L"编辑(&E)");
        AppendMenuW(m_menuBar, MF_POPUP, reinterpret_cast<UINT_PTR>(modelMenu), L"模型(&M)");
        AppendMenuW(m_menuBar, MF_POPUP, reinterpret_cast<UINT_PTR>(languageMenu), L"语言(&L)");
        AppendMenuW(m_menuBar, MF_POPUP, reinterpret_cast<UINT_PTR>(layoutMenu), L"布局(&V)");
        AppendMenuW(m_menuBar, MF_POPUP, reinterpret_cast<UINT_PTR>(lightingMenu), L"光照(&I)");
        AppendMenuW(m_menuBar, MF_POPUP, reinterpret_cast<UINT_PTR>(panelMenu), L"面板(&P)");
        AppendMenuW(m_menuBar, MF_POPUP, reinterpret_cast<UINT_PTR>(computeMenu), L"Compute(&C)");
        AppendMenuW(m_menuBar, MF_POPUP, reinterpret_cast<UINT_PTR>(helpMenu), L"帮助(&H)");

        SetMenu(m_window.handle(), m_menuBar);
        DrawMenuBar(m_window.handle());
        return true;
    }

    bool App::createAccelerators()
    {
        ACCEL entries[5] = {};

        entries[0].fVirt = FVIRTKEY | FCONTROL;
        entries[0].key = 'O';
        entries[0].cmd = kMenuFileOpen;

        entries[1].fVirt = FVIRTKEY | FCONTROL;
        entries[1].key = 'S';
        entries[1].cmd = kMenuFileSave;

        entries[2].fVirt = FVIRTKEY | FCONTROL | FSHIFT;
        entries[2].key = 'S';
        entries[2].cmd = kMenuFileSaveAs;

        entries[3].fVirt = FVIRTKEY | FCONTROL | FSHIFT;
        entries[3].key = 'F';
        entries[3].cmd = kMenuEditFormat;

        m_accelerators = CreateAcceleratorTableW(entries, 4);
        if (m_accelerators == nullptr)
        {
            logWarning("加速键表创建失败，Ctrl+S / Ctrl+O 不可用");
            return false;
        }

        return true;
    }

    void App::destroyMenus()
    {
        if (m_accelerators != nullptr)
        {
            DestroyAcceleratorTable(m_accelerators);
            m_accelerators = nullptr;
        }

        if (m_menuBar != nullptr)
        {
            const HWND handle = m_window.handle();
            if (handle != nullptr)
            {
                SetMenu(handle, nullptr);
            }

            DestroyMenu(m_menuBar);
            m_menuBar = nullptr;
        }
    }

    void App::updateMenuChecks() const
    {
        if (m_menuBar == nullptr)
        {
            return;
        }

        // 菜单顺序：文件 0 / 编辑 1 / 模型 2 / 语言 3 / 布局 4 / 光照 5 / 面板 6 / Compute 7 / 帮助 8。
        // 新增菜单必须同步这里的 GetSubMenu 索引，否则勾选状态会打到隔壁菜单上。
        const HMENU modelMenu = GetSubMenu(m_menuBar, 2);
        if (modelMenu != nullptr)
        {
            CheckMenuRadioItem(modelMenu,
                               static_cast<UINT>(kMenuModelCube),
                               static_cast<UINT>(kMenuModelReset),
                               static_cast<UINT>(m_meshSource.empty() ? kMenuModelCube : kMenuModelLoadObj),
                               MF_BYCOMMAND);
        }

        const HMENU languageMenu = GetSubMenu(m_menuBar, 3);
        if (languageMenu != nullptr)
        {
            const UINT languageId = (m_language == ShaderLanguage::Glsl) ? kMenuLanguageGlsl : kMenuLanguageHlsl;
            CheckMenuRadioItem(languageMenu,
                               static_cast<UINT>(kMenuLanguageGlsl),
                               static_cast<UINT>(kMenuLanguageHlsl),
                               languageId,
                               MF_BYCOMMAND);
        }

        const HMENU layoutMenu = GetSubMenu(m_menuBar, 4);
        if (layoutMenu != nullptr)
        {
            UINT layoutId = kMenuLayoutSideBySide;

            switch (m_splitMode)
            {
            case SplitMode::Stacked:     layoutId = kMenuLayoutStacked; break;
            case SplitMode::PreviewOnly: layoutId = kMenuLayoutPreviewOnly; break;
            case SplitMode::EditorOnly:  layoutId = kMenuLayoutEditorOnly; break;
            case SplitMode::SideBySide:
            default:                     layoutId = kMenuLayoutSideBySide; break;
            }

            CheckMenuRadioItem(layoutMenu,
                               static_cast<UINT>(kMenuLayoutSideBySide),
                               static_cast<UINT>(kMenuLayoutEditorOnly),
                               layoutId,
                               MF_BYCOMMAND);
        }

        // 面板菜单（索引 6）：材质 / 光照 / 隐藏 三个互斥单选项
        const HMENU panelMenu = GetSubMenu(m_menuBar, 6);
        if (panelMenu != nullptr)
        {
            UINT panelId = kMenuPanelMaterial;
            if (!m_inspectorVisible)
            {
                panelId = kMenuPanelHidden;
            }
            else if (m_inspectorMode == InspectorMode::Lighting)
            {
                panelId = kMenuPanelLighting;
            }

            CheckMenuRadioItem(panelMenu,
                               static_cast<UINT>(kMenuPanelMaterial),
                               static_cast<UINT>(kMenuPanelHidden),
                               panelId, MF_BYCOMMAND);
        }

        // Compute 菜单（索引 7）：图像处理 / 粒子火焰 / 流体模拟 / 禁用 四选一（radio），
        // 子菜单里的灰度 / Sobel / 高斯三选一单独打勾，与示例选择互不影响。
        const HMENU computeMenu = GetSubMenu(m_menuBar, 7);
        if (computeMenu != nullptr)
        {
            UINT computeId = kMenuComputeDisable;
            switch (m_computeExample)
            {
            case PreviewPanel::ComputeExample::ImageFilter: computeId = kMenuComputeImage; break;
            case PreviewPanel::ComputeExample::None:
            default:                                        computeId = kMenuComputeDisable; break;
            }

            CheckMenuRadioItem(computeMenu,
                               static_cast<UINT>(kMenuComputeImage),
                               static_cast<UINT>(kMenuComputeDisable),
                               computeId,
                               MF_BYCOMMAND);

            // 图像处理滤波子菜单在「图像处理滤波(&L)」这一项下面，按文字找不方便，
            // 这里用 ItemID 从父菜单直接取：位置 1 就是那个 popup（0 是图像处理）。
            const HMENU filterMenu = GetSubMenu(computeMenu, 1);
            if (filterMenu != nullptr)
            {
                UINT filterId = kMenuComputeFilterGray;
                switch (m_preview.imageFilter().mode())
                {
                case ComputeImageFilter::Mode::Sobel:    filterId = kMenuComputeFilterSobel; break;
                case ComputeImageFilter::Mode::Gaussian: filterId = kMenuComputeFilterGaussian; break;
                case ComputeImageFilter::Mode::Grayscale:
                default:                                 filterId = kMenuComputeFilterGray; break;
                }

                CheckMenuRadioItem(filterMenu,
                                   static_cast<UINT>(kMenuComputeFilterGray),
                                   static_cast<UINT>(kMenuComputeFilterGaussian),
                                   filterId,
                                   MF_BYCOMMAND);
            }
        }

        const UINT saveFlags = (m_editingFile.empty()) ? (MF_BYCOMMAND | MF_GRAYED) : (MF_BYCOMMAND | MF_ENABLED);
        EnableMenuItem(m_menuBar, static_cast<UINT>(kMenuFileSave), saveFlags);
    }

    void App::updateWindowTitle() const
    {
        if (m_window.handle() == nullptr)
        {
            return;
        }

        std::wstring title = L"Kuga Shader Studio · ";
        title += (m_language == ShaderLanguage::Glsl) ? L"GLSL" : L"HLSL";
        title += L" · ";

        switch (m_splitMode)
        {
        case SplitMode::Stacked:     title += L"上下分栏"; break;
        case SplitMode::PreviewOnly: title += L"仅预览"; break;
        case SplitMode::EditorOnly:  title += L"仅编辑"; break;
        case SplitMode::SideBySide:
        default:                     title += L"左右分栏"; break;
        }

        if (!m_activePair.valid())
        {
            title += L" · 未加载着色器";
        }
        else
        {
            title += L" · ";
            title += m_activePair.vertex.filename().wstring();
            title += L" + ";
            title += m_activePair.fragment.filename().wstring();
        }

        SetWindowTextW(m_window.handle(), title.c_str());
    }

    void App::handleCommand(WORD id, WORD notification)
    {
        switch (id)
        {
        case kMenuFileOpen:      onOpenShader(); break;
        case kMenuFileSave:      onSaveShader(false); break;
        case kMenuFileSaveAs:    onSaveShader(true); break;
        case kMenuFileExit:      onExit(); break;

        case kMenuEditFormat:          onFormatDocument(); break;
        case kMenuEditReloadHighlight: onReloadHighlightConfig(); break;

        case kMenuModelCube:      onModelCube(); break;
        case kMenuModelLoadObj:   onModelLoadObj(); break;
        case kMenuModelReset:     onModelReset(); break;

        case kMenuLightingReload: onReloadLighting(); break;

        case kMenuComputeImage:     onComputeExampleChanged(PreviewPanel::ComputeExample::ImageFilter); break;
        case kMenuComputeDisable:   onComputeExampleChanged(PreviewPanel::ComputeExample::None); break;
        case kMenuComputeParticles: onComputeExampleChanged(PreviewPanel::ComputeExample::Particles); break;
        case kMenuComputeFluid:     onComputeExampleChanged(PreviewPanel::ComputeExample::Fluid); break;

        case kMenuComputeFilterGray:     onComputeFilterChanged(ComputeImageFilter::Mode::Grayscale); break;
        case kMenuComputeFilterSobel:    onComputeFilterChanged(ComputeImageFilter::Mode::Sobel); break;
        case kMenuComputeFilterGaussian: onComputeFilterChanged(ComputeImageFilter::Mode::Gaussian); break;

        case kMenuLanguageGlsl:  onLanguageChanged(ShaderLanguage::Glsl); break;
        case kMenuLanguageHlsl:  onLanguageChanged(ShaderLanguage::Hlsl); break;

        case kMenuLayoutSideBySide: onSplitModeChanged(SplitMode::SideBySide); break;
        case kMenuLayoutStacked:    onSplitModeChanged(SplitMode::Stacked); break;
        case kMenuLayoutPreviewOnly: onSplitModeChanged(SplitMode::PreviewOnly); break;
        case kMenuLayoutEditorOnly:  onSplitModeChanged(SplitMode::EditorOnly); break;

        case kMenuHelpAbout:     onAbout(); break;

        case kMenuPanelMaterial: onInspectorModeChanged(InspectorMode::Material); break;
        case kMenuPanelLighting: onInspectorModeChanged(InspectorMode::Lighting); break;
        case kMenuPanelHidden:
            if (m_inspectorVisible)
            {
                onInspectorToggle();
            }
            break;

        default:
            // 面板控件（EDIT / BUTTON / CHECKBOX）也走 WM_COMMAND，统一在这里兜住
            onInspectorCommand(id, notification);
            break;
        }
    }

    void App::onOpenShader()
    {
        wchar_t buffer[MAX_PATH * 4] = {};

        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = m_window.handle();
        dialog.lpstrFilter = kShaderFileFilter;
        dialog.lpstrFile = buffer;
        dialog.nMaxFile = static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0]));
        dialog.lpstrDefExt = L"glsl";
        dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

        if (!GetOpenFileNameW(&dialog))
        {
            return;
        }

        const Path opened = Path(buffer);

        if (!pathExists(opened))
        {
            reportFailure("文件不存在：" + displayPath(opened));
            return;
        }

        m_language = ShaderCompiler::detectLanguage(opened);
        m_editingFile = opened;
        m_editor.setText(readTextFile(opened));
        m_editor.focus();

        const ShaderPair pair = selectShaderPair(m_language, stemOf(opened));

        if (pair.valid())
        {
            m_activePair = pair;
            updateMenuChecks();
            updateWindowTitle();
            compileActiveShaderSet();
        }
        else
        {
            m_activePair = ShaderPair{};
            updateMenuChecks();
            updateWindowTitle();
            reportFailure("未找到与 " + displayPath(opened) + " 同名的顶点/片段着色器，暂时无法编译");
        }
    }

    void App::onSaveShader(bool saveAs)
    {
        if (saveAs || m_editingFile.empty())
        {
            wchar_t buffer[MAX_PATH * 4] = {};

            if (!m_editingFile.empty())
            {
                const std::wstring existing = m_editingFile.wstring();
                wcsncpy_s(buffer, existing.c_str(), _TRUNCATE);
            }

            OPENFILENAMEW dialog{};
            dialog.lStructSize = sizeof(dialog);
            dialog.hwndOwner = m_window.handle();
            dialog.lpstrFilter = kShaderFileFilter;
            dialog.lpstrFile = buffer;
            dialog.nMaxFile = static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0]));
            dialog.lpstrDefExt = L"glsl";
            dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

            if (!GetSaveFileNameW(&dialog))
            {
                return;
            }

            m_editingFile = Path(buffer);
        }

        // Ctrl+S 保存流程：先按花括号层级重排缩进（4 空格），再落盘
        if (m_editor.formatIndentation())
        {
            logInfo("保存前自动格式化：按花括号层级以 4 空格重排缩进、清理行尾空白");
        }

        if (!m_editor.saveTo(m_editingFile))
        {
            reportFailure("保存失败：" + displayPath(m_editingFile));
            return;
        }

        updateMenuChecks();
        compileActiveShaderSet();
    }

    void App::onFormatDocument()
    {
        if (m_editor.formatIndentation())
        {
            setStatus("已按花括号层级重排缩进（4 空格）", true);
            logInfo("手动格式化：缩进按 4 空格重排完成");
        }
        else
        {
            setStatus("格式已是最新，无需调整缩进", true);
            logInfo("手动格式化：缩进无变化");
        }
    }

    void App::onReloadHighlightConfig()
    {
        m_editor.reloadHighlightConfig();

        const Path& configured = m_editor.highlightConfigPath();
        const std::string source = configured.empty() ? "内置默认配置" : displayPath(configured);

        char message[512] = {};
        std::snprintf(message,
                      sizeof(message),
                      "语法高亮配置已重新加载：%u 个关键字（来源：%s）",
                      static_cast<unsigned>(m_editor.highlightKeywordCount()),
                      source.c_str());

        setStatus(message, true);
        logInfo("%s", message);
    }

    void App::onLanguageChanged(ShaderLanguage language)
    {
        const std::wstring preferredStem = m_activePair.valid() ? stemOf(m_activePair.vertex) : std::wstring();

        m_language = language;
        updateMenuChecks();

        const ShaderPair pair = selectShaderPair(language, preferredStem);

        if (!pair.valid())
        {
            reportFailure(std::string("未找到 ") + ShaderCompiler::toString(language) +
                          " 着色器对（需要同名的 .vert.* 与 .frag.*）");
            updateWindowTitle();
            return;
        }

        m_activePair = pair;
        m_editingFile = pair.vertex;

        m_editor.setText(readTextFile(pair.vertex));
        m_editor.focus();

        updateMenuChecks();
        updateWindowTitle();
        compileActiveShaderSet();
    }

    void App::onSplitModeChanged(SplitMode mode)
    {
        m_splitMode = mode;
        m_dragging = false;

        refreshLayout();
        updateMenuChecks();
        updateWindowTitle();

        InvalidateRect(m_window.handle(), nullptr, TRUE);
    }

    // ---------------------------------------------------------------------------
    // 模型 / 光照
    //
    // 几何走「App 选数据 -> PreviewPanel 换缓冲」的路径：
    //   · 立方体由 ModelLoader 程序化生成（每面独立法线 + 不同颜色），
    //   · OBJ 只解析 v / vn / f，缺法线时用法线面片叉积兜底，
    //   · 两者都会被归一化到单位球，相机固定也能看见。
    // 光源不在代码里写死：每次加载都读 config\lighting.xml 覆盖 UBO 内容，
    // 于是「改配置文件 -> 菜单重新加载」就能看到明暗变化，不用重启进程。
    // ---------------------------------------------------------------------------
    bool App::applyDefaultMesh()
    {
        MeshData cube = makeCubeMesh();

        if (!m_preview.setMesh(cube))
        {
            reportFailure("立方体网格上传失败（顶点 / 索引缓冲分配失败）");
            return false;
        }

        m_meshLabel = L"立方体";
        m_meshSource.clear();
        updateMenuChecks();

        logInfo("预览模型：%s（%zu 顶点 / %zu 索引）",
                m_meshLabel.empty() ? "cube" : m_preview.mesh().name.c_str(),
                m_preview.mesh().vertices.size(),
                m_preview.mesh().indices.size());
        return true;
    }

    std::wstring App::describeMesh() const
    {
        std::wstring text = L"模型：";
        text += m_meshLabel;

        const MeshData& mesh = m_preview.mesh();
        text += L"（顶点 ";
        text += std::to_wstring(mesh.vertices.size());
        text += L"，索引 ";
        text += std::to_wstring(mesh.indices.size());
        text += L"）";
        return text;
    }

    void App::onModelCube()
    {
        if (!applyDefaultMesh())
        {
            return;
        }

        setStatus(toUtf8(describeMesh()) + "  已切换为程序化立方体", true);
    }

    void App::onModelLoadObj()
    {
        wchar_t buffer[MAX_PATH * 4] = {};

        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = m_window.handle();
        dialog.lpstrFilter = L"Wavefront OBJ (*.obj)\0*.obj\0所有文件 (*.*)\0*.*\0\0";
        dialog.lpstrFile = buffer;
        dialog.nMaxFile = static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0]));
        dialog.lpstrDefExt = L"obj";
        dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

        if (!GetOpenFileNameW(&dialog))
        {
            return;
        }

        const Path file = Path(buffer);

        MeshData mesh;
        std::string error;

        if (!loadObjMesh(file, mesh, error))
        {
            reportFailure("OBJ 加载失败：" + displayPath(file) + "：" + error);
            return;
        }

        if (!m_preview.setMesh(mesh))
        {
            reportFailure("OBJ 上传失败（顶点缓冲分配失败）：" + displayPath(file));
            return;
        }

        m_meshLabel = L"OBJ " + file.filename().wstring();
        m_meshSource = file;
        updateMenuChecks();

        logInfo("预览模型：%s（%zu 顶点 / %zu 索引）",
                displayPath(file).c_str(),
                mesh.vertices.size(),
                mesh.indices.size());

        setStatus(toUtf8(describeMesh()) + "  已加载 " + displayPath(file), true);
    }

    void App::onModelReset()
    {
        if (!applyDefaultMesh())
        {
            return;
        }

        setStatus(toUtf8(describeMesh()) + "  已重置为默认立方体", true);
    }

    void App::onReloadLighting()
    {
        loadLightingFromDisk(true);
    }

    bool App::loadLightingFromDisk(bool reportToStatus)
    {
        LightingSettings settings = defaultLightingSettings();

        const LightingLoad load = loadOrCreateDefaultLighting(settings);

        std::string source = "内置默认光源";

        if (load.loaded)
        {
            source = displayPath(settings.loadedFrom);
        }
        else if (load.createdDefault)
        {
            source = displayPath(settings.loadedFrom) + "（本次新建的默认配置）";
        }
        else
        {
            logWarning("未定位到 lighting.xml，预览区先使用内置默认光源");
        }

        m_lighting = settings;
        m_lightingPath = settings.loadedFrom;
        m_preview.setLighting(m_lighting);

        std::string message = "光源配置：";
        message += std::to_string(m_lighting.lightCount);
        message += " 个光源（来源：";
        message += source;
        message += "）";

        logInfo("%s", message.c_str());

        if (reportToStatus)
        {
            setStatus(message, load.loaded || load.createdDefault);
        }

        return load.loaded || load.createdDefault;
    }

    // ---------------------------------------------------------------------------
    // 材质配置（material.cfg）
    //
    // 只描述「用哪些贴图」这一件事，行式 key=value：
    //     albedo = D:\path\test_albedo.png
    //     normal = ...     orm = ...
    // 参数本身有面板可调，写进配置文件反而容易和面板不同步，所以故意不存。
    // 找不到文件是正常情况：三槽全用 1x1 默认纹理。
    // ---------------------------------------------------------------------------
    bool App::loadMaterialFromDisk(bool reportToStatus)
    {
        const Path exeDir = executableDirectory();

        std::vector<Path> candidates;
        candidates.push_back(exeDir / "config" / "material.cfg");
        candidates.push_back(exeDir / "material.cfg");
        candidates.push_back(exeDir / ".." / ".." / ".." / "config" / "material.cfg");
        candidates.push_back(std::filesystem::current_path() / "config" / "material.cfg");

        Path selected;
        for (const Path& candidate : candidates)
        {
            std::error_code ec;
            if (!std::filesystem::exists(candidate, ec))
            {
                continue;
            }

            selected = std::filesystem::weakly_canonical(candidate, ec);
            if (ec)
            {
                selected = candidate;
            }
            break;
        }

        if (selected.empty())
        {
            m_materialPath.clear();
            logInfo("未找到 material.cfg，三张贴图槽都使用 1x1 默认纹理");
            if (reportToStatus)
            {
                setStatus("未找到 material.cfg，贴图使用默认纹理", true);
            }
            return false;
        }

        const std::string raw = readTextFile(selected);
        if (raw.empty())
        {
            logWarning("材质配置为空或不可读：%s", displayPath(selected).c_str());
            if (reportToStatus)
            {
                setStatus("材质配置为空：" + displayPath(selected), false);
            }
            return false;
        }

        MaterialSettings settings = m_material;
        int assigned = 0;

        std::size_t begin = 0;
        while (begin <= raw.size())
        {
            const std::size_t end = raw.find('\n', begin);
            std::string line = raw.substr(begin, (end == std::string::npos) ? std::string::npos : end - begin);
            begin = (end == std::string::npos) ? raw.size() + 1 : end + 1;

            if (!line.empty() && line.back() == '\r')
            {
                line.pop_back();
            }

            const std::size_t firstNonSpace = line.find_first_not_of(" \t");
            if (firstNonSpace == std::string::npos || line[firstNonSpace] == '#')
            {
                continue;
            }

            const std::size_t equals = line.find('=', firstNonSpace);
            if (equals == std::string::npos)
            {
                continue;
            }

            std::string key = line.substr(firstNonSpace, equals - firstNonSpace);
            while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
            {
                key.pop_back();
            }

            std::string value = line.substr(equals + 1);
            const std::size_t valueBegin = value.find_first_not_of(" \t");
            value = (valueBegin == std::string::npos) ? std::string() : value.substr(valueBegin);
            while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
            {
                value.pop_back();
            }

            std::transform(key.begin(), key.end(), key.begin(),
                           [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });

            if (key == "albedo")
            {
                settings.albedoMap = value;
                ++assigned;
            }
            else if (key == "normal")
            {
                settings.normalMap = value;
                ++assigned;
            }
            else if (key == "orm")
            {
                settings.ormMap = value;
                ++assigned;
            }
            else
            {
                logWarning("material.cfg 里有不认识的键：%s", key.c_str());
            }
        }

        m_material = settings;
        m_materialPath = selected;
        m_preview.setMaterial(m_material);

        logInfo("材质配置：%s（%d 项贴图路径）", displayPath(selected).c_str(), assigned);
        logInfo("albedoMap=%s", m_material.albedoMap.c_str());
        logInfo("normalMap=%s", m_material.normalMap.c_str());
        logInfo("ormMap=%s", m_material.ormMap.c_str());

        if (reportToStatus)
        {
            setStatus("材质配置已加载：" + displayPath(selected), true);
        }
        return true;
    }

    void App::onAbout()
    {
        const std::wstring text =
            L"Kuga Shader Studio —— Vulkan 着色器学习编辑器\n"
            L"\n"
            L"界面：单个主窗口。左侧（上下分栏时是上方）是 Vulkan 预览区，"
            L"右侧是 shader 文本编辑区，中间分隔条可用鼠标拖动。\n"
            L"\n"
            L"热更新用法：\n"
            L"  1. 在编辑区修改 shader，Ctrl+S 保存，程序监听到改动后立即重编译；\n"
            L"  2. 编译成功则替换图形管线，失败时状态栏变红、预览保持上一次成功结果；\n"
            L"  3. 「语言」菜单在 GLSL / HLSL 之间切换，会同步切换当前着色器对并重编译；\n"
            L"  4. 「布局」菜单可在左右分栏 / 上下分栏 / 仅预览 / 仅编辑之间切换；\n"
            L"  5. 控制台窗口会打印每次编译的完整命令行与 glslc / dxc 的输出。\n"
            L"\n"
            L"着色器根目录：" ;

        std::wstring full = text + m_shaderRoot.wstring();

        MessageBoxW(m_window.handle(), full.c_str(), L"关于 Kuga Shader Studio", MB_OK | MB_ICONINFORMATION);
    }

    void App::onExit()
    {
        DestroyWindow(m_window.handle());
    }

    // ---------------------------------------------------------------------------
    // 布局
    // ---------------------------------------------------------------------------
    ViewLayout App::currentLayout() const
    {
        const HWND handle = m_window.handle();
        if (handle == nullptr)
        {
            return computeLayout(0, 0, m_splitMode, m_splitRatio, m_inspectorVisible);
        }

        RECT clientRect{};
        GetClientRect(handle, &clientRect);

        const std::int32_t width = static_cast<std::int32_t>(clientRect.right - clientRect.left);
        const std::int32_t height = static_cast<std::int32_t>(clientRect.bottom - clientRect.top);

        return computeLayout(width, height, m_splitMode, m_splitRatio, m_inspectorVisible);
    }

    void App::refreshLayout()
    {
        const ViewLayout viewLayout = currentLayout();
        m_editor.layout(viewLayout);
        syncPreviewHost(viewLayout);

        m_inspector.setVisible(m_inspectorVisible);
        if (viewLayout.inspector.empty())
        {
            m_inspector.layout(PanelRect{});
        }
        else
        {
            m_inspector.layout(viewLayout.inspector);
        }
    }

    bool App::createPreviewHost()
    {
        const HINSTANCE instance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(m_window.handle(), GWLP_HINSTANCE));

        if (!ensurePreviewHostClass(instance))
        {
            return false;
        }

        // 预览子窗口的鼠标消息靠这个指针回跳本对象
        g_previewOwner = this;

        const ViewLayout viewLayout = currentLayout();
        const std::int32_t width = std::max<std::int32_t>(viewLayout.preview.width, 1);
        const std::int32_t height = std::max<std::int32_t>(viewLayout.preview.height, 1);

        m_previewHost = ::CreateWindowExW(
            0,
            kPreviewHostClass,
            L"",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
            viewLayout.preview.x,
            viewLayout.preview.y,
            width,
            height,
            m_window.handle(),
            nullptr,
            instance,
            nullptr);

        return m_previewHost != nullptr;
    }

    void App::syncPreviewHost(const ViewLayout& viewLayout)
    {
        if (m_previewHost == nullptr)
        {
            return;
        }

        if (viewLayout.preview.empty())
        {
            ::ShowWindow(m_previewHost, SW_HIDE);
            return;
        }

        ::ShowWindow(m_previewHost, SW_SHOW);

        RECT hostRect{};
        ::GetWindowRect(m_previewHost, &hostRect);

        const std::int32_t currentWidth = hostRect.right - hostRect.left;
        const std::int32_t currentHeight = hostRect.bottom - hostRect.top;

        if (currentWidth == viewLayout.preview.width && currentHeight == viewLayout.preview.height)
        {
            // 尺寸没变（例如只切换了模式或拖动了分隔条另一端），只挪位置
            ::SetWindowPos(m_previewHost,
                           nullptr,
                           viewLayout.preview.x,
                           viewLayout.preview.y,
                           0,
                           0,
                           SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            return;
        }

        ::MoveWindow(m_previewHost,
                     viewLayout.preview.x,
                     viewLayout.preview.y,
                     viewLayout.preview.width,
                     viewLayout.preview.height,
                     TRUE);

        if (m_target.valid())
        {
            m_target.recreate(static_cast<std::uint32_t>(std::max<std::int32_t>(viewLayout.preview.width, 1)),
                              static_cast<std::uint32_t>(std::max<std::int32_t>(viewLayout.preview.height, 1)));
        }
    }

    POINT App::clientPoint(LPARAM lparam) const
    {
        POINT point{};
        point.x = GET_X_LPARAM(lparam);
        point.y = GET_Y_LPARAM(lparam);
        return point;
    }

    // ---------------------------------------------------------------------------
    // 消息
    // ---------------------------------------------------------------------------
    std::optional<LRESULT> App::handleMessage(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
    {
        // 编辑区先拿到控件级消息（深色背景刷、文字色），未处理再回到这里
        if (const std::optional<LRESULT> result = m_editor.handleMessage(window, message, wparam, lparam))
        {
            return result;
        }

        switch (message)
        {
        case WM_SIZE:
        {
            const std::uint32_t width = static_cast<std::uint32_t>(LOWORD(lparam));
            const std::uint32_t height = static_cast<std::uint32_t>(HIWORD(lparam));

            if (width == 0 || height == 0)
            {
                return static_cast<LRESULT>(0);
            }

            // 只剩一份 swapchain，且它跟随预览子窗口：
            // 窗口尺寸变化只需重算分区，交换链重建由 syncPreviewHost() 按预览区新尺寸触发
            refreshLayout();
            return static_cast<LRESULT>(0);
        }
        case WM_COMMAND:
        {
            handleCommand(LOWORD(wparam), HIWORD(wparam));
            return static_cast<LRESULT>(0);
        }
        case WM_INITMENUPOPUP:
        {
            updateMenuChecks();
            break;
        }
        case WM_SETCURSOR:
        {
            POINT cursor{};
            GetCursorPos(&cursor);
            ScreenToClient(m_window.handle(), &cursor);

            const ViewLayout viewLayout = currentLayout();
            if (viewLayout.containsSplitter(cursor.x, cursor.y))
            {
                const wchar_t* cursorId = (m_splitMode == SplitMode::Stacked) ? IDC_SIZENS : IDC_SIZEWE;
                SetCursor(LoadCursorW(nullptr, cursorId));
                return static_cast<LRESULT>(TRUE);
            }
            break;
        }
        case WM_LBUTTONDOWN:
        {
            const POINT point = clientPoint(lparam);
            const ViewLayout layout = currentLayout();

            // 流体注入优先于分栏拖动：只有点在预览区里才算注入
            if (m_computeExample == PreviewPanel::ComputeExample::Fluid &&
                layout.previewVisible() && !layout.preview.empty())
            {
                const PanelRect& preview = layout.preview;
                const bool inside = point.x >= preview.x && point.x < preview.x + preview.width &&
                                    point.y >= preview.y && point.y < preview.y + preview.height;
                if (inside && static_cast<float>(preview.width) > 0.0f &&
                    static_cast<float>(preview.height) > 0.0f)
                {
                    m_fluidDragging = true;
                    m_fluidLastX = std::clamp(static_cast<float>(point.x - preview.x) /
                                                 static_cast<float>(preview.width),
                                             0.0f, 1.0f);
                    m_fluidLastY = std::clamp(static_cast<float>(point.y - preview.y) /
                                                 static_cast<float>(preview.height),
                                             0.0f, 1.0f);

                    m_preview.setFluidPointer(m_fluidLastX, m_fluidLastY, true, 0.0f, 0.0f);
                    SetCapture(m_window.handle());

                    if (!m_fluidPressLogged)
                    {
                        m_fluidPressLogged = true;
                        logInfo("流体注入已开始：鼠标左键在预览区拖动，注入位置 (%.2f, %.2f)，"
                                "速度增量按帧间位移 × 1.2 缩放",
                                m_fluidLastX, m_fluidLastY);
                    }

                    return static_cast<LRESULT>(0);
                }
            }

            if (layout.containsSplitter(point.x, point.y))
            {
                m_dragging = true;
                SetCapture(m_window.handle());
            }
            return static_cast<LRESULT>(0);
        }
        case WM_MOUSEMOVE:
        {
            if (m_fluidDragging)
            {
                const POINT point = clientPoint(lparam);
                const ViewLayout layout = currentLayout();
                if (layout.previewVisible() && !layout.preview.empty() &&
                    layout.preview.width > 0 && layout.preview.height > 0)
                {
                    const PanelRect& preview = layout.preview;
                    const float normalizedX = std::clamp(static_cast<float>(point.x - preview.x) /
                                                             static_cast<float>(preview.width),
                                                         0.0f, 1.0f);
                    const float normalizedY = std::clamp(static_cast<float>(point.y - preview.y) /
                                                             static_cast<float>(preview.height),
                                                         0.0f, 1.0f);

                    // 位移直接当速度增量：拖得越快，注入的速度越大
                    m_preview.setFluidPointer(normalizedX,
                                              normalizedY,
                                              true,
                                              normalizedX - m_fluidLastX,
                                              normalizedY - m_fluidLastY);

                    m_fluidLastX = normalizedX;
                    m_fluidLastY = normalizedY;
                }
                return static_cast<LRESULT>(0);
            }

            if (!m_dragging)
            {
                break;
            }

            const POINT point = clientPoint(lparam);

            RECT clientRect{};
            GetClientRect(m_window.handle(), &clientRect);

            const std::int32_t width = clientRect.right - clientRect.left;
            const std::int32_t height = clientRect.bottom - clientRect.top;

            if (m_splitMode == SplitMode::Stacked)
            {
                const float available = static_cast<float>(height - kStatusBarHeight - kSplitterSize);
                if (available > 1.0f)
                {
                    m_splitRatio = std::clamp(static_cast<float>(point.y) / available, kSplitRatioMin, kSplitRatioMax);
                }
            }
            else
            {
                const float available = static_cast<float>(width - kSplitterSize);
                if (available > 1.0f)
                {
                    m_splitRatio = std::clamp(static_cast<float>(point.x) / available, kSplitRatioMin, kSplitRatioMax);
                }
            }

            refreshLayout();
            return static_cast<LRESULT>(0);
        }
        case WM_LBUTTONUP:
        {
            if (m_fluidDragging)
            {
                m_fluidDragging = false;
                m_preview.setFluidPointer(m_fluidLastX, m_fluidLastY, false, 0.0f, 0.0f);
                ReleaseCapture();
                logInfo("流体注入结束：最后注入位置 (%.2f, %.2f)，染料继续平流并扩散",
                        m_fluidLastX, m_fluidLastY);
                return static_cast<LRESULT>(0);
            }

            if (m_dragging)
            {
                m_dragging = false;
                ReleaseCapture();
            }
            return static_cast<LRESULT>(0);
        }
        case WM_CAPTURECHANGED:
        {
            m_dragging = false;
            break;
        }
        case WM_ERASEBKGND:
            return static_cast<LRESULT>(1);
        case WM_PAINT:
        {
            PAINTSTRUCT paint{};
            HDC deviceContext = BeginPaint(m_window.handle(), &paint);
            if (deviceContext != nullptr)
            {
                RECT clientRect{};
                GetClientRect(m_window.handle(), &clientRect);
                FillRect(deviceContext, &clientRect, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            }
            EndPaint(m_window.handle(), &paint);
            return static_cast<LRESULT>(0);
        }
        case WM_CLOSE:
        {
            DestroyWindow(m_window.handle());
            return static_cast<LRESULT>(0);
        }
        case WM_DESTROY:
        {
            m_running = false;
            PostQuitMessage(0);
            return static_cast<LRESULT>(0);
        }
        default:
            break;
        }

        return std::nullopt;
    }

    void App::pumpMessages()
    {
        MSG message{};
        const HWND handle = m_window.handle();

        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.message == WM_QUIT)
            {
                m_running = false;
                continue;
            }

            if (handle != nullptr && m_accelerators != nullptr &&
                TranslateAcceleratorW(handle, m_accelerators, &message) != 0)
            {
                continue;
            }

            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    // ---------------------------------------------------------------------------
    // 主循环
    // ---------------------------------------------------------------------------
    namespace
    {
        bool viewKeyDown(int virtualKey)
        {
            return (::GetAsyncKeyState(virtualKey) & 0x8000) != 0;
        }

        // 焦点在编辑区（RichEdit / 老 EDIT）时，WASD 一律当文字，不动世界视角
        bool editorOwnsFocus()
        {
            const HWND focus = ::GetFocus();
            if (focus == nullptr)
            {
                return false;
            }

            wchar_t className[64] = {};
            if (::GetClassNameW(focus, className, 64) <= 0)
            {
                return false;
            }

            return ::lstrcmpiW(className, L"RICHEDIT50W") == 0 || ::lstrcmpiW(className, L"Edit") == 0;
        }

        std::string floatText(float value)
        {
            return std::to_string(static_cast<double>(value));
        }
    }

    void App::updateViewNavigation(float deltaSeconds)
    {
        if (!m_initialized || deltaSeconds <= 0.0f)
        {
            return;
        }

        if (::GetForegroundWindow() != m_window.handle())
        {
            return;
        }

        if (editorOwnsFocus())
        {
            return;
        }

        constexpr float kWorldDegreesPerSecond = 110.0f;
        const float step = kWorldDegreesPerSecond * deltaSeconds;

        float yawDegrees = 0.0f;
        float pitchDegrees = 0.0f;

        if (viewKeyDown('A')) { yawDegrees -= step; }
        if (viewKeyDown('D')) { yawDegrees += step; }
        if (viewKeyDown('W')) { pitchDegrees += step; }
        if (viewKeyDown('S')) { pitchDegrees -= step; }

        if (yawDegrees != 0.0f || pitchDegrees != 0.0f)
        {
            m_preview.orbitWorld(yawDegrees, pitchDegrees);
        }
    }

    bool App::saveLightingToDisk()
    {
        Path target = m_lightingPath;
        if (target.empty())
        {
            target = L"lighting.xml";
        }

        std::string xml;
        xml.reserve(2048);
        xml += "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n";
        xml += "<lighting>\n";
        xml += "  <ambient r=\"" + floatText(m_lighting.ambient[0]) +
               "\" g=\"" + floatText(m_lighting.ambient[1]) +
               "\" b=\"" + floatText(m_lighting.ambient[2]) + "\" />\n";

        const int count = std::clamp(m_lighting.lightCount, 0,
                                     static_cast<int>(m_lighting.lights.size()));
        for (int index = 0; index < count; ++index)
        {
            const LightSource& light = m_lighting.lights[static_cast<std::size_t>(index)];
            if (light.type == LightSource::Type::Directional)
            {
                xml += "  <light type=\"directional\" dirX=\"" + floatText(light.direction[0]) +
                       "\" dirY=\"" + floatText(light.direction[1]) +
                       "\" dirZ=\"" + floatText(light.direction[2]) + "\"";
            }
            else
            {
                xml += "  <light type=\"point\" x=\"" + floatText(light.position[0]) +
                       "\" y=\"" + floatText(light.position[1]) +
                       "\" z=\"" + floatText(light.position[2]) + "\"";
            }

            xml += " r=\"" + floatText(light.color[0]) +
                   "\" g=\"" + floatText(light.color[1]) +
                   "\" b=\"" + floatText(light.color[2]) +
                   "\" intensity=\"" + floatText(light.intensity) + "\"";

            if (light.type != LightSource::Type::Directional)
            {
                xml += " range=\"" + floatText(light.range) + "\"";
            }

            xml += " />\n";
        }

        xml += "</lighting>\n";

        HANDLE file = ::CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            logError("保存 lighting.xml 失败：%s", target.string().c_str());
            setStatus("保存光照配置失败：文件不可写", true);
            return false;
        }

        DWORD written = 0;
        const BOOL ok = ::WriteFile(file, xml.data(), static_cast<DWORD>(xml.size()), &written, nullptr);
        ::CloseHandle(file);

        if (!ok || written != xml.size())
        {
            logError("保存 lighting.xml 只写入 %lu 字节", static_cast<unsigned long>(written));
            setStatus("保存光照配置失败：写入不完整", true);
            return false;
        }

        m_lightingPath = target;
        logInfo("光照配置已保存到 %s（%lu 字节）", target.string().c_str(),
                static_cast<unsigned long>(written));
        setStatus("光照配置已保存到 lighting.xml", true);
        return true;
    }

    void App::run()
    {
        if (!m_initialized)
        {
            return;
        }

        auto previous = std::chrono::steady_clock::now();

        while (m_running && m_window.handle() != nullptr)
        {
            pumpMessages();
            if (!m_running)
            {
                break;
            }

            processShaderChanges();

            const auto now = std::chrono::steady_clock::now();
            float delta = std::chrono::duration<float>(now - previous).count();
            previous = now;

            if (!(delta > 0.0f))
            {
                delta = 0.016f;
            }
            delta = std::min(delta, 0.1f);

            // 世界视角与模型分离：WASD 只动 view 的方位角 / 俯仰角，光源留在世界空间
            updateViewNavigation(delta);
            renderFrame(delta);

            Sleep(1);
        }
    }

    void App::renderFrame(float deltaSeconds)
    {
        if (!m_target.valid())
        {
            return;
        }

        const vk::RenderPass renderPass = m_target.renderPass();
        if (!renderPass)
        {
            return;
        }

        const ViewLayout viewLayout = currentLayout();

        // 交换链重建会导致 renderPass 更换，这里比对句柄并重建管线
        m_preview.update(renderPass, m_target.extent());

        const vk::ClearValue clearValue = vk::ClearColorValue(std::array<float, 4>{ 0.07f, 0.08f, 0.10f, 1.0f });

        m_target.renderFrame(
            [this, viewLayout, deltaSeconds](vk::CommandBuffer commandBuffer, vk::Extent2D)
            {
                if (!viewLayout.previewVisible())
                {
                    return;
                }

                // 这一段跑在 renderPass 之外：dispatch 只允许在这里录制
                // （VUID-vkCmdDispatch-renderpass），绘制留给下面的 record 回调。
                m_preview.recordCompute(commandBuffer, deltaSeconds);
            },
            [this, viewLayout, deltaSeconds](vk::CommandBuffer commandBuffer, vk::Extent2D)
            {
                if (!viewLayout.previewVisible())
                {
                    return;
                }

                // 渲染目标是预览子窗口，viewport / scissor 用本地坐标 (0,0,w,h)
                const vk::Extent2D previewExtent = m_target.extent();
                m_preview.record(commandBuffer,
                                 PanelRect{ 0,
                                            0,
                                            static_cast<std::int32_t>(previewExtent.width),
                                            static_cast<std::int32_t>(previewExtent.height) },
                                 deltaSeconds);
            },
            clearValue);
    }

    // ---------------------------------------------------------------------------
    // shader
    // ---------------------------------------------------------------------------
    void App::collectShaderPairs(std::vector<ShaderPair>& pairs) const
    {
        pairs.clear();

        std::vector<Path> files;
        try
        {
            files = listShaderFiles(m_shaderRoot);
        }
        catch (const std::exception& error)
        {
            logError("枚举 shader 文件失败：%s", error.what());
            return;
        }

        struct Entry
        {
            Path vertex;
            Path fragment;
        };

        std::map<Path, Entry> grouped;

        for (const Path& file : files)
        {
            const std::wstring filename = file.filename().wstring();
            const std::size_t dot = filename.find(L'.');
            if (dot == std::wstring::npos || dot == 0)
            {
                continue;
            }

            const std::wstring base = filename.substr(0, dot);
            const std::wstring remainder = filename.substr(dot + 1);

            // display.* 是 Compute 示例专用的全屏显示着色器，不是可编辑的 PBR 着色器对。
            // 不过滤的话 selectShaderPair「取最新」会把默认 PBR 管线换成 display，
            // 预览区直接黑屏。
            if (base == L"display")
            {
                continue;
            }

            const bool isVertex = remainder.rfind(L"vert", 0) == 0;
            const bool isFragment = remainder.rfind(L"frag", 0) == 0;

            if (!isVertex && !isFragment)
            {
                continue;
            }

            Entry& entry = grouped[file.parent_path() / base];
            if (isVertex)
            {
                entry.vertex = file;
            }
            else
            {
                entry.fragment = file;
            }
        }

        for (const auto& item : grouped)
        {
            const Entry& entry = item.second;
            if (entry.vertex.empty() || entry.fragment.empty())
            {
                continue;
            }

            ShaderPair pair;
            pair.language = ShaderCompiler::detectLanguage(entry.vertex);
            pair.vertex = entry.vertex;
            pair.fragment = entry.fragment;
            pairs.push_back(pair);
        }
    }

    App::ShaderPair App::selectShaderPair(ShaderLanguage language, const std::wstring& preferredStem) const
    {
        std::vector<ShaderPair> pairs;
        collectShaderPairs(pairs);

        std::vector<ShaderPair> candidates;
        for (const ShaderPair& pair : pairs)
        {
            if (pair.language == language)
            {
                candidates.push_back(pair);
            }
        }

        if (candidates.empty())
        {
            return ShaderPair{};
        }

        // 没有指定偏好时优先 base 对：预览区的 PBR 管线固定消费 position/normal/color/texcoord，
        // 换用 particles 之类的示例着色器会与管线布局失配（校验层 07988 / OutputNotConsumed）。
        if (preferredStem.empty())
        {
            for (const ShaderPair& pair : candidates)
            {
                if (stemOf(pair.vertex) == L"base")
                {
                    return pair;
                }
            }
        }

        if (!preferredStem.empty())
        {
            for (const ShaderPair& pair : candidates)
            {
                if (stemOf(pair.vertex) == preferredStem)
                {
                    return pair;
                }
            }
        }

        ShaderPair best = candidates.front();
        auto bestTime = std::max(lastWriteTime(best.vertex), lastWriteTime(best.fragment));

        for (const ShaderPair& pair : candidates)
        {
            const auto time = std::max(lastWriteTime(pair.vertex), lastWriteTime(pair.fragment));
            if (time > bestTime)
            {
                best = pair;
                bestTime = time;
            }
        }

        return best;
    }

    std::wstring App::stemOf(const Path& filePath)
    {
        // base.vert.glsl -> base.vert -> base
        return filePath.stem().stem().wstring();
    }

    bool App::compileActiveShaderSet()
    {
        if (!m_activePair.valid())
        {
            reportFailure("当前没有可编译的着色器对");
            return false;
        }

        const std::wstring stem = stemOf(m_activePair.vertex);
        const std::wstring tag = (m_activePair.language == ShaderLanguage::Glsl) ? L"glsl" : L"hlsl";

        const Path vertexSpirv = m_spirvDirectory / (stem + L"." + tag + L".vert.spv");
        const Path fragmentSpirv = m_spirvDirectory / (stem + L"." + tag + L".frag.spv");
        const Path geometrySource = findGeometryCompanion(m_activePair.vertex);
        const Path geometrySpirv = m_spirvDirectory / (stem + L"." + tag + L".geom.spv");

        if (!geometrySource.empty())
        {
            logInfo("检测到几何着色器：%s", displayPath(geometrySource).c_str());
        }

        const ShaderCompileResult vertexResult = m_compiler.compile(m_activePair.vertex,
                                                                   ShaderStage::Vertex,
                                                                   m_activePair.language,
                                                                   vertexSpirv);

        if (!vertexResult.success)
        {
            reportFailure("顶点编译失败：" + vertexResult.message);
            return false;
        }

        const ShaderCompileResult fragmentResult = m_compiler.compile(m_activePair.fragment,
                                                                     ShaderStage::Fragment,
                                                                     m_activePair.language,
                                                                     fragmentSpirv);

        if (!fragmentResult.success)
        {
            reportFailure("片段编译失败：" + fragmentResult.message);
            return false;
        }

        std::vector<std::uint32_t> vertexCode;
        std::vector<std::uint32_t> fragmentCode;
        std::vector<std::uint32_t> geometryCode;

        if (!readSpirv(vertexSpirv, vertexCode) || !readSpirv(fragmentSpirv, fragmentCode))
        {
            reportFailure("SPIR-V 读取失败：" + displayPath(vertexSpirv));
            return false;
        }

        // 几何阶段是可选的：有配对 .geom 文件才编译启用的，没有就保持两段管线
        if (!geometrySource.empty())
        {
            const ShaderCompileResult geometryResult = m_compiler.compile(geometrySource,
                                                                         ShaderStage::Geometry,
                                                                         m_activePair.language,
                                                                         geometrySpirv);

            if (!geometryResult.success)
            {
                reportFailure("几何着色器编译失败：" + geometryResult.message);
                return false;
            }

            if (!readSpirv(geometrySpirv, geometryCode))
            {
                reportFailure("SPIR-V 读取失败：" + displayPath(geometrySpirv));
                return false;
            }
        }

        logInfo("编译完成：%s（顶点 %u 字 / 几何 %u 字 / 片段 %u 字）",
                describeActivePair().c_str(),
                static_cast<unsigned>(vertexCode.size()),
                static_cast<unsigned>(geometryCode.size()),
                static_cast<unsigned>(fragmentCode.size()));

        const bool geometryEnabled = !geometryCode.empty();

        m_preview.setShaders(std::move(vertexCode),
                             std::move(fragmentCode),
                             std::move(geometryCode),
                             describeActivePair());

        std::string status = describeActivePair();
        status += geometryEnabled ? "（含几何阶段）" : "";
        status += "  编译通过，已交给预览区";

        setStatus(status, true);
        updateWindowTitle();

        // Compute 示例与 PBR 着色器互不影响：这里顺带刷新一次 compute 侧代码，
        // 失败只告警（PreviewPanel 会保留旧管线继续跑），不能把 PBR 编译结果也判成失败。
        if (m_computeExample != PreviewPanel::ComputeExample::None || !m_computeShaderReady)
        {
            compileComputeShaderSet();
        }

        return true;
    }

    bool App::compileComputeShaderSet()
    {
        if (m_shaderRoot.empty() || m_spirvDirectory.empty())
        {
            logWarning("Compute 着色器编译跳过：shader 根目录 / SPIR-V 目录尚未就绪");
            return false;
        }

        // 目录约定：shaders/glsl/*.comp.glsl、shaders/hlsl/*.comp.hlsl
        // 显示侧与 compute 侧都跟随当前语言（与 语言 菜单一致），保证「GLSL / HLSL 等价」。
        const std::wstring languageTag = (m_language == ShaderLanguage::Glsl) ? L"glsl" : L"hlsl";
        const std::wstring extension = (m_language == ShaderLanguage::Glsl) ? L".glsl" : L".hlsl";
        const Path languageRoot = m_shaderRoot / languageTag;

        if (!std::filesystem::is_directory(languageRoot))
        {
            logWarning("Compute 着色器目录不存在：%s（预览继续走 PBR）", displayPath(languageRoot).c_str());
            return false;
        }

        const Path displayVertex = languageRoot / (L"display.vert" + extension);
        const Path displayFragment = languageRoot / (L"display.frag" + extension);
        const Path imageFilterSource = languageRoot / (L"image_filter.comp" + extension);

        auto compileInto = [&](const Path& source, ShaderStage stage, const std::wstring& spirvName,
                               std::vector<std::uint32_t>& code) -> bool
        {
            if (!pathExists(source))
            {
                logWarning("着色器缺失：%s", displayPath(source).c_str());
                return false;
            }

            const Path spirv = m_spirvDirectory / spirvName;
            const ShaderCompileResult result = m_compiler.compile(source, stage, m_language, spirv);
            if (!result.success)
            {
                logWarning("着色器编译失败（%s）：%s", displayPath(source).c_str(), result.message.c_str());
                return false;
            }

            if (!readSpirv(spirv, code))
            {
                logWarning("SPIR-V 读取失败：%s", displayPath(spirv).c_str());
                return false;
            }

            return true;
        };

        std::vector<std::uint32_t> displayVertexCode;
        std::vector<std::uint32_t> displayFragmentCode;

        const std::wstring vertexSpirvName = L"display.vert." + languageTag + L".spv";
        const std::wstring fragmentSpirvName = L"display.frag." + languageTag + L".spv";

        if (!compileInto(displayVertex, ShaderStage::Vertex, vertexSpirvName, displayVertexCode) ||
            !compileInto(displayFragment, ShaderStage::Fragment, fragmentSpirvName, displayFragmentCode))
        {
            // 失败不改动 PreviewPanel 里已有的 display 代码，旧管线继续可用
            logWarning("Compute 显示着色器未就绪，沿用上一次的显示管线");
            return false;
        }

        std::string description = ShaderCompiler::toString(m_language);
        description += " · 全屏三角形 + 采样 compute storage image";

        const std::size_t displayVertexWords = displayVertexCode.size();
        const std::size_t displayFragmentWords = displayFragmentCode.size();

        m_preview.setDisplayShaders(std::move(displayVertexCode), std::move(displayFragmentCode), description);
        m_computeShaderReady = true;
        logInfo("Compute 显示着色器已加载：display.vert%s / display.frag%s（%u 字 / %u 字）",
                toUtf8(extension).c_str(),
                toUtf8(extension).c_str(),
                static_cast<unsigned>(displayVertexWords),
                static_cast<unsigned>(displayFragmentWords));

        if (m_computeExample == PreviewPanel::ComputeExample::ImageFilter)
        {
            std::vector<std::uint32_t> filterCode;
            const std::wstring filterSpirvName = L"image_filter.comp." + languageTag + L".spv";

            if (!compileInto(imageFilterSource, ShaderStage::Compute, filterSpirvName, filterCode))
            {
                logWarning("图像处理 compute 着色器未就绪，保留旧 compute 管线");
                return false;
            }

            const std::size_t wordCount = filterCode.size();
            m_preview.setImageFilterShader(std::move(filterCode));

            logInfo("图像处理 compute 着色器已加载：image_filter.comp%s（%u 字）· local_size 由着色器决定，"
                    "dispatch 尺寸 = ceil(贴图宽高 / local_size)",
                    toUtf8(extension).c_str(),
                    static_cast<unsigned>(wordCount));
        }

        if (m_computeExample == PreviewPanel::ComputeExample::Particles)
        {
            const Path particleCompute = languageRoot / (L"particles.comp" + extension);
            const Path particleVertex = languageRoot / (L"particles.vert" + extension);
            const Path particleFragment = languageRoot / (L"particles.frag" + extension);

            std::vector<std::uint32_t> computeCode;
            std::vector<std::uint32_t> vertexCode;
            std::vector<std::uint32_t> fragmentCode;

            const std::wstring computeSpirvName = L"particles.comp." + languageTag + L".spv";
            const std::wstring vertexSpirvName = L"particles.vert." + languageTag + L".spv";
            const std::wstring fragmentSpirvName = L"particles.frag." + languageTag + L".spv";

            if (!compileInto(particleCompute, ShaderStage::Compute, computeSpirvName, computeCode) ||
                !compileInto(particleVertex, ShaderStage::Vertex, vertexSpirvName, vertexCode) ||
                !compileInto(particleFragment, ShaderStage::Fragment, fragmentSpirvName, fragmentCode))
            {
                logWarning("粒子着色器未就绪，保留上一版粒子管线（画面继续用旧 SPIR-V）");
                return false;
            }

            const std::size_t computeWords = computeCode.size();
            const std::size_t drawWords = vertexCode.size() + fragmentCode.size();

            m_preview.setParticleShaders(std::move(computeCode),
                                        std::move(vertexCode),
                                        std::move(fragmentCode));

            logInfo("粒子着色器已加载：particles.comp（%u 字）/ particles.vert + .frag（%u 字）· "
                    "%u 个粒子，local_size 256 → dispatch %u×1×1",
                    static_cast<unsigned>(computeWords),
                    static_cast<unsigned>(drawWords),
                    m_preview.particles().particleCount(),
                    (m_preview.particles().particleCount() + 255u) / 256u);
        }

        if (m_computeExample == PreviewPanel::ComputeExample::Fluid)
        {
            const Path fluidCompute = languageRoot / (L"fluid.comp" + extension);

            std::vector<std::uint32_t> fluidCode;
            const std::wstring fluidSpirvName = L"fluid.comp." + languageTag + L".spv";

            if (!compileInto(fluidCompute, ShaderStage::Compute, fluidSpirvName, fluidCode))
            {
                logWarning("流体着色器未就绪，保留上一版流体管线（画面继续用旧 SPIR-V）");
                return false;
            }

            const std::size_t wordCount = fluidCode.size();
            const std::uint32_t grid = m_preview.fluid().gridSize();
            const std::uint32_t groups = (grid + 15u) / 16u;

            m_preview.setFluidShader(std::move(fluidCode));

            logInfo("流体着色器已加载：fluid.comp%s（%u 字）· 网格 %u×%u，"
                    "local_size 16×16 → dispatch %u×%u，每帧 9 个 pass",
                    toUtf8(extension).c_str(),
                    static_cast<unsigned>(wordCount),
                    grid, grid, groups, groups);
        }

        return true;
    }

    void App::onComputeExampleChanged(PreviewPanel::ComputeExample example)
    {
        if (m_computeExample == example)
        {
            refreshComputeState("Compute 示例未变化");
            return;
        }

        m_computeExample = example;
        m_preview.setComputeExample(example);

        // 图像处理的输入就是材质 albedo：还没选贴图时自动挂一张工程自带的 UV 网格图，
        // 否则 compute 分支会一直因为"没有输入"退回 PBR。
        if (example == PreviewPanel::ComputeExample::ImageFilter && m_material.albedoMap.empty())
        {
            const Path exeDir = executableDirectory();
            const Path projectRoot = exeDir.parent_path().parent_path().parent_path();
            const Path defaults[] = { projectRoot / L"assets" / L"textures" / L"albedo_uvgrid.png",
                                      exeDir / L"assets" / L"textures" / L"albedo_uvgrid.png" };
            for (const Path& candidate : defaults)
            {
                std::error_code code;
                if (std::filesystem::is_regular_file(candidate, code) && !code)
                {
                    applyTexturePath(TextureSlot::Albedo, toUtf8(candidate.wstring()),
                                     "图像处理默认输入贴图");
                    break;
                }
            }
        }

        // 流体：默认指针停在中心且不注入，避免刚切过来就在画面中间喷一团
        if (example == PreviewPanel::ComputeExample::Fluid)
        {
            m_fluidDragging = false;
            m_fluidPressLogged = false;
            m_fluidLastX = 0.5f;
            m_fluidLastY = 0.5f;
            m_preview.setFluidPointer(0.5f, 0.5f, false, 0.0f, 0.0f);
        }

        // 切到示例时确保 compute 侧代码是最新的（改过 .comp 又没保存主 shader 时也能生效）
        if (example != PreviewPanel::ComputeExample::None)
        {
            compileComputeShaderSet();
        }

        refreshComputeState("切换 Compute 示例");

        if (example == PreviewPanel::ComputeExample::None)
        {
            setStatus("已禁用 Compute，预览区回到 PBR", true);
        }
    }

    void App::onComputeFilterChanged(ComputeImageFilter::Mode mode)
    {
        ComputeImageFilter& filter = m_preview.imageFilter();
        if (filter.mode() == mode)
        {
            refreshComputeState("滤波未变化");
            return;
        }

        filter.setMode(mode);

        // 只改 push_constant 里的 mode，不重建任何资源：descriptor / pipeline / 输出图都复用
        logInfo("图像处理滤波切换：%s（mode=%d，sigma=%.2f，不重建资源）",
                filter.modeName(),
                static_cast<int>(mode),
                static_cast<double>(filter.sigma()));

        refreshComputeState("滤波切换");
    }

    void App::refreshComputeState(const char* reason)
    {
        updateMenuChecks();

        std::string text;
        if (m_computeExample == PreviewPanel::ComputeExample::None)
        {
            text = "Compute 已禁用，预览区走 PBR";
        }
        else if (m_computeExample == PreviewPanel::ComputeExample::ImageFilter)
        {
            text = "Compute 模式：图像处理（";
            text += m_preview.imageFilter().modeName();

            if (!m_computeShaderReady)
            {
                text += "）显示着色器未就绪";
            }
            else if (!m_preview.imageFilter().pipelineReady())
            {
                text += "）compute 管线等待中";
            }
            else
            {
                text += "）compute 管线就绪";
            }
        }
        else if (m_computeExample == PreviewPanel::ComputeExample::Particles)
        {
            const ComputeParticles& particles = m_preview.particles();
            text = "Compute 模式：粒子火焰（";
            text += std::to_string(particles.particleCount());
            text += particles.graphicsReady() ? " 个粒子，compute + 绘制双管线就绪"
                                              : " 个粒子，绘制管线等待中";
            text += "）";
        }
        else if (m_computeExample == PreviewPanel::ComputeExample::Fluid)
        {
            text = "Compute 模式：流体模拟（512×512 网格，左键拖动注入染料）";
        }
        else
        {
            text = "Compute 模式：未知示例";
        }

        if (reason != nullptr && *reason != '\0')
        {
            logInfo("%s → %s", reason, text.c_str());
        }
        else
        {
            logInfo("%s", text.c_str());
        }
    }

    void App::processShaderChanges()
    {
        const std::vector<Path> changes = m_watcher.takeChanges();

        if (changes.empty())
        {
            return;
        }

        logInfo("检测到 %u 个 shader 文件变更，触发热重编译", static_cast<unsigned>(changes.size()));

        // .comp 走 compute 侧的编译入口，别拿它去重建 graphics 管线
        bool computeChanged = false;
        bool graphicsChanged = false;

        for (const Path& change : changes)
        {
            logInfo("  变更：%s", displayPath(change).c_str());

            const std::wstring name = change.filename().wstring();
            if (name.find(L".comp.") != std::wstring::npos || name.find(L".compute.") != std::wstring::npos)
            {
                computeChanged = true;
            }
            else
            {
                graphicsChanged = true;
            }
        }

        if (graphicsChanged)
        {
            compileActiveShaderSet();
        }

        if (computeChanged)
        {
            if (m_computeExample == PreviewPanel::ComputeExample::None)
            {
                logInfo("compute 着色器有变更，但当前未启用 Compute 示例，切到示例时再编译");
            }
            else
            {
                // 这里就是 compute 热更新的落点：重编 + 重建 compute pipeline，
                // 编不过时 compute 侧自己保留旧管线，画面不中断
                logInfo("compute 着色器变更，触发 compute 热重编译");
                compileComputeShaderSet();
                refreshComputeState("compute 着色器热更新");
            }
        }
    }

    void App::reportFailure(const std::string& message)
    {
        logError("%s", message.c_str());
        setStatus(message, false);
    }

    std::string App::describeActivePair() const
    {
        if (!m_activePair.valid())
        {
            return "尚未选择着色器对";
        }

        std::string description = ShaderCompiler::toString(m_activePair.language);
        description += " · ";
        description += toUtf8(m_activePair.vertex.filename().wstring());
        description += " + ";
        description += toUtf8(m_activePair.fragment.filename().wstring());
        return description;
    }

    void App::setStatus(const std::string& text, bool success)
    {
        // 底部提示条已移除，状态信息只落日志，界面不再有那条灰字
        if (success)
        {
            logInfo("%s", text.c_str());
        }
        else
        {
            logWarning("%s", text.c_str());
        }
    }

    // ---------------------------------------------------------------------------
    // 属性面板
    // ---------------------------------------------------------------------------
    void App::onInspectorModeChanged(InspectorMode mode)
    {
        // 互斥：切到哪一组就只显示哪一组
        m_inspectorMode = mode;
        m_inspectorVisible = true;
        m_inspector.setVisible(true);
        m_inspector.setMode(mode);
        syncInspectorFromState();
        refreshLayout();
        updateMenuChecks();

        switch (mode)
        {
        case InspectorMode::Material: setStatus("属性面板：材质", true); break;
        case InspectorMode::Lighting: setStatus("属性面板：光照", true); break;
        case InspectorMode::Model:    setStatus("属性面板：模型", true); break;
        }
    }

    void App::onInspectorToggle()
    {
        m_inspectorVisible = !m_inspectorVisible;
        m_inspector.setVisible(m_inspectorVisible);
        refreshLayout();
        updateMenuChecks();
    }

    void App::syncInspectorFromState()
    {
        // 控件被程序写值时会发 EN_CHANGE，先压住回读，写完再放开
        m_syncingInspector = true;
        m_inspector.loadMaterial(m_material);
        m_inspector.loadLighting(m_lighting);
        m_inspector.loadModelView(m_modelView);
        m_inspector.setModelSummary(describeMesh());

        m_inspector.setTexturePath(TextureSlot::Albedo, m_material.albedoMap);
        m_inspector.setTexturePath(TextureSlot::Normal, m_material.normalMap);
        m_inspector.setTexturePath(TextureSlot::Orm, m_material.ormMap);
        m_syncingInspector = false;
        syncTexturePanelStatus();
    }

    void App::syncTexturePanelStatus()
    {
        // 渲染侧状态（GPU 上的真实尺寸 / 是否回落到默认纹理）只能从预览器拿到，
        // 与「文件是否存在」是两件事：文件存在但解码失败时这里会显示失败原因。
        const auto statusOf = [this](std::size_t slot) -> std::wstring
        {
            const std::string& utf8Status = m_preview.textureStatus(slot);
            if (utf8Status.empty())
            {
                return std::wstring();
            }

            const int length = ::MultiByteToWideChar(CP_UTF8, 0, utf8Status.c_str(),
                                                     static_cast<int>(utf8Status.size()), nullptr, 0);
            if (length <= 0)
            {
                return std::wstring();
            }

            std::wstring wideStatus(static_cast<std::size_t>(length), L'\0');
            ::MultiByteToWideChar(CP_UTF8, 0, utf8Status.c_str(), static_cast<int>(utf8Status.size()),
                                  wideStatus.data(), length);
            return wideStatus;
        };

        m_inspector.setTextureRenderStatus(TextureSlot::Albedo, statusOf(0));
        m_inspector.setTextureRenderStatus(TextureSlot::Normal, statusOf(1));
        m_inspector.setTextureRenderStatus(TextureSlot::Orm, statusOf(2));
    }

    void App::pushModelViewToPanel()
    {
        // 注意：本函数由动画循环按帧调用，这里绝不能每帧写日志（会把 log 轮转掉、
        // 丢掉启动期的贴图诊断信息）。确有需要时只在参数变化处打印。
        m_syncingInspector = true;
        m_inspector.loadModelView(m_modelView);
        m_syncingInspector = false;
    }

    void App::applyMaterialFromPanel()
    {
        MaterialSettings patched = m_inspector.readMaterial();

        // 贴图路径的真相来源是 m_material（material.cfg 或"浏览…"按钮写入），面板只做展示。
        // 程序化刷新面板时路径控件可能还是空串，若照单全收会把已加载的贴图冲成 1x1 默认纹理
        // （表现为：日志先"加载成功 256x256"，紧接着"重建完成 0 张"，渲染退回默认色）。
        const bool pathLost =
            patched.albedoMap.empty() || patched.normalMap.empty() || patched.ormMap.empty();
        if (patched.albedoMap.empty())
        {
            patched.albedoMap = m_material.albedoMap;
        }
        if (patched.normalMap.empty())
        {
            patched.normalMap = m_material.normalMap;
        }
        if (patched.ormMap.empty())
        {
            patched.ormMap = m_material.ormMap;
        }
        if (pathLost)
        {
            logInfo("面板回传的贴图路径有空值，已保留当前路径：albedo=\"%s\"",
                    patched.albedoMap.c_str());
        }

        m_material = patched;
        m_preview.setMaterial(m_material);
        syncTexturePanelStatus();
        setStatus("材质参数已应用到预览", true);
    }

    void App::applyLightingFromPanel()
    {
        m_lighting = m_inspector.readLighting();
        m_preview.setLighting(m_lighting);
        setStatus("光照参数已应用到预览", true);
    }

    void App::applyModelViewFromPanel()
    {
        m_modelView = m_inspector.readModelView();
        m_preview.setModelView(m_modelView);
    }

    void App::onInspectorCommand(WORD id, WORD notification)
    {
        if (m_syncingInspector || id < 52000 || id > 52999)
        {
            return;
        }

        const bool committed = (notification == EN_CHANGE || notification == EN_KILLFOCUS);
        const bool clicked = (notification == BN_CLICKED);

        // 三个页签互斥：切面板只换可见组，布局不动
        if (clicked && (id == 52001 || id == 52002 || id == 52003))
        {
            onInspectorModeChanged((id == 52001) ? InspectorMode::Material
                                   : (id == 52002) ? InspectorMode::Lighting
                                                   : InspectorMode::Model);
            return;
        }

        // 材质：BaseColor rgb / Metallic / Roughness / AO / Emissive，改一下就上传 UBO
        if (committed && id >= 52011 && id <= 52017)
        {
            applyMaterialFromPanel();
            return;
        }

        // 贴图槽浏览：按钮真实 ID 是 52018/52019/52020，之前错写成 52025~52027，
        // 导致点了「浏览…」既不弹对话框也没有日志，表现为功能完全不可用
        if (clicked && id >= static_cast<WORD>(kPanelMatAlbedoPick) &&
            id <= static_cast<WORD>(kPanelMatOrmPick))
        {
            pickInspectorTexture(id);
            return;
        }

        // 路径框（52022/52023/52024）：手工输入后失焦即提交，和浏览按钮走同一条落盘链路
        if (committed && (id == static_cast<WORD>(kPatchAlbedoPath) ||
                          id == static_cast<WORD>(kPatchNormalPath) ||
                          id == static_cast<WORD>(kPatchOrmPath)))
        {
            if (notification == EN_KILLFOCUS)
            {
                commitTexturePathFromField(id);
            }
            return;
        }

        // 环境光 + 方向光
        if (committed && id >= 52031 && id <= 52037)
        {
            applyLightingFromPanel();
            return;
        }

        // 点光源：8 组 x 8 字段（52022~52024 已被贴图路径占用，点光源从 52100 起）
        if (committed && id >= 52100 && id <= 52163)
        {
            applyLightingFromPanel();
            return;
        }

        if (clicked && id == 52056)
        {
            onReloadLighting();
            syncInspectorFromState();
            return;
        }

        if (clicked && id == 52057)
        {
            saveLightingToDisk();
            return;
        }

        if (clicked && id == 52058)
        {
            applyMaterialFromPanel();
            applyLightingFromPanel();
            return;
        }

        // 模型视图：数值框只认失焦，否则程序化刷新会把拖拽中的值顶回去
        if (notification == EN_KILLFOCUS && id >= 52061 && id <= 52064)
        {
            applyModelViewFromPanel();
            return;
        }

        if (clicked && id == 52065)
        {
            applyModelViewFromPanel();
            return;
        }

        if (clicked && id == 52066)
        {
            m_modelView = ModelViewState{};
            m_preview.resetModelView();
            m_inspector.loadModelView(m_modelView);
            setStatus("模型视图已重置", true);
            return;
        }

        if (clicked && id == 52067)
        {
            applyModelViewFromPanel();
            return;
        }
    }

    void App::pickInspectorTexture(WORD id)
    {
        wchar_t buffer[MAX_PATH * 4] = {};

        // 初始目录：优先工程内的测试贴图目录，其次 exe 同级的 assets，最后交给系统记忆
        std::wstring initialDirectory;
        {
            const Path exeDir = executableDirectory();
            const Path projectRoot = exeDir.parent_path().parent_path().parent_path();
            const Path candidates[] = { projectRoot / L"assets" / L"textures",
                                        projectRoot / L"assets" / L"test_textures",
                                        exeDir / L"textures" };
            for (const Path& candidate : candidates)
            {
                std::error_code code;
                if (!candidate.empty() && std::filesystem::is_directory(candidate, code) && !code)
                {
                    initialDirectory = candidate.wstring();
                    break;
                }
            }
        }

        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = m_window.handle();
        dialog.lpstrFilter = L"图片文件 (*.png;*.jpg;*.jpeg;*.tga;*.bmp)\0*.png;*.jpg;*.jpeg;*.tga;*.bmp\0所有文件 (*.*)\0*.*\0\0";
        dialog.lpstrFile = buffer;
        dialog.nMaxFile = static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0]));
        dialog.lpstrDefExt = L"png";
        dialog.lpstrTitle = L"选择贴图（只列 PNG / JPG / JPEG / TGA / BMP）";
        dialog.lpstrInitialDir = initialDirectory.empty() ? nullptr : initialDirectory.c_str();
        dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

        logInfo("浏览贴图：槽位 id=%u，初始目录=%s", static_cast<unsigned>(id),
                initialDirectory.empty() ? "<系统记忆>" : toUtf8(initialDirectory).c_str());

        if (!GetOpenFileNameW(&dialog))
        {
            // 用户取消：不动当前路径，只记一条日志
            logInfo("浏览贴图：用户取消（commdlg error=%lu），当前路径保持不变",
                    static_cast<unsigned long>(CommDlgExtendedError()));
            setStatus("已取消选择贴图，路径保持不变", false);
            return;
        }

        const std::string utf8Path = toUtf8(Path(buffer).wstring());
        const TextureSlot slot = (id == static_cast<WORD>(kPanelMatNormalPick)) ? TextureSlot::Normal
                                : (id == static_cast<WORD>(kPanelMatOrmPick))    ? TextureSlot::Orm
                                                                                : TextureSlot::Albedo;
        applyTexturePath(slot, utf8Path, "浏览对话框");
    }

    void App::applyTexturePath(TextureSlot slot, const std::string& utf8Path, const char* source)
    {
        if (utf8Path.empty())
        {
            logInfo("贴图槽[%s]：路径为空，忽略本次提交", source == nullptr ? "未知" : source);
            return;
        }

        switch (slot)
        {
        case TextureSlot::Normal: m_material.normalMap = utf8Path; break;
        case TextureSlot::Orm:    m_material.ormMap = utf8Path; break;
        case TextureSlot::Albedo:
        default:                  m_material.albedoMap = utf8Path; break;
        }

        logInfo("贴图槽选择[%s]：slot=%d path=%s", source == nullptr ? "未知" : source,
                static_cast<int>(slot), utf8Path.c_str());

        // 回写路径框时抑制 EN_CHANGE，避免自己触发自己
        m_syncingInspector = true;
        m_inspector.setTexturePath(slot, utf8Path);
        m_syncingInspector = false;

        // 自检：程序化回写到路径框的内容是否真的落到了控件上，避免"浏览完路径框还是空"的静默失败
        {
            const int slotIndex = static_cast<int>(slot);
            const int fieldIds[3] = { static_cast<int>(kPatchAlbedoPath),
                                      static_cast<int>(kPatchNormalPath),
                                      static_cast<int>(kPatchOrmPath) };
            const int fieldId = (slotIndex >= 0 && slotIndex < 3) ? fieldIds[slotIndex]
                                                                  : static_cast<int>(kPatchAlbedoPath);
            HWND field = ::GetDlgItem(m_window.handle(), fieldId);
            wchar_t buffer[2048] = {};
            int written = 0;
            if (field != nullptr)
            {
                ::GetWindowTextW(field, buffer, 2048);
                written = static_cast<int>(wcslen(buffer));
            }
            logInfo("路径框回写自检：控件 id=%d 句柄=%s 读回长度=%d",
                    fieldId, field == nullptr ? "未找到" : "已找到", written);
        }

        m_preview.setMaterial(m_material);
        // 解码与上传都在 setMaterial 里同步完成，这里立刻把 GPU 侧结果写回面板
        syncTexturePanelStatus();
        setStatus("贴图槽已选择：" + utf8Path, true);
    }

    void App::commitTexturePathFromField(WORD id)
    {
        const TextureSlot slot = (id == static_cast<WORD>(kPatchNormalPath)) ? TextureSlot::Normal
                                : (id == static_cast<WORD>(kPatchOrmPath))   ? TextureSlot::Orm
                                                                             : TextureSlot::Albedo;

        HWND field = ::GetDlgItem(m_window.handle(), static_cast<int>(id));
        if (field == nullptr)
        {
            logInfo("路径框提交：找不到控件 id=%u", static_cast<unsigned>(id));
            return;
        }

        wchar_t text[MAX_PATH * 4] = {};
        const int length = ::GetWindowTextW(field, text, static_cast<int>(sizeof(text) / sizeof(text[0])));
        if (length <= 0)
        {
            logInfo("路径框提交：控件 id=%u 内容为空，保持原路径", static_cast<unsigned>(id));
            return;
        }

        std::wstring raw(text, static_cast<std::size_t>(length));
        // 资源管理器「复制为路径」会带引号，这里一并清掉
        const std::size_t first = raw.find_first_not_of(L" \t\r\n\"");
        const std::size_t last = raw.find_last_not_of(L" \t\r\n\"");
        if (first == std::wstring::npos || last == std::wstring::npos || last < first)
        {
            logInfo("路径框提交：控件 id=%u 只有空白，保持原路径", static_cast<unsigned>(id));
            return;
        }
        raw = raw.substr(first, last - first + 1);

        const std::string utf8Path = toUtf8(raw);
        const std::string& current = (slot == TextureSlot::Normal) ? m_material.normalMap
                                     : (slot == TextureSlot::Orm)   ? m_material.ormMap
                                                                    : m_material.albedoMap;
        if (utf8Path == current)
        {
            return;
        }

        applyTexturePath(slot, utf8Path, "手工输入路径框");
    }

    // ---------------------------------------------------------------------------
    // 预览区鼠标交互：左键拖拽旋转，滚轮缩放
    void App::pointerDown(int hostWidth, int hostHeight, int x, int y)
    {
        // 预览子窗口既承载相机拖拽，也承载流体注入：按当前 Compute 示例分派，
        // 只有「流体 + 流体管线就绪」才吞掉这次按下，其余情况照旧转相机。
        const bool fluidMode = m_computeExample == PreviewPanel::ComputeExample::Fluid &&
                               m_preview.fluid().pipelineReady();
        const float width = static_cast<float>(hostWidth);
        const float height = static_cast<float>(hostHeight);

        if (fluidMode && width > 0.0f && height > 0.0f)
        {
            m_fluidDragging = true;
            m_fluidLastX = std::clamp(static_cast<float>(x) / width, 0.0f, 1.0f);
            m_fluidLastY = std::clamp(static_cast<float>(y) / height, 0.0f, 1.0f);
            m_preview.setFluidPointer(m_fluidLastX, m_fluidLastY, true, 0.0f, 0.0f);

            if (!m_fluidPressLogged)
            {
                m_fluidPressLogged = true;
                logInfo("流体注入已开始：鼠标左键在预览区拖动，注入位置 (%.2f, %.2f)，"
                        "速度增量按帧间位移 × 1.2 缩放",
                        m_fluidLastX, m_fluidLastY);
            }
            return;
        }

        beginPreviewDrag(x, y);
    }

    void App::pointerMove(int hostWidth, int hostHeight, int x, int y)
    {
        if (!m_fluidDragging)
        {
            dragPreviewTo(x, y);
            return;
        }

        if (hostWidth <= 0 || hostHeight <= 0)
        {
            return;
        }

        // 捕获状态下鼠标可以跑出客户区，x/y 会变成负数或超过宽高；
        // 这时如果继续 clamp 到 [0,1] 注入，染料就会贴着边界狂喷，看起来像随机噪声。
        if (x < 0 || y < 0 || x >= hostWidth || y >= hostHeight)
        {
            return;
        }

        const float normalizedX = std::clamp(static_cast<float>(x) / static_cast<float>(hostWidth), 0.0f, 1.0f);
        const float normalizedY = std::clamp(static_cast<float>(y) / static_cast<float>(hostHeight), 0.0f, 1.0f);

        m_preview.setFluidPointer(normalizedX, normalizedY, true,
                                  normalizedX - m_fluidLastX, normalizedY - m_fluidLastY);
        m_fluidLastX = normalizedX;
        m_fluidLastY = normalizedY;
    }

    void App::pointerUp()
    {
        if (m_fluidDragging)
        {
            m_fluidDragging = false;
            m_preview.setFluidPointer(m_fluidLastX, m_fluidLastY, false, 0.0f, 0.0f);
            logInfo("流体注入结束：最后注入位置 (%.2f, %.2f)，染料继续平流并扩散",
                    m_fluidLastX, m_fluidLastY);
            return;
        }

        endPreviewDrag();
    }

    // ---------------------------------------------------------------------------
    void App::beginPreviewDrag(int x, int y)
    {
        m_previewDragging = true;
        m_previewDragX = x;
        m_previewDragY = y;
        logInfo("预览拖拽开始：%d,%d", x, y);
    }

    void App::dragPreviewTo(int x, int y)
    {
        if (!m_previewDragging)
        {
            return;
        }

        const float dx = static_cast<float>(x - m_previewDragX);
        const float dy = static_cast<float>(y - m_previewDragY);
        m_previewDragX = x;
        m_previewDragY = y;

        if (dx == 0.0f && dy == 0.0f)
        {
            return;
        }

        // 手感：每像素 0.45 度，俯仰夹在 ±88 度避免万向锁翻转
        m_modelView.yaw += dx * 0.45f;
        m_modelView.pitch = std::clamp(m_modelView.pitch + dy * 0.45f, -88.0f, 88.0f);
        m_preview.setModelView(m_modelView);

        // 模型面板显示的数字跟着走（面板不可见时也更新，切回来就是最新值）
        pushModelViewToPanel();
    }

    void App::endPreviewDrag()
    {
        m_previewDragging = false;
    }

    void App::zoomPreviewBy(int wheelDelta)
    {
        if (wheelDelta == 0)
        {
            return;
        }

        logInfo("预览滚轮：%d", wheelDelta);
        const float notches = static_cast<float>(wheelDelta) / static_cast<float>(WHEEL_DELTA);
        const float factor = std::pow(1.12f, notches);

        m_modelView.zoom = std::clamp(m_modelView.zoom * factor, 0.25f, 4.0f);
        m_preview.setModelView(m_modelView);
        pushModelViewToPanel();
    }

} // namespace vk::engine