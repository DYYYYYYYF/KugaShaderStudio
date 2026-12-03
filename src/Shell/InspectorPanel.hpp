#pragma once

// 底部互斥属性面板：材质（PBR + 贴图信息）/ 光照 / 模型。
//
// 三个面板同时只显示一个，由顶部的三个标签按钮切换。
// 面板只负责「控件 + 数值读写 + 贴图元信息展示」，
// 具体把数值应用到渲染器的动作由 App 在命令分发里完成。

#include "Render/LightingConfig.hpp"
#include "Render/MaterialSettings.hpp"
#include "Shell/ViewLayout.hpp"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace vk::engine
{
    enum class InspectorMode
    {
        Material = 0,
        Lighting = 1,
        Model = 2
    };

    // 面板顶部标签
    inline constexpr int kPanelTabMaterial = 52001;
    inline constexpr int kPanelTabLighting = 52002;
    inline constexpr int kPanelTabModel = 52003;

    // 材质面板
    inline constexpr int kPanelMatAlbedoR = 52011;
    inline constexpr int kPanelMatAlbedoG = 52012;
    inline constexpr int kPanelMatAlbedoB = 52013;
    inline constexpr int kPanelMatMetallic = 52014;
    inline constexpr int kPanelMatRoughness = 52015;
    inline constexpr int kPanelMatAo = 52016;
    inline constexpr int kPanelMatEmissive = 52017;
    inline constexpr int kPanelMatAlbedoPick = 52018;
    inline constexpr int kPanelMatNormalPick = 52019;
    inline constexpr int kPanelMatOrmPick = 52020;
    inline constexpr int kPanelMatApply = 52021;
    // 贴图路径输入框：App 侧靠这三个 ID 区分手工输入的是哪一张，必须和面板创建时一致
    inline constexpr int kPatchAlbedoPath = 52022;
    inline constexpr int kPatchNormalPath = 52023;
    inline constexpr int kPatchOrmPath = 52024;

    // 光照面板
    inline constexpr int kPanelLightAmbientR = 52031;
    inline constexpr int kPanelLightAmbientG = 52032;
    inline constexpr int kPanelLightAmbientB = 52033;
    inline constexpr int kPanelLightDirX = 52034;
    inline constexpr int kPanelLightDirY = 52035;
    inline constexpr int kPanelLightDirZ = 52036;
    inline constexpr int kPanelLightDirR = 52037;
    inline constexpr int kPanelLightDirG = 52038;
    inline constexpr int kPanelLightDirB = 52039;
    inline constexpr int kPanelLightDirIntensity = 52040;
    inline constexpr int kPanelLightPoint1X = 52041;
    inline constexpr int kPanelLightPoint1Y = 52042;
    inline constexpr int kPanelLightPoint1Z = 52043;
    inline constexpr int kPanelLightPoint1R = 52044;
    inline constexpr int kPanelLightPoint1G = 52045;
    inline constexpr int kPanelLightPoint1B = 52046;
    inline constexpr int kPanelLightPoint1Intensity = 52047;
    inline constexpr int kPanelLightPoint2X = 52048;
    inline constexpr int kPanelLightPoint2Y = 52049;
    inline constexpr int kPanelLightPoint2Z = 52050;
    inline constexpr int kPanelLightPoint2R = 52051;
    inline constexpr int kPanelLightPoint2G = 52052;
    inline constexpr int kPanelLightPoint2B = 52053;
    inline constexpr int kPanelLightPoint2Intensity = 52054;
    inline constexpr int kPanelLightApply = 52055;
    inline constexpr int kPanelLightReload = 52056;

    // 模型面板
    inline constexpr int kPanelModelScale = 52061;
    inline constexpr int kPanelModelYaw = 52062;
    inline constexpr int kPanelModelPitch = 52063;
    inline constexpr int kPanelModelZoom = 52064;
    inline constexpr int kPanelModelAutoRotate = 52065;
    inline constexpr int kPanelModelApply = 52066;
    inline constexpr int kPanelModelReset = 52067;

    enum class TextureSlot
    {
        Albedo = 0,
        Normal = 1,
        Orm = 2
    };

    class InspectorPanel
    {
    public:
        bool create(HWND parent);
        void destroy();

        // 按分区摆好所有控件，并显示当前模式对应的那一组
        void layout(const PanelRect& rect);

        void setMode(InspectorMode mode);
        InspectorMode mode() const { return m_mode; }

        // 数值读写：App 在切换面板 / 点「应用」/ 鼠标拖动预览时调用
        void loadMaterial(const MaterialSettings& material);
        MaterialSettings readMaterial() const;
        void loadLighting(const LightingSettings& lighting);
        LightingSettings readLighting() const;
        void loadModelView(const ModelViewState& view);
        ModelViewState readModelView() const;

        // 模型面板顶部那行文字（模型名 + 顶点/索引数）
        void setModelSummary(const std::wstring& text);

        // 贴图槽
        void setTexturePath(TextureSlot slot, const std::string& utf8Path);
        std::string texturePath(TextureSlot slot) const;

        // 渲染侧的贴图状态（文件名 + 尺寸，或「未加载（默认纹理）」「加载失败…」）。
        // 与文件本身是否存在的检测相互独立，失败原因只有渲染侧知道。
        void setTextureRenderStatus(TextureSlot slot, const std::wstring& text);

        // 当前面板是否可见（关闭时整块不显示，由 App 决定）
        bool visible() const { return m_visible; }
        void setVisible(bool visible);

        // 互斥面板需要的可见性切换
        void applyVisibility();

    private:
        // 每个控件记录「相对面板左上角」的目标矩形，layout() 只做整体平移
        struct Placement
        {
            HWND handle = nullptr;
            std::int32_t x = 0;
            std::int32_t y = 0;
            std::int32_t width = 0;
            std::int32_t height = 0;
            InspectorMode group = InspectorMode::Material;
        };

        bool createMaterialGroup();
        bool createLightingGroup();
        bool createModelGroup();

        HWND addStatic(const wchar_t* text, InspectorMode group,
                       std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height);
        HWND addEdit(int id, const wchar_t* text, InspectorMode group,
                     std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height = 24);
        HWND addButton(int id, const wchar_t* text, InspectorMode group,
                       std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height = 26);
        HWND addCheckBox(int id, const wchar_t* text, InspectorMode group,
                         std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height = 24);
        void addPlacement(HWND handle, InspectorMode group,
                          std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height);

        void refreshTextureRow(TextureSlot slot);

        HWND m_parent = nullptr;
        PanelRect m_rect;
        InspectorMode m_mode = InspectorMode::Material;
        bool m_visible = true;

        std::vector<Placement> m_placements;
        std::vector<HWND> m_tabs;

        HWND m_albedoInfo = nullptr;
        HWND m_normalInfo = nullptr;
        HWND m_ormInfo = nullptr;
        HWND m_modelSummary = nullptr;

        std::vector<HWND> m_groupHandles[3];

        std::string m_texturePaths[3];
        std::wstring m_textureRenderStatus[3];
    };
} // namespace vk::engine