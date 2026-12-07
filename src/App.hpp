#pragma once

#include <Windows.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "Core/FileSystem.hpp"
#include "Gpu/GpuContext.hpp"
#include "Gpu/RenderTarget.hpp"
#include "Gpu/ShaderCompiler.hpp"
#include "Gpu/ShaderWatcher.hpp"
#include "Render/LightingConfig.hpp"
#include "Render/MaterialSettings.hpp"
#include "Render/ModelLoader.hpp"
#include "Shell/EditorView.hpp"
#include "Shell/InspectorPanel.hpp"
#include "Shell/PreviewPanel.hpp"
#include "Shell/ViewLayout.hpp"
#include "Shell/Win32Window.hpp"

namespace vk::engine
{
    // 菜单与命令 ID：菜单项和控件共用 WM_COMMAND，所以数值必须全局唯一
    enum : WORD
    {
        kMenuFileOpen = 40001,
        kMenuFileSave = 40002,
        kMenuFileSaveAs = 40003,
        kMenuFileExit = 40004,

        kMenuLanguageGlsl = 40101,
        kMenuLanguageHlsl = 40102,

        kMenuLayoutSideBySide = 40201,
        kMenuLayoutStacked = 40202,
        kMenuLayoutPreviewOnly = 40203,
        kMenuLayoutEditorOnly = 40204,

        // 编辑菜单：格式化与高亮配置重载。数值要避开 1001 / 1002（控件 ID）
        kMenuEditFormat = 40401,
        kMenuEditReloadHighlight = 40402,

        // 模型菜单：默认立方体 / 加载 OBJ / 重置回立方体
        kMenuModelCube = 40501,
        kMenuModelLoadObj = 40502,
        kMenuModelReset = 40503,

        // 光照菜单：重新加载 config\lighting.xml（热更新）
        kMenuLightingReload = 40601,

        // 面板菜单：材质 / 光照 / 模型（互斥）与整体显示开关
        kMenuPanelMaterial = 40701,
        kMenuPanelLighting = 40702,
        kMenuPanelModel = 40703,
        kMenuPanelToggle = 40704,
        kMenuPanelHidden = 40705,

        // Compute 学习示例（互斥单选）：阶段一只接图像处理，粒子火焰 / 流体模拟先占位
        kMenuComputeImage = 40801,
        kMenuComputeParticles = 40802,
        kMenuComputeFluid = 40803,
        kMenuComputeDisable = 40804,

        // 图像处理的三种滤波（子菜单，互斥）：对应着色器里的 mode 0 / 1 / 2
        kMenuComputeFilterGray = 40811,
        kMenuComputeFilterSobel = 40812,
        kMenuComputeFilterGaussian = 40813,

        kMenuHelpAbout = 40301
    };

    // 单窗口的 shader 学习编辑器。
    //
    // 改造前后最大的结构差别：
    //   旧：Win32Window m_previewWindow + Win32Window m_editorWindow，两套 surface/swapchain，
    //       编辑窗口里还有文件清单控件；
    //   新：一个 Win32Window（主窗口）、一个 RenderTarget（一份 vk::SurfaceKHR + vk::SwapchainKHR），
    //       客户区由 computeLayout() 切成 preview / splitter / editor / statusBar，
    //       预览用 viewport+scissor 限定在 preview 分区，编辑区是一个 RichEdit 控件
    //       （msftedit.dll 的 RICHEDIT50W，支持字符级着色与 4 空格 Tab），
    //       所有切换（打开、语言、布局、关于）都由顶部菜单栏发起。
    class App
    {
    public:
        App() = default;
        ~App();

        App(const App&) = delete;
        App& operator=(const App&) = delete;

        bool initialize();
        void run();
        void shutdown();

    private:
        struct ShaderPair
        {
            ShaderLanguage language = ShaderLanguage::Glsl;
            Path vertex;
            Path fragment;

            bool valid() const { return !vertex.empty() && !fragment.empty(); }
        };

