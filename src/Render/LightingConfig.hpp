#pragma once

// 光源配置的纯数据层（与 HighlightConfig 同思路：手写极简 XML，不引入第三方库）
//
// 外部文件结构：
//   <lighting>
//     <ambient r="..." g="..." b="..." />
//     <light type="directional" dirX="..." dirY="..." dirZ="..." r="..." g="..." b="..." intensity="..." />
//     <light type="point" x="..." y="..." z="..." r="..." g="..." b="..." intensity="..." range="..." />
//   </lighting>
//
// 着色器侧的约定（std140 UBO，set 0 / binding 0）：
//   vec4 cameraPos
//   vec4 ambient（rgb = 环境色，a = 环境强度，这里固定 1.0）
//   vec4 lightPosType[8]（xyz = 位置或方向，w = 0 方向光 / 1 点光）
//   vec4 lightColorIntensity[8]（rgb = 颜色，a = 强度）
//   int  lightCount
// 所以这里的所有光都要先换算到「世界空间方向 / 位置」，再喂给 UBO。

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cwctype>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "Core/FileSystem.hpp"
#include "Core/Log.hpp"

namespace vk::engine
{
    // 着色器里数组固定 8 份，配置多了会被截断（只警告，不失败）
    constexpr int kMaxLightSources = 8;

    struct LightSource
    {
        enum class Type
        {
            Directional = 0,
            Point = 1
        };

        Type type = Type::Directional;

        // 方向光：光线的「行进方向」（从光源射向场景）
        // 点光源：世界空间位置
        float direction[3]{ 0.0f, 0.0f, -1.0f };
        float position[3]{ 0.0f, 0.0f, 0.0f };

        float color[3]{ 1.0f, 1.0f, 1.0f };
        float intensity = 1.0f;

        // 点光衰减参考距离：range 越小时衰减越快（着色器用 1/d^2 归一）
        float range = 8.0f;
    };

    struct LightingSettings
    {
        float ambient[3]{ 0.08f, 0.09f, 0.12f };

        std::array<LightSource, kMaxLightSources> lights{};
        int lightCount = 0;

        // 最近一次加载位置，仅用于日志 / 状态栏
        Path loadedFrom;
    };

    namespace lighting_detail
    {
        inline std::string lowerCopy(const std::string& text)
        {
            std::string result = text;
            std::transform(result.begin(), result.end(), result.begin(), [](unsigned char ch)
                           { return static_cast<char>(std::tolower(ch)); });
            return result;
        }

        inline bool isSpace(char ch)
        {
            return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
        }

        inline float toFloat(const std::string& text, float fallback)
        {
            if (text.empty())
            {
                return fallback;
            }

            char* end = nullptr;
            const float value = std::strtof(text.c_str(), &end);
            if (end == text.c_str())
            {
                return fallback;
            }

            return value;
        }

        // 把 "name="value" name2='value2' name3=value3" 拆成键值对。
        // 只做最必要的词法处理：引号内的值原样返回，不处理实体（配置里用不到）。
        inline void splitAttributes(const std::string& body,
                                    std::vector<std::pair<std::string, std::string>>& out)
        {
            std::size_t index = 0;

            // 跳过元素名（可能带 namespace）
            while (index < body.size() && !isSpace(body[index]))
            {
                ++index;
            }

            while (index < body.size())
            {
                while (index < body.size() && isSpace(body[index]))
                {
                    ++index;
                }

                if (index >= body.size())
                {
                    break;
                }

                std::string name;
                while (index < body.size() && body[index] != '=' && !isSpace(body[index]))
                {
                    name.push_back(body[index]);
                    ++index;
                }

                while (index < body.size() && isSpace(body[index]))
                {
                    ++index;
                }

                if (index >= body.size() || body[index] != '=')
                {
                    // 不是属性（比如自闭合标签里的 '/'），跳过当前 token 继续
                    continue;
                }

                ++index;
                while (index < body.size() && isSpace(body[index]))
                {
                    ++index;
                }

                std::string value;
                if (index < body.size() && (body[index] == '"' || body[index] == '\''))
                {
                    const char quote = body[index++];
                    while (index < body.size() && body[index] != quote)
                    {
                        value.push_back(body[index]);
                        ++index;
                    }
                    if (index < body.size())
                    {
                        ++index;
                    }
                }
                else
                {
                    while (index < body.size() && !isSpace(body[index]))
                    {
                        value.push_back(body[index]);
                        ++index;
                    }
                }

                if (!name.empty())
                {
                    out.emplace_back(std::move(name), std::move(value));
                }
            }
        }

