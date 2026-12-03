#pragma once

// 单窗口布局的唯一计算入口。
// 客户区切分为四个矩形分区：
// 1. 预览窗口（Vulkan viewport/scissor 限定）
// 2. 分割条（6px 可拖动）
// 3. 编辑窗口（msftedit 的 RICHEDIT50W 控件）
// 4. 底部属性面板（材质 / 光照 / 模型三选一，互斥显示）
//
// 底部状态栏已经移除，statusBar 字段恒为空，只为兼容既有调用点保留。
// 坐标以客户区左上角为原点，单位像素。

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace vk::engine
{
    struct PanelRect
    {
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::int32_t width = 0;
        std::int32_t height = 0;

        bool empty() const { return width <= 0 || height <= 0; }
    };

    enum class SplitMode
    {
        SideBySide,   // 默认左右分栏
        Stacked,      // 上下分栏
        PreviewOnly,  // 仅预览
        EditorOnly    // 仅编辑
    };

    struct ViewLayout
    {
        PanelRect preview;     // 预览区
        PanelRect splitter;    // 分割条
        PanelRect editor;      // 编辑区
        PanelRect statusBar;   // 已停用，恒为空
        PanelRect inspector;   // 底部属性面板（材质 / 光照 / 模型互斥）

        bool previewVisible() const { return !preview.empty(); }
        bool editorVisible() const { return !editor.empty(); }
        bool splitterVisible() const { return !splitter.empty(); }
        bool inspectorVisible() const { return !inspector.empty(); }

        bool containsSplitter(std::int32_t px, std::int32_t py) const
        {
            return !splitter.empty() &&
                   px >= splitter.x && px < splitter.x + splitter.width &&
                   py >= splitter.y && py < splitter.y + splitter.height;
        }
    };

    constexpr std::int32_t kSplitterSize = 6;
    constexpr std::int32_t kStatusBarHeight = 0;      // 已停用：不再预留底部提示高度
    constexpr std::int32_t kInspectorHeight = 236;    // 兼容保留：旧版底部属性面板高度，新布局不再使用
    constexpr std::int32_t kInspectorWidth = 300;     // 右侧属性面板（材质 / 光照互斥）固定宽度
    constexpr std::int32_t kMinPreviewWidth = 260;    // 客户区窄到这个程度就不给面板让位

    inline ViewLayout computeLayout(std::int32_t width,
                                    std::int32_t height,
                                    SplitMode mode,
                                    float ratio,
                                    bool inspectorVisible = true)
    {
        ViewLayout layout;
        width = std::max(width, 0);
        height = std::max(height, 0);
        ratio = std::clamp(ratio, 0.12f, 0.88f);

        // 属性面板从底部搬到右侧：宽度固定 300px，高度占满客户区。
        // 判定用「剩余宽度够不够预览区最小宽度」，而不是高度，避免高窗口被误关。
        const bool showInspector = inspectorVisible && (width - kInspectorWidth >= kMinPreviewWidth);
        const std::int32_t contentWidth = showInspector ? std::max(width - kInspectorWidth, 0) : width;
        const std::int32_t contentHeight = height;

        layout.statusBar = PanelRect{ 0, 0, 0, 0 };   // 底部状态条已移除，字段只为兼容保留

        switch (mode)
        {
        case SplitMode::PreviewOnly:
            layout.preview = PanelRect{ 0, 0, contentWidth, contentHeight };
            break;

        case SplitMode::EditorOnly:
            layout.editor = PanelRect{ 0, 0, contentWidth, contentHeight };
            break;

        case SplitMode::Stacked:
        {
            const std::int32_t splitHeight = (contentHeight > kSplitterSize) ? kSplitterSize : 0;
            const std::int32_t usable = std::max(contentHeight - splitHeight, 0);
            const std::int32_t previewHeight = static_cast<std::int32_t>(std::lround(static_cast<float>(usable) * ratio));

            layout.preview = PanelRect{ 0, 0, contentWidth, previewHeight };
            layout.splitter = PanelRect{ 0, previewHeight, contentWidth, splitHeight };
            layout.editor = PanelRect{ 0, previewHeight + splitHeight, contentWidth, usable - previewHeight };
            break;
        }

        case SplitMode::SideBySide:
        default:
        {
            const std::int32_t splitWidth = (contentWidth > kSplitterSize) ? kSplitterSize : 0;
            const std::int32_t usable = std::max(contentWidth - splitWidth, 0);
            const std::int32_t previewWidth = static_cast<std::int32_t>(std::lround(static_cast<float>(usable) * ratio));

            layout.preview = PanelRect{ 0, 0, previewWidth, contentHeight };
            layout.splitter = PanelRect{ previewWidth, 0, splitWidth, contentHeight };
            layout.editor = PanelRect{ previewWidth + splitWidth, 0, usable - previewWidth, contentHeight };
            break;
        }
        }

        if (showInspector)
        {
            layout.inspector = PanelRect{ contentWidth, 0, kInspectorWidth, height };
        }

        return layout;
    }

} // namespace vk::engine