        // ---- 生命周期 ----------------------------------------------------
        bool createMainWindow();
        bool createRenderer();
        bool createMenuBar();
        bool createAccelerators();
        bool prepareShaderPipeline();

        // ---- 消息循环 ----------------------------------------------------
        void pumpMessages();
        std::optional<LRESULT> handleMessage(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
        void handleCommand(WORD id, WORD notification = 0);

        // ---- 布局 --------------------------------------------------------
        ViewLayout currentLayout() const;
        void refreshLayout();
        bool createPreviewHost();
        void syncPreviewHost(const ViewLayout& viewLayout);
        POINT clientPoint(LPARAM lparam) const;

        // ---- 菜单动作 ----------------------------------------------------
        void destroyMenus();
        void updateMenuChecks() const;
        void updateWindowTitle() const;

        void onOpenShader();
        void onSaveShader(bool saveAs);
        void onFormatDocument();
        void onReloadHighlightConfig();
        void onAbout();
        void onLanguageChanged(ShaderLanguage language);
        void onSplitModeChanged(SplitMode mode);
        void onExit();

        // ---- 模型 / 光照 ---------------------------------------------------
        bool applyDefaultMesh();
        void onModelCube();
        void onModelLoadObj();
        void onModelReset();
        void onReloadLighting();

        // ---- Compute 学习示例 ---------------------------------------------
        // 菜单「Compute」：图像处理 / 粒子火焰 / 流体模拟 / 禁用 Compute
        void onComputeExampleChanged(PreviewPanel::ComputeExample example);
        // 图像处理的滤波三选一（灰度 / Sobel / 高斯）
        void onComputeFilterChanged(ComputeImageFilter::Mode mode);
        // 切换后把资源状态、菜单勾选、状态栏统一刷新
        void refreshComputeState(const char* reason);

        // ---- 属性面板（材质 / 光照 / 模型，互斥）---------------------------
        void onInspectorModeChanged(InspectorMode mode);
        void onInspectorToggle();
        void onInspectorCommand(WORD id, WORD notification);
        // 把面板里的数值同步进渲染器；模型面板只同步视角
        void applyMaterialFromPanel();
        void applyLightingFromPanel();
        void applyModelViewFromPanel();
        void syncInspectorFromState();
    // 程序化刷新面板控件时会触发 EN_CHANGE，这里做重入抑制，避免回读覆盖真实状态
    void pushModelViewToPanel();
        // 贴图槽选择：弹系统文件对话框并写回材质
        void pickInspectorTexture(WORD id);
        // 浏览与手工输入共用的落盘入口：写材质 + 立即重建贴图 + 回写面板与日志
        void applyTexturePath(TextureSlot slot, const std::string& utf8Path, const char* source);
        // 路径框失去焦点 / 回车时，把框里的路径当成用户输入提交
        void commitTexturePathFromField(WORD id);
        // 把预览器里三个贴图槽的真实加载状态回写到面板（文件名/尺寸/未加载/失败原因）
        void syncTexturePanelStatus();

    public:
        // 预览区鼠标交互（由预览子窗口过程回调）
        void beginPreviewDrag(int x, int y);
        void dragPreviewTo(int x, int y);
        void endPreviewDrag();
        void zoomPreviewBy(int wheelDelta);

        // 同一个子窗口既要转相机，也要在 Compute 流体模式下注入染料：
        // 由这里按当前模式分派，hostWidth / hostHeight 是预览子窗口的客户区尺寸。
        void pointerDown(int hostWidth, int hostHeight, int x, int y);
        void pointerMove(int hostWidth, int hostHeight, int x, int y);
        void pointerUp();

    private:

        // 返回是否真的读到了（或新建了）配置文件；reportToStatus 决定要不要刷状态栏
        bool loadLightingFromDisk(bool reportToStatus);
        // material.cfg：只读三张贴图路径（albedo / normal / orm），缺失即三槽用默认纹理
        bool loadMaterialFromDisk(bool reportToStatus);

        std::wstring describeMesh() const;

        // ---- shader -------------------------------------------------------
        void collectShaderPairs(std::vector<ShaderPair>& pairs) const;
        ShaderPair selectShaderPair(ShaderLanguage language, const std::wstring& preferredStem) const;
        static std::wstring stemOf(const Path& filePath);

        bool compileActiveShaderSet();
        // 编译 compute 示例用到的着色器：全屏显示的 display.vert/frag、
        // 以及当前 Compute 示例的 .comp（stage 由 ShaderCompiler 自己识别）。
        // 与图形管线互不依赖：失败时保留旧的 compute 管线继续跑。
        bool compileComputeShaderSet();
        void processShaderChanges();
        void reportFailure(const std::string& message);
        std::string describeActivePair() const;

        void setStatus(const std::string& text, bool success);

        // ---- 渲染 ---------------------------------------------------------
        void renderFrame(float deltaSeconds);

        // ---- 成员 ---------------------------------------------------------
        GpuContext m_gpu;
        Win32Window m_window;
        RenderTarget m_target;
        PreviewPanel m_preview;
        // WASD 只转世界视角（不动模型、不动光源）；编辑区有焦点时不响应
        void updateViewNavigation(float deltaSeconds);
        bool saveLightingToDisk();

        EditorView m_editor;
        InspectorPanel m_inspector;
        ShaderCompiler m_compiler;
        ShaderWatcher m_watcher;

        HMENU m_menuBar = nullptr;
        HACCEL m_accelerators = nullptr;

        // 承载 vk::SurfaceKHR 的预览子窗口。
        // 交换链必须挂在子窗口上：放在主窗口会让 DXGI flip 模型覆盖整个客户区，
        // EDIT / STATIC 这些子控件就被挡在画面后面（表现为文字不显示）。
        HWND m_previewHost = nullptr;

        Path m_shaderRoot;
        Path m_spirvDirectory;
        Path m_editingFile;
        ShaderPair m_activePair;

        // 预览区当前几何与光源：几何由 PreviewPanel 持有，这里只留展示用的描述；
        // 光源设置留一份，重新加载配置时用作回滚备份
        Path m_lightingPath;
        // material.cfg 的实际路径（可能来自 exe/config 或源码树 config）
        Path m_materialPath;
        LightingSettings m_lighting;
        std::wstring m_meshLabel = L"立方体";
        Path m_meshSource;

        // 属性面板状态：材质参数、模型视角、当前显示哪一组、整块是否显示
        MaterialSettings m_material;
        ModelViewState m_modelView;
        InspectorMode m_inspectorMode = InspectorMode::Material;
        bool m_inspectorVisible = true;
        bool m_inspectorDragging = false;
        bool m_previewDragging = false;
    bool m_syncingInspector = false;
        int m_previewDragX = 0;
        int m_previewDragY = 0;

        ShaderLanguage m_language = ShaderLanguage::Glsl;
        SplitMode m_splitMode = SplitMode::SideBySide;
        float m_splitRatio = 0.55f;
        bool m_dragging = false;

        // 流体注入：左键在预览区按下并拖动时，把归一化坐标 + 位移喂给 compute 侧
        bool m_fluidDragging = false;
        bool m_fluidPressLogged = false;
        float m_fluidLastX = 0.5f;
        float m_fluidLastY = 0.5f;

        bool m_initialized = false;
        bool m_running = true;

        // ---- Compute 学习示例 ---------------------------------------------
        // 预览区当前跑哪种 compute；真正生效（有资源）由 PreviewPanel 判断，
        // 这里只记住用户的选择，菜单勾选与热更新都读它。
        PreviewPanel::ComputeExample m_computeExample = PreviewPanel::ComputeExample::None;
        // 显示管线的顶点 / 片段 spv 是否已成功灌进预览器
        bool m_computeShaderReady = false;
    };

} // namespace vk::engine