        inline const std::string* find(const std::vector<std::pair<std::string, std::string>>& attributes,
                                       const std::string& name)
        {
            for (const auto& item : attributes)
            {
                if (item.first == name)
                {
                    return &item.second;
                }
            }
            return nullptr;
        }

        inline float numeric(const std::vector<std::pair<std::string, std::string>>& attributes,
                             const std::string& name,
                             float fallback)
        {
            const std::string* raw = find(attributes, name);
            if (raw == nullptr)
            {
                return fallback;
            }
            return toFloat(*raw, fallback);
        }

        inline void readColor(const std::vector<std::pair<std::string, std::string>>& attributes,
                              float* color)
        {
            color[0] = numeric(attributes, "r", color[0]);
            color[1] = numeric(attributes, "g", color[1]);
            color[2] = numeric(attributes, "b", color[2]);
        }

        inline void clampUnit(float* value)
        {
            *value = std::max(0.0f, std::min(*value, 1.0f));
        }

        inline void sanitize(LightingSettings& settings)
        {
            settings.lightCount = std::max(0, std::min(settings.lightCount, kMaxLightSources));
            for (int index = 0; index < settings.lightCount; ++index)
            {
                LightSource& light = settings.lights[static_cast<std::size_t>(index)];
                for (float& channel : light.color)
                {
                    clampUnit(&channel);
                }
                light.intensity = std::max(0.0f, light.intensity);
                light.range = std::max(0.05f, light.range);

                // 方向光必须归一，否则强度和角度会一起放大
                if (light.type == LightSource::Type::Directional)
                {
                    const float length = std::sqrt(light.direction[0] * light.direction[0] +
                                                   light.direction[1] * light.direction[1] +
                                                   light.direction[2] * light.direction[2]);
                    if (length > 1.0e-4f)
                    {
                        for (float& component : light.direction)
                        {
                            component /= length;
                        }
                    }
                    else
                    {
                        light.direction[0] = 0.0f;
                        light.direction[1] = 0.0f;
                        light.direction[2] = -1.0f;
                    }
                }
            }
        }
    } // namespace lighting_detail

    inline std::string defaultLightingXml()
    {
        return std::string(
            "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
            "<lighting>\n"
            "  <!-- 环境光：线性光之外的整体填充，rgb 直接相加 -->\n"
            "  <ambient r=\"0.08\" g=\"0.09\" b=\"0.12\" />\n"
            "\n"
            "  <!-- 方向光：dirX/dirY/dirZ 是光线行进方向（从光射向物体） -->\n"
            "  <light type=\"directional\" dirX=\"-0.35\" dirY=\"-0.62\" dirZ=\"-0.70\"\n"
            "         r=\"1.0\" g=\"0.96\" b=\"0.88\" intensity=\"0.85\" />\n"
            "\n"
            "  <!-- 点光源：x/y/z 是世界空间位置，range 控制衰减速度 -->\n"
            "  <light type=\"point\" x=\"1.9\" y=\"1.4\" z=\"2.2\"\n"
            "         r=\"0.30\" g=\"0.62\" b=\"1.0\" intensity=\"1.6\" range=\"9\" />\n"
            "  <light type=\"point\" x=\"-1.9\" y=\"-0.9\" z=\"1.6\"\n"
            "         r=\"1.0\" g=\"0.45\" b=\"0.28\" intensity=\"1.0\" range=\"8\" />\n"
            "</lighting>\n");
    }

