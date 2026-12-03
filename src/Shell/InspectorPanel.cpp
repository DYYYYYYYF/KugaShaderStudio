#include "Shell/InspectorPanel.hpp"

#include "Core/Log.hpp"

#include <objbase.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <cstdlib>
#include <filesystem>
#include <system_error>

namespace vk::engine
{
    namespace
    {
        constexpr int kTabTop = 10;
        constexpr int kTabHeight = 28;
        constexpr int kTabWidth = 100;
        constexpr int kTabMaterialX = 14;
        constexpr int kTabLightingX = 118;
        constexpr int kTabModelX = 222;

        constexpr int kEditHeight = 24;
        constexpr int kButtonHeight = 26;

        // ---- 右侧面板（材质 / 光照互斥，宽 300）-----------------------------
        // 属性面板从底部横条搬到预览区右侧，宽度与 ViewLayout::kInspectorWidth 一致。
        constexpr int kPanelPad = 12;
        constexpr int kPanelField = 300 - kPanelPad * 2;   // 276

        // 贴图路径输入框 ID 统一放在 InspectorPanel.hpp（App 侧也要用），这里不再重复定义

        // 光照面板：方向光 7 个输入框 + 点光源 8 组，每组 7 个
        constexpr int kLightPointBase = 52100;
        constexpr int kLightPointStride = 8;     // 位置 xyz + 颜色 rgb + 强度 + range
        constexpr int kLightPointValues = 8;
        constexpr WORD kLightSaveButton = 52057;

        int pointLightId(int index, int field)
        {
            return kLightPointBase + index * kLightPointStride + field;
        }

        std::wstring panelScalar(float value)
        {
            wchar_t buffer[32] = {};
            swprintf_s(buffer, L"%.3f", static_cast<double>(value));
            return std::wstring(buffer);
        }

        float panelParseScalar(const std::wstring& text, float fallback)
        {
            if (text.empty())
            {
                return fallback;
            }
            wchar_t* end = nullptr;
            const double parsed = std::wcstod(text.c_str(), &end);
            if (end == text.c_str() || !std::isfinite(parsed))
            {
                return fallback;
            }
            return static_cast<float>(parsed);
        }

        void setItemText(HWND parent, WORD id, const std::wstring& text)
        {
            if (HWND handle = ::GetDlgItem(parent, id))
            {
                ::SetWindowTextW(handle, text.c_str());
            }
        }

        std::wstring getItemText(HWND parent, WORD id)
        {
            std::wstring buffer(1024, L'\0');
            if (HWND handle = ::GetDlgItem(parent, id))
            {
                const int length = ::GetWindowTextW(handle, buffer.data(), static_cast<int>(buffer.size()));
                buffer.resize(length > 0 ? static_cast<std::size_t>(length) : 0u);
            }
            else
            {
                buffer.clear();
            }
            return buffer;
        }