    inline LightingSettings defaultLightingSettings()
    {
        LightingSettings settings{};

        LightSource directional;
        directional.type = LightSource::Type::Directional;
        directional.direction[0] = -0.35f;
        directional.direction[1] = -0.62f;
        directional.direction[2] = -0.70f;
        directional.color[0] = 1.0f;
        directional.color[1] = 0.96f;
        directional.color[2] = 0.88f;
        directional.intensity = 0.85f;
        settings.lights[settings.lightCount++] = directional;

        LightSource pointKey;
        pointKey.type = LightSource::Type::Point;
        pointKey.position[0] = 1.9f;
        pointKey.position[1] = 1.4f;
        pointKey.position[2] = 2.2f;
        pointKey.color[0] = 0.30f;
        pointKey.color[1] = 0.62f;
        pointKey.color[2] = 1.0f;
        pointKey.intensity = 1.6f;
        pointKey.range = 9.0f;
        settings.lights[settings.lightCount++] = pointKey;

        LightSource pointFill;
        pointFill.type = LightSource::Type::Point;
        pointFill.position[0] = -1.9f;
        pointFill.position[1] = -0.9f;
        pointFill.position[2] = 1.6f;
        pointFill.color[0] = 1.0f;
        pointFill.color[1] = 0.45f;
        pointFill.color[2] = 0.28f;
        pointFill.intensity = 1.0f;
        pointFill.range = 8.0f;
        settings.lights[settings.lightCount++] = pointFill;

        lighting_detail::sanitize(settings);
        return settings;
    }

    // 只认 <ambient> 与 <light>，其余标签（含注释、声明）一律跳过
    inline bool parseLightingXml(const std::string& xml, LightingSettings& settings, std::string& error)
    {
        if (xml.empty())
        {
            error = "配置内容为空";
            return false;
        }

        LightingSettings parsed{};
        bool hasAmbient = false;
        int lightNodes = 0;

        std::size_t cursor = 0;
        while (true)
        {
            const std::size_t open = xml.find('<', cursor);
            if (open == std::string::npos)
            {
                break;
            }

            const std::size_t close = xml.find('>', open);
            if (close == std::string::npos)
            {
                break;
            }

            const std::string body = xml.substr(open + 1, close - open - 1);
            cursor = close + 1;

            if (body.empty() || body[0] == '!' || body[0] == '?' || body[0] == '/')
            {
                continue;
            }

            std::size_t nameEnd = 0;
            while (nameEnd < body.size() && !lighting_detail::isSpace(body[nameEnd]))
            {
                ++nameEnd;
            }

            const std::string name = lighting_detail::lowerCopy(body.substr(0, nameEnd));
            std::vector<std::pair<std::string, std::string>> attributes;

            if (nameEnd < body.size())
            {
                lighting_detail::splitAttributes(body.substr(nameEnd), attributes);
            }

            if (name == "ambient")
            {
                lighting_detail::readColor(attributes, parsed.ambient);
                for (float& channel : parsed.ambient)
                {
                    lighting_detail::clampUnit(&channel);
                }
                hasAmbient = true;
                continue;
            }

            if (name != "light")
            {
                continue;
            }

            ++lightNodes;
            if (parsed.lightCount >= kMaxLightSources)
            {
                continue;
            }

            const std::string* typeText = lighting_detail::find(attributes, "type");
            const std::string type = typeText != nullptr ? lighting_detail::lowerCopy(*typeText) : std::string("directional");

            LightSource light;
            light.type = (type == "point" || type == "omni" || type == "spot") ? LightSource::Type::Point
                                                                               : LightSource::Type::Directional;

            if (light.type == LightSource::Type::Point)
            {
                light.position[0] = lighting_detail::numeric(attributes, "x", 0.0f);
                light.position[1] = lighting_detail::numeric(attributes, "y", -1.0f);
                light.position[2] = lighting_detail::numeric(attributes, "z", 0.0f);
                light.range = lighting_detail::numeric(attributes, "range", 8.0f);
            }
            else
            {
                light.direction[0] = lighting_detail::numeric(attributes, "dirX", -0.4f);
                light.direction[1] = lighting_detail::numeric(attributes, "dirY", -0.7f);
                light.direction[2] = lighting_detail::numeric(attributes, "dirZ", -0.6f);
            }

            light.color[0] = 1.0f;
            light.color[1] = 1.0f;
            light.color[2] = 1.0f;
            lighting_detail::readColor(attributes, light.color);
            light.intensity = lighting_detail::numeric(attributes, "intensity", 1.0f);

            parsed.lights[static_cast<std::size_t>(parsed.lightCount)] = light;
            ++parsed.lightCount;
        }

        if (lightNodes == 0)
        {
            error = "没有可用的 <light> 节点";
            return false;
        }

        if (parsed.lightCount < lightNodes)
        {
            logWarning("光照配置包含 %d 个 <light>，只取前 %d 个（着色器数组上限）",
                       lightNodes, parsed.lightCount);
        }

        if (!hasAmbient)
        {
            logWarning("光照配置缺少 <ambient>，环境光沿用默认值");
        }

        lighting_detail::sanitize(parsed);
        parsed.loadedFrom = settings.loadedFrom;
        settings = parsed;
        return true;
    }

    inline bool loadLightingConfig(const Path& filePath, LightingSettings& settings, std::string& error)
    {
        const std::string raw = readTextFile(filePath);
        if (raw.empty())
        {
            error = "配置文件为空或不可读";
            return false;
        }

        return parseLightingXml(raw, settings, error);
    }

    struct LightingLoad
    {
        bool loaded = false;         // 从既有文件读到
        bool createdDefault = false; // 本次新建了默认配置
        Path path;
    };

    // 探测顺序与 highlight.xml 完全一致，保证同一个 config 目录下的两份配置一起被找到
    inline LightingLoad loadOrCreateDefaultLighting(LightingSettings& settings)
    {
        LightingLoad result{};

        std::error_code currentError;
        const Path workingDirectory = std::filesystem::current_path(currentError);
        const Path exeDirectory = executableDirectory();

        std::vector<Path> candidates;
        auto addRelative = [&candidates](const Path& base, const wchar_t* relative)
        {
            if (base.empty())
            {
                return;
            }
            candidates.push_back(base / relative);
        };

        addRelative(exeDirectory, L"config/lighting.xml");
        addRelative(exeDirectory, L"lighting.xml");
        addRelative(exeDirectory, L"../../../config/lighting.xml");
        addRelative(exeDirectory, L"../../../../config/lighting.xml");
        addRelative(workingDirectory, L"config/lighting.xml");
        addRelative(workingDirectory, L"lighting.xml");
        addRelative(workingDirectory, L"../config/lighting.xml");

        std::vector<std::wstring> visited;

        for (const Path& candidate : candidates)
        {
            if (candidate.empty())
            {
                continue;
            }

            std::wstring key = candidate.lexically_normal().wstring();
            std::transform(key.begin(), key.end(), key.begin(), [](wchar_t ch)
                           { return static_cast<wchar_t>(std::towlower(ch)); });

            if (std::find(visited.begin(), visited.end(), key) != visited.end())
            {
                continue;
            }
            visited.push_back(key);

            std::error_code probeError;
            if (!std::filesystem::exists(candidate, probeError) || probeError)
            {
                continue;
            }

            std::string error;
            if (loadLightingConfig(candidate, settings, error))
            {
                settings.loadedFrom = candidate;
                result.loaded = true;
                result.path = candidate;
                logInfo("光照配置：%s（%d 个光源，环境光 %.2f/%.2f/%.2f）",
                        displayPath(candidate).c_str(),
                        settings.lightCount,
                        settings.ambient[0], settings.ambient[1], settings.ambient[2]);
                return result;
            }

            logWarning("光照配置解析失败（%s）：%s", displayPath(candidate).c_str(), error.c_str());
        }

        const Path target = exeDirectory.empty() ? Path(L"config/lighting.xml")
                                                 : (exeDirectory / L"config" / L"lighting.xml");

        std::error_code createError;
        std::filesystem::create_directories(target.parent_path(), createError);

        settings = defaultLightingSettings();
        settings.loadedFrom.clear();
        result.path = target;

        if (writeTextFile(target, defaultLightingXml()))
        {
            result.createdDefault = true;
            logInfo("未找到光照配置，已生成默认文件：%s", displayPath(target).c_str());
        }
        else
        {
            logWarning("默认光照配置写入失败，仅在内存中使用默认光源：%s", displayPath(target).c_str());
        }

        return result;
    }

} // namespace vk::engine