        std::string utf8OfWide(const std::wstring& text)
        {
            if (text.empty())
            {
                return std::string();
            }
            const int length = ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            std::string result(static_cast<std::size_t>(length > 0 ? length : 0), '\0');
            if (length > 0)
            {
                ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), length, nullptr, nullptr);
            }
            return result;
        }

        std::wstring wideOfUtf8(const std::string& text)
        {
            if (text.empty())
            {
                return std::wstring();
            }
            const int length = ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
            std::wstring result(static_cast<std::size_t>(length > 0 ? length : 0), L'\0');
            if (length > 0)
            {
                ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), length);
            }
            return result;
        }

        std::wstring widen(const std::string& utf8Text)
        {
            if (utf8Text.empty())
            {
                return std::wstring();
            }

            const int length = ::MultiByteToWideChar(CP_UTF8, 0, utf8Text.c_str(),
                                                     static_cast<int>(utf8Text.size()), nullptr, 0);
            if (length <= 0)
            {
                return std::wstring();
            }

            std::wstring wideText(static_cast<std::size_t>(length), L'\0');
            ::MultiByteToWideChar(CP_UTF8, 0, utf8Text.c_str(), static_cast<int>(utf8Text.size()),
                                  wideText.data(), length);
            return wideText;
        }

        std::string narrow(const std::wstring& wideText)
        {
            if (wideText.empty())
            {
                return std::string();
            }

            const int length = ::WideCharToMultiByte(CP_UTF8, 0, wideText.c_str(),
                                                     static_cast<int>(wideText.size()),
                                                     nullptr, 0, nullptr, nullptr);
            if (length <= 0)
            {
                return std::string();
            }

            std::string utf8Text(static_cast<std::size_t>(length), '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, wideText.c_str(), static_cast<int>(wideText.size()),
                                  utf8Text.data(), length, nullptr, nullptr);
            return utf8Text;
        }

        std::wstring formatFloat(float value, int decimals = 3)
        {
            wchar_t buffer[64]{};
            ::swprintf_s(buffer, L"%.*f", decimals, static_cast<double>(value));
            return std::wstring(buffer);
        }

        float parseFloat(const std::wstring& text, float fallback)
        {
            if (text.empty())
            {
                return fallback;
            }

            wchar_t* end = nullptr;
            const double value = std::wcstod(text.c_str(), &end);
            if (end == text.c_str())
            {
                return fallback;
            }

            return static_cast<float>(value);
        }

        void setControlText(HWND parent, int id, const std::wstring& text)
        {
            if (HWND control = ::GetDlgItem(parent, id))
            {
                ::SendMessageW(control, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(text.c_str()));
            }
        }

        std::wstring controlText(HWND parent, int id)
        {
            HWND control = ::GetDlgItem(parent, id);
            if (control == nullptr)
            {
                return std::wstring();
            }

            const int length = ::GetWindowTextLengthW(control);
            if (length <= 0)
            {
                return std::wstring();
            }

            std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
            const int copied = ::GetWindowTextW(control, text.data(), length + 1);
            text.resize(static_cast<std::size_t>(std::max(copied, 0)));
            return text;
        }

        float controlFloat(HWND parent, int id, float fallback)
        {
            return parseFloat(controlText(parent, id), fallback);
        }

        void setControlFloat(HWND parent, int id, float value)
        {
            setControlText(parent, id, formatFloat(value));
        }

        void applyGuiFont(HWND control)
        {
            ::SendMessageW(control, WM_SETFONT,
                           reinterpret_cast<WPARAM>(::GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        }

        // ---------------------------------------------------------------
        // 贴图槽元信息：只读文件头，不做解码采样
        // ---------------------------------------------------------------
        TextureSlotInfo queryTexture(const std::string& utf8Path)
        {
            TextureSlotInfo info;

            if (utf8Path.empty())
            {
                return info;
            }

            std::error_code error;
            const std::filesystem::path path = std::filesystem::u8path(utf8Path);
            if (!std::filesystem::exists(path, error))
            {
                return info;
            }

            info.exists = true;

            const std::uintmax_t size = std::filesystem::file_size(path, error);
            if (!error)
            {
                info.fileSize = static_cast<std::uint64_t>(size);
            }

            std::string extension = narrow(path.extension().wstring());
            if (!extension.empty())
            {
                std::transform(extension.begin(), extension.end(), extension.begin(),
                               [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                info.format = extension;
            }

            const HRESULT initResult = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            const bool comReady = SUCCEEDED(initResult);

            IWICImagingFactory* factory = nullptr;
            const HRESULT factoryResult = ::CoCreateInstance(CLSID_WICImagingFactory,
                                                             nullptr,
                                                             CLSCTX_INPROC_SERVER,
                                                             IID_PPV_ARGS(&factory));
            if (SUCCEEDED(factoryResult) && factory != nullptr)
            {
                IWICBitmapDecoder* decoder = nullptr;
                if (SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(),
                                                                nullptr,
                                                                GENERIC_READ,
                                                                WICDecodeMetadataCacheOnDemand,
                                                                &decoder)) &&
                    decoder != nullptr)
                {
                    IWICBitmapFrameDecode* frame = nullptr;
                    if (SUCCEEDED(decoder->GetFrame(0, &frame)) && frame != nullptr)
                    {
                        UINT width = 0;
                        UINT height = 0;
                        if (SUCCEEDED(frame->GetSize(&width, &height)))
                        {
                            info.width = width;
                            info.height = height;
                        }
                        frame->Release();
                    }
                    decoder->Release();
                }
                factory->Release();
            }

            if (comReady)
            {
                ::CoUninitialize();
            }

            return info;
        }
    } // namespace

    bool InspectorPanel::create(HWND parent)
    {
        if (parent == nullptr)
        {
            return false;
        }

        m_parent = parent;

        const struct
        {
            const wchar_t* text;
            int id;
            int x;
        } tabs[] = {
            { L"材质面板", kPanelTabMaterial, kTabMaterialX },
            { L"光照面板", kPanelTabLighting, kTabLightingX },
            { L"模型面板", kPanelTabModel, kTabModelX },
        };

        for (const auto& tab : tabs)
        {
            HWND handle = ::CreateWindowExW(0,
                                            L"BUTTON",
                                            tab.text,
                                            WS_CHILD | BS_PUSHBUTTON | WS_TABSTOP,
                                            tab.x,
                                            kTabTop,
                                            kTabWidth,
                                            kTabHeight,
                                            m_parent,
                                            reinterpret_cast<HMENU>(static_cast<std::intptr_t>(tab.id)),
                                            nullptr,
                                            nullptr);
            if (handle == nullptr)
            {
                logError("属性面板标签创建失败：%d", tab.id);
                return false;
            }
            applyGuiFont(handle);
            m_tabs.push_back(handle);
        }

        if (!createMaterialGroup() || !createLightingGroup() || !createModelGroup())
        {
            return false;
        }

        setMode(InspectorMode::Material);
        return true;
    }

    void InspectorPanel::destroy()
    {
        for (const Placement& placement : m_placements)
        {
            if (placement.handle != nullptr)
            {
                ::DestroyWindow(placement.handle);
            }
        }

        for (HWND tab : m_tabs)
        {
            if (tab != nullptr)
            {
                ::DestroyWindow(tab);
            }
        }

        m_placements.clear();
        m_tabs.clear();
        for (auto& group : m_groupHandles)
        {
            group.clear();
        }

        m_albedoInfo = nullptr;
        m_normalInfo = nullptr;
        m_ormInfo = nullptr;
        m_modelSummary = nullptr;
        m_parent = nullptr;
    }

    void InspectorPanel::addPlacement(HWND handle, InspectorMode group,
                                      std::int32_t x, std::int32_t y,
                                      std::int32_t width, std::int32_t height)
    {
        if (handle == nullptr)
        {
            return;
        }

        Placement placement;
        placement.handle = handle;
        placement.x = x;
        placement.y = y;
        placement.width = width;
        placement.height = height;
        placement.group = group;
        m_placements.push_back(placement);
        m_groupHandles[static_cast<int>(group)].push_back(handle);
    }

    HWND InspectorPanel::addStatic(const wchar_t* text, InspectorMode group,
                                   std::int32_t x, std::int32_t y,
                                   std::int32_t width, std::int32_t height)
    {
        HWND handle = ::CreateWindowExW(0, L"STATIC", text, WS_CHILD | SS_LEFT,
                                        x, y, width, height, m_parent, nullptr, nullptr, nullptr);
        applyGuiFont(handle);
        addPlacement(handle, group, x, y, width, height);
        return handle;
    }

    HWND InspectorPanel::addEdit(int id, const wchar_t* text, InspectorMode group,
                                 std::int32_t x, std::int32_t y,
                                 std::int32_t width, std::int32_t height)
    {
        HWND handle = ::CreateWindowExW(WS_EX_CLIENTEDGE,
                                        L"EDIT",
                                        text,
                                        WS_CHILD | ES_LEFT | ES_AUTOHSCROLL,
                                        x, y, width, height,
                                        m_parent,
                                        reinterpret_cast<HMENU>(static_cast<std::intptr_t>(id)),
                                        nullptr,
                                        nullptr);
        applyGuiFont(handle);
        addPlacement(handle, group, x, y, width, height);
        return handle;
    }

    HWND InspectorPanel::addButton(int id, const wchar_t* text, InspectorMode group,
                                   std::int32_t x, std::int32_t y,
                                   std::int32_t width, std::int32_t height)
    {
        HWND handle = ::CreateWindowExW(0,
                                        L"BUTTON",
                                        text,
                                        WS_CHILD | BS_PUSHBUTTON | WS_TABSTOP,
                                        x, y, width, height,
                                        m_parent,
                                        reinterpret_cast<HMENU>(static_cast<std::intptr_t>(id)),
                                        nullptr,
                                        nullptr);
        applyGuiFont(handle);
        addPlacement(handle, group, x, y, width, height);
        return handle;
    }

    HWND InspectorPanel::addCheckBox(int id, const wchar_t* text, InspectorMode group,
                                     std::int32_t x, std::int32_t y,
                                     std::int32_t width, std::int32_t height)
    {
        HWND handle = ::CreateWindowExW(0,
                                        L"BUTTON",
                                        text,
                                        WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP,
                                        x, y, width, height,
                                        m_parent,
                                        reinterpret_cast<HMENU>(static_cast<std::intptr_t>(id)),
                                        nullptr,
                                        nullptr);
        applyGuiFont(handle);
        addPlacement(handle, group, x, y, width, height);
        return handle;
    }

    bool InspectorPanel::createMaterialGroup()
    {
        // 材质页：面板固定宽 300，左右各 12px 边距，可用列宽 276
        int y = 44;

        addStatic(L"基础色 BaseColor（R / G / B）", InspectorMode::Material, kPanelPad, y, kPanelField, 18);
        y += 22;
        addEdit(static_cast<int>(kPanelMatAlbedoR), L"0.72", InspectorMode::Material, kPanelPad, y, 88, kEditHeight);
        addEdit(static_cast<int>(kPanelMatAlbedoG), L"0.74", InspectorMode::Material, kPanelPad + 94, y, 88, kEditHeight);
        addEdit(static_cast<int>(kPanelMatAlbedoB), L"0.78", InspectorMode::Material, kPanelPad + 188, y, 88, kEditHeight);
        y += 34;

        const wchar_t* scalarLabels[] = { L"Metallic（金属度）", L"Roughness（粗糙度）", L"AO（环境遮蔽）", L"Emissive（自发光）" };
        const int scalarIds[] = { static_cast<int>(kPanelMatMetallic), static_cast<int>(kPanelMatRoughness),
                                  static_cast<int>(kPanelMatAo), static_cast<int>(kPanelMatEmissive) };
        const wchar_t* scalarText[] = { L"0.15", L"0.55", L"1.00", L"0.00" };

        for (int index = 0; index < 4; ++index)
        {
            addStatic(scalarLabels[index], InspectorMode::Material, kPanelPad, y + 4, 176, 20);
            addEdit(scalarIds[index], scalarText[index], InspectorMode::Material, kPanelPad + 200, y, 76, kEditHeight);
            y += 30;
        }

        y += 6;

        // 贴图槽：本轮只把路径存进材质结构并下发到渲染侧（真正采样是下一步）
        const wchar_t* textureLabels[] = { L"贴图 Albedo", L"贴图 Normal", L"贴图 MetallicRoughness" };
        const int pathIds[] = { static_cast<int>(kPatchAlbedoPath), static_cast<int>(kPatchNormalPath), static_cast<int>(kPatchOrmPath) };
        const int pickIds[] = { static_cast<int>(kPanelMatAlbedoPick), static_cast<int>(kPanelMatNormalPick), static_cast<int>(kPanelMatOrmPick) };

        for (int index = 0; index < 3; ++index)
        {
            addStatic(textureLabels[index], InspectorMode::Material, kPanelPad, y, kPanelField, 16);
            y += 18;
            addEdit(pathIds[index], L"", InspectorMode::Material, kPanelPad, y, 196, 22);
            addButton(pickIds[index], L"浏览…", InspectorMode::Material, kPanelPad + 202, y, 74, 22);
            y += 26;

            HWND info = addStatic(L"未指定", InspectorMode::Material, kPanelPad, y, kPanelField, 16);
            if (index == 0)
            {
                m_albedoInfo = info;
            }
            else if (index == 1)
            {
                m_normalInfo = info;
            }
            else
            {
                m_ormInfo = info;
            }
            y += 22;
        }

        addButton(static_cast<int>(kPanelMatApply), L"应用到渲染", InspectorMode::Material, kPanelPad, y + 4, kPanelField, kButtonHeight);
        return true;
    }

    bool InspectorPanel::createLightingGroup()
    {
        // 光照页：环境光 + 方向光 + 8 个点光源，每行 7 个数值框
        int y = 44;

        addStatic(L"环境光 Ambient（R / G / B）", InspectorMode::Lighting, kPanelPad, y, kPanelField, 18);
        y += 22;
        addEdit(static_cast<int>(kPanelLightAmbientR), L"0.08", InspectorMode::Lighting, kPanelPad, y, 88, kEditHeight);
        addEdit(static_cast<int>(kPanelLightAmbientG), L"0.09", InspectorMode::Lighting, kPanelPad + 94, y, 88, kEditHeight);
        addEdit(static_cast<int>(kPanelLightAmbientB), L"0.12", InspectorMode::Lighting, kPanelPad + 188, y, 88, kEditHeight);
        y += 34;

        addStatic(L"方向光（方向 xyz / 颜色 rgb / 强度）", InspectorMode::Lighting, kPanelPad, y, kPanelField, 18);
        y += 20;

        const int directionIds[] = {
            static_cast<int>(kPanelLightDirX), static_cast<int>(kPanelLightDirY), static_cast<int>(kPanelLightDirZ),
            static_cast<int>(kPanelLightDirR), static_cast<int>(kPanelLightDirG), static_cast<int>(kPanelLightDirB),
            static_cast<int>(kPanelLightDirIntensity) };
        const wchar_t* directionText[] = { L"-0.35", L"-0.62", L"-0.70", L"1.00", L"1.00", L"1.00", L"0.85" };

        for (int field = 0; field < 7; ++field)
        {
            addEdit(directionIds[field], directionText[field], InspectorMode::Lighting, kPanelPad + field * 40, y, 34, kEditHeight);
        }
        y += 32;

        addStatic(L"点光源（位置 xyz / 颜色 rgb / 强度）", InspectorMode::Lighting, kPanelPad, y, kPanelField, 18);
        y += 20;

        // 每个点光源一行 8 个输入框：位置 xyz / 颜色 rgb / 强度 / range
        for (int index = 0; index < 8; ++index)
        {
            const std::wstring tag = L"P" + std::to_wstring(index + 1);
            addStatic(tag.c_str(), InspectorMode::Lighting, kPanelPad, y + 3, 16, 18);

            for (int field = 0; field < kLightPointValues; ++field)
            {
                addEdit(pointLightId(index, field), L"0", InspectorMode::Lighting, kPanelPad + 18 + field * 33, y, 30, kEditHeight);
            }
            y += 26;
        }

        y += 4;
        const int halfWidth = (kPanelField - 6) / 2;
        addButton(static_cast<int>(kPanelLightApply), L"应用到渲染", InspectorMode::Lighting, kPanelPad, y, halfWidth, kButtonHeight);
        addButton(static_cast<int>(kPanelLightReload), L"重新加载", InspectorMode::Lighting, kPanelPad + halfWidth + 6, y, halfWidth, kButtonHeight);
        y += kButtonHeight + 6;
        addButton(static_cast<int>(kLightSaveButton), L"保存到 lighting.xml", InspectorMode::Lighting, kPanelPad, y, kPanelField, kButtonHeight);
        return true;
    }

    bool InspectorPanel::createModelGroup()
    {
        // 模型页：与右侧面板同宽，数值框右对齐
        int y = 44;

        struct Row
        {
            const wchar_t* label;
            WORD id;
            const wchar_t* text;
        };
        const Row rows[] = {
            { L"缩放 Scale", kPanelModelScale, L"1.00" },
            { L"偏航 Yaw（度）", kPanelModelYaw, L"32.0" },
            { L"俯仰 Pitch（度）", kPanelModelPitch, L"18.0" },
            { L"相机 Zoom", kPanelModelZoom, L"1.00" },
        };

        for (const Row& row : rows)
        {
            addStatic(row.label, InspectorMode::Model, kPanelPad, y + 4, 176, 20);
            addEdit(static_cast<int>(row.id), row.text, InspectorMode::Model, kPanelPad + 200, y, 76, kEditHeight);
            y += 30;
        }

        addCheckBox(static_cast<int>(kPanelModelAutoRotate), L"自动旋转", InspectorMode::Model, kPanelPad, y + 2, 120, 24);
        y += 34;

        const int halfWidth = (kPanelField - 6) / 2;
        addButton(static_cast<int>(kPanelModelApply), L"应用到渲染", InspectorMode::Model, kPanelPad, y, halfWidth, kButtonHeight);
        addButton(static_cast<int>(kPanelModelReset), L"重置视角", InspectorMode::Model, kPanelPad + halfWidth + 6, y, halfWidth, kButtonHeight);
        y += kButtonHeight + 10;

        addStatic(L"鼠标左键在预览区拖动 = 旋转模型；滚轮 = 相机推拉；WASD = 旋转世界视角。", InspectorMode::Model, kPanelPad, y, kPanelField, 18);
        y += 18;
        addStatic(L"光源固定在世界空间，不随模型旋转。", InspectorMode::Model, kPanelPad, y, kPanelField, 18);
        y += 18;
        addStatic(L"贴图采样：下一步接入。", InspectorMode::Model, kPanelPad, y, kPanelField, 18);
        y += 22;

        m_modelSummary = addStatic(L"立方体", InspectorMode::Model, kPanelPad, y, kPanelField, 18);
        return true;
    }

    void InspectorPanel::layout(const PanelRect& rect)
    {
        m_rect = rect;

        if (m_parent == nullptr)
        {
            return;
        }

        const int tabX[3] = { kTabMaterialX, kTabLightingX, kTabModelX };
        for (std::size_t index = 0; index < m_tabs.size() && index < 3; ++index)
        {
            ::MoveWindow(m_tabs[index],
                         rect.x + tabX[index],
                         rect.y + kTabTop,
                         kTabWidth,
                         kTabHeight,
                         TRUE);
        }

        for (const Placement& placement : m_placements)
        {
            ::MoveWindow(placement.handle,
                         rect.x + placement.x,
                         rect.y + placement.y,
                         placement.width,
                         placement.height,
                         TRUE);
        }

        applyVisibility();
    }

    void InspectorPanel::setMode(InspectorMode mode)
    {
        m_mode = mode;
        applyVisibility();
    }

    void InspectorPanel::setVisible(bool visible)
    {
        m_visible = visible;
        applyVisibility();
    }

    void InspectorPanel::applyVisibility()
    {
        if (m_parent == nullptr)
        {
            return;
        }

        const int activeGroup = static_cast<int>(m_mode);

        for (int groupIndex = 0; groupIndex < 3; ++groupIndex)
        {
            const bool show = m_visible && groupIndex == activeGroup;
            for (HWND handle : m_groupHandles[groupIndex])
            {
                ::ShowWindow(handle, show ? SW_SHOW : SW_HIDE);
            }
        }

        for (HWND tab : m_tabs)
        {
            ::ShowWindow(tab, m_visible ? SW_SHOW : SW_HIDE);
        }
    }

    void InspectorPanel::loadMaterial(const MaterialSettings& material)
    {
        setItemText(m_parent, kPanelMatAlbedoR, panelScalar(material.albedo[0]));
        setItemText(m_parent, kPanelMatAlbedoG, panelScalar(material.albedo[1]));
        setItemText(m_parent, kPanelMatAlbedoB, panelScalar(material.albedo[2]));
        setItemText(m_parent, kPanelMatMetallic, panelScalar(material.metallic));
        setItemText(m_parent, kPanelMatRoughness, panelScalar(material.roughness));
        setItemText(m_parent, kPanelMatAo, panelScalar(material.ambientOcclusion));
        setItemText(m_parent, kPanelMatEmissive, panelScalar(material.emissive));

        m_texturePaths[0] = material.albedoMap;
        m_texturePaths[1] = material.normalMap;
        m_texturePaths[2] = material.ormMap;

        setItemText(m_parent, kPatchAlbedoPath, wideOfUtf8(material.albedoMap));
        setItemText(m_parent, kPatchNormalPath, wideOfUtf8(material.normalMap));
        setItemText(m_parent, kPatchOrmPath, wideOfUtf8(material.ormMap));

        refreshTextureRow(TextureSlot::Albedo);
        refreshTextureRow(TextureSlot::Normal);
        refreshTextureRow(TextureSlot::Orm);
    }

    MaterialSettings InspectorPanel::readMaterial() const
    {
        MaterialSettings material;

        material.albedo[0] = std::clamp(panelParseScalar(getItemText(m_parent, kPanelMatAlbedoR), material.albedo[0]), 0.0f, 1.0f);
        material.albedo[1] = std::clamp(panelParseScalar(getItemText(m_parent, kPanelMatAlbedoG), material.albedo[1]), 0.0f, 1.0f);
        material.albedo[2] = std::clamp(panelParseScalar(getItemText(m_parent, kPanelMatAlbedoB), material.albedo[2]), 0.0f, 1.0f);
        material.metallic = std::clamp(panelParseScalar(getItemText(m_parent, kPanelMatMetallic), material.metallic), 0.0f, 1.0f);
        material.roughness = std::clamp(panelParseScalar(getItemText(m_parent, kPanelMatRoughness), material.roughness), 0.04f, 1.0f);
        material.ambientOcclusion = std::clamp(panelParseScalar(getItemText(m_parent, kPanelMatAo), material.ambientOcclusion), 0.0f, 1.0f);
        material.emissive = std::clamp(panelParseScalar(getItemText(m_parent, kPanelMatEmissive), material.emissive), 0.0f, 8.0f);

        material.albedoMap = utf8OfWide(getItemText(m_parent, kPatchAlbedoPath));
        material.normalMap = utf8OfWide(getItemText(m_parent, kPatchNormalPath));
        material.ormMap = utf8OfWide(getItemText(m_parent, kPatchOrmPath));
        return material;
    }

    void InspectorPanel::loadLighting(const LightingSettings& lighting)
    {
        setItemText(m_parent, kPanelLightAmbientR, panelScalar(lighting.ambient[0]));
        setItemText(m_parent, kPanelLightAmbientG, panelScalar(lighting.ambient[1]));
        setItemText(m_parent, kPanelLightAmbientB, panelScalar(lighting.ambient[2]));

        const LightSource* directional = nullptr;
        const LightSource* points[8] = {};
        int pointCount = 0;

        for (int index = 0; index < lighting.lightCount && index < kMaxLightSources; ++index)
        {
            const LightSource& source = lighting.lights[index];
            if (source.type == LightSource::Type::Directional)
            {
                if (directional == nullptr)
                {
                    directional = &source;
                }
                continue;
            }

            if (pointCount < 8)
            {
                points[pointCount++] = &source;
            }
        }

        setItemText(m_parent, kPanelLightDirX, panelScalar(directional != nullptr ? directional->direction[0] : -0.35f));
        setItemText(m_parent, kPanelLightDirY, panelScalar(directional != nullptr ? directional->direction[1] : -0.62f));
        setItemText(m_parent, kPanelLightDirZ, panelScalar(directional != nullptr ? directional->direction[2] : -0.70f));
        setItemText(m_parent, kPanelLightDirR, panelScalar(directional != nullptr ? directional->color[0] : 1.0f));
        setItemText(m_parent, kPanelLightDirG, panelScalar(directional != nullptr ? directional->color[1] : 1.0f));
        setItemText(m_parent, kPanelLightDirB, panelScalar(directional != nullptr ? directional->color[2] : 1.0f));
        setItemText(m_parent, kPanelLightDirIntensity, panelScalar(directional != nullptr ? directional->intensity : 0.85f));

        for (int index = 0; index < 8; ++index)
        {
            const LightSource* source = (index < pointCount) ? points[index] : nullptr;
            float values[kLightPointValues] = {};

            if (source != nullptr)
            {
                for (int axis = 0; axis < 3; ++axis)
                {
                    values[axis] = source->position[axis];
                    values[3 + axis] = source->color[axis];
                }
                values[6] = source->intensity;
                values[7] = source->range;
            }
            else
            {
                values[3] = 1.0f;
                values[4] = 1.0f;
                values[5] = 1.0f;
                values[7] = 8.0f;
            }

            for (int field = 0; field < kLightPointValues; ++field)
            {
                setItemText(m_parent, static_cast<WORD>(pointLightId(index, field)), panelScalar(values[field]));
            }
        }
    }

    LightingSettings InspectorPanel::readLighting() const
    {
        LightingSettings lighting;

        lighting.ambient[0] = std::clamp(panelParseScalar(getItemText(m_parent, kPanelLightAmbientR), lighting.ambient[0]), 0.0f, 4.0f);
        lighting.ambient[1] = std::clamp(panelParseScalar(getItemText(m_parent, kPanelLightAmbientG), lighting.ambient[1]), 0.0f, 4.0f);
        lighting.ambient[2] = std::clamp(panelParseScalar(getItemText(m_parent, kPanelLightAmbientB), lighting.ambient[2]), 0.0f, 4.0f);

        lighting.lightCount = 0;

        LightSource& directional = lighting.lights[lighting.lightCount++];
        directional = LightSource{};
        directional.type = LightSource::Type::Directional;
        directional.direction[0] = panelParseScalar(getItemText(m_parent, kPanelLightDirX), -0.35f);
        directional.direction[1] = panelParseScalar(getItemText(m_parent, kPanelLightDirY), -0.62f);
        directional.direction[2] = panelParseScalar(getItemText(m_parent, kPanelLightDirZ), -0.70f);
        directional.color[0] = std::clamp(panelParseScalar(getItemText(m_parent, kPanelLightDirR), 1.0f), 0.0f, 8.0f);
        directional.color[1] = std::clamp(panelParseScalar(getItemText(m_parent, kPanelLightDirG), 1.0f), 0.0f, 8.0f);
        directional.color[2] = std::clamp(panelParseScalar(getItemText(m_parent, kPanelLightDirB), 1.0f), 0.0f, 8.0f);
        directional.intensity = std::clamp(panelParseScalar(getItemText(m_parent, kPanelLightDirIntensity), 0.85f), 0.0f, 32.0f);
        directional.range = 0.0f;

        for (int index = 0; index < 8 && lighting.lightCount < kMaxLightSources; ++index)
        {
            LightSource& source = lighting.lights[lighting.lightCount];
            source = LightSource{};
            source.type = LightSource::Type::Point;

            for (int field = 0; field < kLightPointValues; ++field)
            {
                const float value = panelParseScalar(getItemText(m_parent, static_cast<WORD>(pointLightId(index, field))), 0.0f);
                if (field < 3)
                {
                    source.position[field] = value;
                }
                else if (field < 6)
                {
                    source.color[field - 3] = std::clamp(value, 0.0f, 8.0f);
                }
                else if (field == 6)
                {
                    source.intensity = std::clamp(value, 0.0f, 32.0f);
                }
                else
                {
                    source.range = std::clamp(value, 0.05f, 200.0f);
                }
            }

            ++lighting.lightCount;
        }

        return lighting;
    }

    void InspectorPanel::loadModelView(const ModelViewState& view)
    {
        setControlFloat(m_parent, kPanelModelScale, view.scale);
        setControlFloat(m_parent, kPanelModelYaw, view.yaw);
        setControlFloat(m_parent, kPanelModelPitch, view.pitch);
        setControlFloat(m_parent, kPanelModelZoom, view.zoom);

        HWND checkbox = ::GetDlgItem(m_parent, kPanelModelAutoRotate);
        if (checkbox != nullptr)
        {
            ::SendMessageW(checkbox, BM_SETCHECK, view.autoRotate ? BST_CHECKED : BST_UNCHECKED, 0);
        }
    }

    ModelViewState InspectorPanel::readModelView() const
    {
        ModelViewState view;
        view.scale = std::clamp(controlFloat(m_parent, kPanelModelScale, 1.0f), 0.05f, 12.0f);
        view.yaw = controlFloat(m_parent, kPanelModelYaw, 0.0f);
        view.pitch = std::clamp(controlFloat(m_parent, kPanelModelPitch, 0.0f), -89.0f, 89.0f);
        view.zoom = std::clamp(controlFloat(m_parent, kPanelModelZoom, 1.0f), 0.25f, 4.0f);

        HWND checkbox = ::GetDlgItem(m_parent, kPanelModelAutoRotate);
        view.autoRotate = (checkbox != nullptr) &&
                          (::SendMessageW(checkbox, BM_GETCHECK, 0, 0) == BST_CHECKED);
        return view;
    }

    void InspectorPanel::setModelSummary(const std::wstring& text)
    {
        if (m_modelSummary != nullptr)
        {
            ::SetWindowTextW(m_modelSummary, text.c_str());
        }
    }

    void InspectorPanel::setTexturePath(TextureSlot slot, const std::string& utf8Path)
    {
        m_texturePaths[static_cast<int>(slot)] = utf8Path;

        // 路径框必须同步刷新：否则浏览完成后用户只看到空框，readMaterial 回读也是空串
        const int fieldIds[] = { static_cast<int>(kPatchAlbedoPath),
                                 static_cast<int>(kPatchNormalPath),
                                 static_cast<int>(kPatchOrmPath) };
        const int index = static_cast<int>(slot);
        if (m_parent != nullptr && index >= 0 && index < 3)
        {
            HWND field = ::GetDlgItem(m_parent, fieldIds[index]);
            if (field != nullptr)
            {
                const std::wstring text = utf8Path.empty() ? std::wstring() : widen(utf8Path);
                ::SetWindowTextW(field, text.c_str());
            }
        }

        refreshTextureRow(slot);
    }

    std::string InspectorPanel::texturePath(TextureSlot slot) const
    {
        return m_texturePaths[static_cast<int>(slot)];
    }

    void InspectorPanel::refreshTextureRow(TextureSlot slot)
    {
        HWND target = nullptr;
        switch (slot)
        {
        case TextureSlot::Albedo:
            target = m_albedoInfo;
            break;
        case TextureSlot::Normal:
            target = m_normalInfo;
            break;
        case TextureSlot::Orm:
            target = m_ormInfo;
            break;
        }

        if (target == nullptr)
        {
            return;
        }

        const std::size_t index = static_cast<std::size_t>(slot);
        const std::string& path = m_texturePaths[index];
        const std::wstring& renderStatus = m_textureRenderStatus[index];

        // 渲染侧状态优先：它区分「磁盘上有这张图」和「GPU 真的采到了」
        const auto appendRenderStatus = [&](const std::wstring& text)
        {
            if (renderStatus.empty())
            {
                ::SetWindowTextW(target, text.c_str());
                return;
            }

            const std::wstring merged = text + L"　渲染：" + renderStatus;
            ::SetWindowTextW(target, merged.c_str());
        };

        if (path.empty())
        {
            appendRenderStatus(L"未指定贴图（采样使用 1x1 默认纹理）");
            return;
        }

        const TextureSlotInfo info = queryTexture(path);
        if (!info.exists)
        {
            appendRenderStatus(L"文件不存在：" + widen(path));
            return;
        }

        const std::uint64_t kilobytes = (info.fileSize + 1023) / 1024;
        std::wstring description;
        if (info.width > 0 && info.height > 0)
        {
            description = std::to_wstring(info.width) + L" x " + std::to_wstring(info.height);
        }
        else
        {
            description = L"尺寸未知";
        }

        description += L"　";
        description += widen(info.format.empty() ? std::string("未知格式") : info.format);
        description += L"　";
        description += std::to_wstring(kilobytes);
        description += L" KB　";
        description += std::filesystem::u8path(path).filename().wstring();

        appendRenderStatus(description);
    }

    void InspectorPanel::setTextureRenderStatus(TextureSlot slot, const std::wstring& text)
    {
        const std::size_t index = static_cast<std::size_t>(slot);
        if (index >= 3)
        {
            return;
        }

        if (m_textureRenderStatus[index] == text)
        {
            return;
        }

        m_textureRenderStatus[index] = text;
        refreshTextureRow(slot);
    }

} // namespace vk::engine