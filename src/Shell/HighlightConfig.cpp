#include "Shell/HighlightConfig.hpp"

#include <algorithm>
#include <cstddef>
#include <cwctype>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "Core/Log.hpp"

namespace vk::engine
{
    namespace
    {
        // 内置默认配置：首次启动写入 exe/config/highlight.xml，用户可直接改这份文件。
        // 关键字只收录常用 GLSL / HLSL 关键字与标量-向量-矩阵类型，避免误伤标识符。
        constexpr wchar_t kDefaultHighlightXml[] = LR"XML(<?xml version="1.0" encoding="utf-8"?>
<!-- Kuga Shader Studio 语法高亮配置
     修改后可用菜单「编辑 / 重新加载高亮配置」立即生效，无需重启。
     每种风格：name 为固定名称，color 为 #RRGGBB，bold 为 true / false，
     <word> 里的文本即该风格的关键字（大小写不敏感）。 -->
<highlight>
  <style name="keyword" color="#C792EA" bold="true">
    <word>void</word><word>bool</word><word>int</word><word>uint</word><word>float</word><word>double</word>
    <word>if</word><word>else</word><word>for</word><word>while</word><word>do</word>
    <word>break</word><word>continue</word><word>return</word><word>discard</word>
    <word>switch</word><word>case</word><word>default</word><word>struct</word><word>typedef</word>
    <word>uniform</word><word>buffer</word><word>shared</word><word>coherent</word><word>restrict</word>
    <word>readonly</word><word>writeonly</word><word>volatile</word><word>layout</word>
    <word>location</word><word>binding</word><word>set</word><word>offset</word><word>align</word>
    <word>push_constant</word><word>constant_id</word><word>flat</word><word>smooth</word>
    <word>noperspective</word><word>centroid</word><word>sample</word><word>invariant</word><word>precise</word>
    <word>highp</word><word>mediump</word><word>lowp</word><word>precision</word>
    <word>in</word><word>out</word><word>inout</word><word>const</word><word>static</word>
    <word>attribute</word><word>varying</word><word>extern</word><word>inline</word><word>namespace</word>
    <word>cbuffer</word><word>tbuffer</word><word>register</word><word>packoffset</word>
    <word>sampler</word><word>state</word><word>technique</word><word>pass</word>
    <word>compile</word><word>shader</word><word>numthreads</word><word>groupshared</word>
    <word>linear</word><word>nointerpolation</word><word>noperspective</word>
    <word>point</word><word>line</word><word>triangle</word><word>lineadj</word><word>triangleadj</word>
    <word>return</word>
  </style>
  <style name="type" color="#82AAFF" bold="false">
    <word>vec2</word><word>vec3</word><word>vec4</word><word>dvec2</word><word>dvec3</word><word>dvec4</word>
    <word>ivec2</word><word>ivec3</word><word>ivec4</word><word>uvec2</word><word>uvec3</word><word>uvec4</word>
    <word>bvec2</word><word>bvec3</word><word>bvec4</word>
    <word>mat2</word><word>mat3</word><word>mat4</word>
    <word>mat2x2</word><word>mat2x3</word><word>mat2x4</word><word>mat3x2</word><word>mat3x3</word><word>mat3x4</word>
    <word>mat4x2</word><word>mat4x3</word><word>mat4x4</word>
    <word>dmat2</word><word>dmat3</word><word>dmat4</word>
    <word>sampler1D</word><word>sampler2D</word><word>sampler3D</word><word>samplerCube</word>
    <word>sampler2DArray</word><word>sampler2DShadow</word><word>samplerCubeShadow</word>
    <word>isampler2D</word><word>usampler2D</word><word>sampler2DMS</word>
    <word>image2D</word><word>imageCube</word><word>texture2D</word><word>textureCube</word>
    <word>float2</word><word>float3</word><word>float4</word>
    <word>int2</word><word>int3</word><word>int4</word>
    <word>uint2</word><word>uint3</word><word>uint4</word>
    <word>bool2</word><word>bool3</word><word>bool4</word>
    <word>half</word><word>float2x2</word><word>float3x3</word><word>float4x4</word>
    <word>matrix</word><word>vector</word>
  </style>
  <style name="number" color="#F78C6C" bold="false"/>
  <style name="comment" color="#7F848E" bold="false"/>
  <style name="string" color="#C3E88D" bold="false"/>
  <style name="preprocessor" color="#FFCB6B" bold="false"/>
</highlight>
)XML";

        constexpr HighlightColor kDefaultPlain{214, 219, 228};

        bool isSpace(wchar_t ch)
        {
            return std::iswspace(static_cast<wint_t>(ch)) != 0;
        }

        std::wstring trimCopy(const std::wstring& value)
        {
            std::size_t begin = 0;
            std::size_t end = value.size();

            while (begin < end && isSpace(value[begin]))
            {
                ++begin;
            }
            while (end > begin && isSpace(value[end - 1]))
            {
                --end;
            }

            return value.substr(begin, end - begin);
        }

        std::wstring toLowerWide(std::wstring value)
        {
            for (wchar_t& ch : value)
            {
                ch = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(ch)));
            }
            return value;
        }

        std::wstring stripBom(std::wstring value)
        {
            if (!value.empty() && value.front() == L'\uFEFF')
            {
                value.erase(value.begin());
            }
            return value;
        }

        // 在 "<style ...>" 的头部文本里取属性值，支持双引号 / 单引号 / 无引号
        std::wstring attrValue(const std::wstring& header, const std::wstring& name)
        {
            std::size_t pos = 0;

            while ((pos = header.find(name, pos)) != std::wstring::npos)
            {
                const bool leftOk = (pos == 0) || isSpace(header[pos - 1]);
                std::size_t cursor = pos + name.size();

                while (cursor < header.size() && isSpace(header[cursor]))
                {
                    ++cursor;
                }

                if (!leftOk || cursor >= header.size() || header[cursor] != L'=')
                {
                    pos = cursor;
                    continue;
                }

                ++cursor;
                while (cursor < header.size() && isSpace(header[cursor]))
                {
                    ++cursor;
                }

                if (cursor >= header.size())
                {
                    return {};
                }

                const wchar_t quote = header[cursor];
                if (quote == L'"' || quote == L'\'')
                {
                    ++cursor;
                    const std::size_t end = header.find(quote, cursor);
                    if (end == std::wstring::npos)
                    {
                        return {};
                    }
                    return header.substr(cursor, end - cursor);
                }

                std::size_t end = cursor;
                while (end < header.size() && !isSpace(header[end]) && header[end] != L'/')
                {
                    ++end;
                }
                return header.substr(cursor, end - cursor);
            }

            return {};
        }

        int hexDigit(wchar_t ch)
        {
            if (ch >= L'0' && ch <= L'9') return static_cast<int>(ch - L'0');
            if (ch >= L'a' && ch <= L'f') return static_cast<int>(ch - L'a') + 10;
            if (ch >= L'A' && ch <= L'F') return static_cast<int>(ch - L'A') + 10;
            return -1;
        }

        bool parseColorText(const std::wstring& text, HighlightColor& color)
        {
            std::wstring value = trimCopy(text);
            if (value.empty() || value.front() != L'#')
            {
                return false;
            }

            value.erase(value.begin());
            if (value.size() != 6)
            {
                return false;
            }

            int digits[6] = {};
            for (std::size_t index = 0; index < 6; ++index)
            {
                digits[index] = hexDigit(value[index]);
                if (digits[index] < 0)
                {
                    return false;
                }
            }

            color.red = static_cast<std::uint8_t>(digits[0] * 16 + digits[1]);
            color.green = static_cast<std::uint8_t>(digits[2] * 16 + digits[3]);
            color.blue = static_cast<std::uint8_t>(digits[4] * 16 + digits[5]);
            return true;
        }

        bool parseBoldText(const std::wstring& text)
        {
            const std::wstring value = toLowerWide(trimCopy(text));
            return value == L"true" || value == L"1" || value == L"yes" || value == L"on";
        }

        bool styleNameToIndex(const std::wstring& name, TokenStyle& style)
        {
            const std::wstring key = toLowerWide(trimCopy(name));

            if (key == L"keyword") { style = TokenStyle::Keyword; return true; }
            if (key == L"type") { style = TokenStyle::Type; return true; }
            if (key == L"number") { style = TokenStyle::Number; return true; }
            if (key == L"comment") { style = TokenStyle::Comment; return true; }
            if (key == L"string") { style = TokenStyle::String; return true; }
            if (key == L"preprocessor") { style = TokenStyle::Preprocessor; return true; }

            return false;
        }

        bool startsWith(const std::wstring& text, std::size_t pos, const wchar_t* literal)
        {
            const std::size_t length = std::wcslen(literal);
            if (pos + length > text.size())
            {
                return false;
            }
            return text.compare(pos, length, literal) == 0;
        }
    }

    // ---------------------------------------------------------------------------
    // 默认值
    // ---------------------------------------------------------------------------
    std::wstring defaultHighlightXml()
    {
        return std::wstring(kDefaultHighlightXml);
    }

    void resetHighlightDefaults(HighlightConfig& config)
    {
        config = HighlightConfig{};

        HighlightStyle& keyword = config.styles[styleIndexOf(TokenStyle::Keyword)];
        keyword.color = HighlightColor{0xC7, 0x92, 0xEA};
        keyword.bold = true;

        HighlightStyle& type = config.styles[styleIndexOf(TokenStyle::Type)];
        type.color = HighlightColor{0x82, 0xAA, 0xFF};
        type.bold = false;

        HighlightStyle& number = config.styles[styleIndexOf(TokenStyle::Number)];
        number.color = HighlightColor{0xF7, 0x8C, 0x6C};
        number.bold = false;

        HighlightStyle& comment = config.styles[styleIndexOf(TokenStyle::Comment)];
        comment.color = HighlightColor{0x7F, 0x84, 0x8E};
        comment.bold = false;

        HighlightStyle& string = config.styles[styleIndexOf(TokenStyle::String)];
        string.color = HighlightColor{0xC3, 0xE8, 0x8D};
        string.bold = false;

        HighlightStyle& preprocessor = config.styles[styleIndexOf(TokenStyle::Preprocessor)];
        preprocessor.color = HighlightColor{0xFF, 0xCB, 0x6B};
        preprocessor.bold = false;

        HighlightStyle& plain = config.styles[styleIndexOf(TokenStyle::Plain)];
        plain.color = kDefaultPlain;
        plain.bold = false;
    }

    // ---------------------------------------------------------------------------
    // 轻量 XML：只认 <style> 与其内部的 <word>
    // ---------------------------------------------------------------------------
    bool parseHighlightXml(const std::wstring& xml, HighlightConfig& config, std::string& error)
    {
        error.clear();

        const std::wstring source = stripBom(xml);
        if (source.find(L"<style") == std::wstring::npos)
        {
            error = "未找到 <style> 节点";
            return false;
        }

        HighlightConfig parsed;
        resetHighlightDefaults(parsed);

        std::size_t pos = 0;
        int styleNodes = 0;

        while (pos < source.size())
        {
            const std::size_t open = source.find(L"<style", pos);
            if (open == std::wstring::npos)
            {
                break;
            }

            const std::size_t headerEnd = source.find(L'>', open);
            if (headerEnd == std::wstring::npos)
            {
                error = "<style> 标签未闭合";
                return false;
            }

            std::wstring header = source.substr(open + 6, headerEnd - open - 6);
            bool selfClosing = false;
            if (!header.empty() && header.back() == L'/')
            {
                selfClosing = true;
                header.pop_back();
            }

            std::size_t nextPos = headerEnd + 1;
            std::wstring body;

            if (!selfClosing)
            {
                const std::size_t close = source.find(L"</style>", headerEnd);
                if (close == std::wstring::npos)
                {
                    error = "</style> 缺失";
                    return false;
                }
                body = source.substr(headerEnd + 1, close - headerEnd - 1);
                nextPos = close + 8;
            }

            pos = nextPos;
            ++styleNodes;

            TokenStyle style = TokenStyle::Plain;
            if (!styleNameToIndex(attrValue(header, L"name"), style) || style == TokenStyle::Plain)
            {
                // 未具名的 <style> 跳过，不影响其它风格
                continue;
            }

            HighlightStyle& target = parsed.styles[styleIndexOf(style)];

            const std::wstring colorText = attrValue(header, L"color");
            if (!colorText.empty())
            {
                HighlightColor color{};
                if (parseColorText(colorText, color))
                {
                    target.color = color;
                }
                else
                {
                    error = "颜色值无效：" + toUtf8(colorText);
                }
            }

            const std::wstring boldText = attrValue(header, L"bold");
            if (!boldText.empty())
            {
                target.bold = parseBoldText(boldText);
            }

            const bool collectWords = (style == TokenStyle::Keyword || style == TokenStyle::Type);
            if (!collectWords)
            {
                continue;
            }

            std::unordered_set<std::wstring>& wordSet =
                (style == TokenStyle::Keyword) ? parsed.keywords : parsed.types;

            std::size_t cursor = 0;
            while (true)
            {
                const std::size_t wordOpen = body.find(L"<word>", cursor);
                if (wordOpen == std::wstring::npos)
                {
                    break;
                }

                const std::size_t contentStart = wordOpen + 6;
                const std::size_t wordClose = body.find(L"</word>", contentStart);
                if (wordClose == std::wstring::npos)
                {
                    break;
                }

                const std::wstring raw = trimCopy(body.substr(contentStart, wordClose - contentStart));
                if (!raw.empty())
                {
                    wordSet.insert(toLowerWide(raw));
                }

                cursor = wordClose + 7;
            }
        }

        if (styleNodes == 0)
        {
            error = "没有可用的 <style> 节点";
            return false;
        }

        parsed.loadedFrom = config.loadedFrom;
        config = std::move(parsed);
        return true;
    }

    bool loadHighlightConfig(const Path& filePath, HighlightConfig& config, std::string& error)
    {
        const std::string raw = readTextFile(filePath);
        if (raw.empty())
        {
            error = "配置文件为空或不可读";
            return false;
        }

        return parseHighlightXml(toWide(raw), config, error);
    }

    HighlightConfigLoad loadOrCreateDefaultHighlightConfig(HighlightConfig& config)
    {
        HighlightConfigLoad result{};

        std::vector<Path> candidates;
        std::error_code currentError;
        const Path workingDirectory = std::filesystem::current_path(currentError);
        const Path exeDirectory = executableDirectory();

        auto addRelative = [&candidates](const Path& base, const wchar_t* relative)
        {
            if (base.empty())
            {
                return;
            }
            candidates.push_back(base / relative);
        };

        // exe 同级优先（发布目录），再向上回退到源码树根，最后看当前工作目录
        addRelative(exeDirectory, L"config/highlight.xml");
        addRelative(exeDirectory, L"highlight.xml");
        addRelative(exeDirectory, L"../../../config/highlight.xml");
        addRelative(exeDirectory, L"../../../../config/highlight.xml");
        addRelative(workingDirectory, L"config/highlight.xml");
        addRelative(workingDirectory, L"highlight.xml");
        addRelative(workingDirectory, L"../config/highlight.xml");

        std::vector<std::wstring> visited;

        for (const Path& candidate : candidates)
        {
            if (candidate.empty())
            {
                continue;
            }

            const std::wstring key = toLowerWide(candidate.lexically_normal().wstring());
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
            if (loadHighlightConfig(candidate, config, error))
            {
                config.loadedFrom = candidate;
                result.loaded = true;
                result.path = candidate;
                logInfo("语法高亮配置：%s（%u 个关键字 / %u 个类型）",
                        displayPath(candidate).c_str(),
                        static_cast<unsigned>(config.keywords.size()),
                        static_cast<unsigned>(config.types.size()));
                return result;
            }

            logWarning("语法高亮配置解析失败（%s）：%s",
                       displayPath(candidate).c_str(),
                       error.c_str());
        }

        // 一个都没找到：把内置默认写到 exe/config/highlight.xml
        const Path target = exeDirectory.empty() ? Path(L"config/highlight.xml")
                                                 : (exeDirectory / L"config" / L"highlight.xml");

        std::error_code createError;
        std::filesystem::create_directories(target.parent_path(), createError);

        resetHighlightDefaults(config);
        config.loadedFrom.clear();

        result.path = target;

        if (writeTextFile(target, toUtf8(defaultHighlightXml())))
        {
            result.createdDefault = true;
            logInfo("未找到语法高亮配置，已生成默认文件：%s", displayPath(target).c_str());
        }
        else
        {
            logWarning("默认语法高亮配置写入失败：%s，本次使用内置默认值", displayPath(target).c_str());
        }

        return result;
    }

    // ---------------------------------------------------------------------------
    // 分词
    // ---------------------------------------------------------------------------
    namespace
    {
        bool isIdentifierStart(wchar_t ch)
        {
            return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || ch == L'_';
        }

        bool isIdentifierBody(wchar_t ch)
        {
            return isIdentifierStart(ch) || (ch >= L'0' && ch <= L'9');
        }

        bool isDigitChar(wchar_t ch)
        {
            return ch >= L'0' && ch <= L'9';
        }

        void addToken(std::vector<HighlightToken>& tokens, std::size_t start, std::size_t length, TokenStyle style)
        {
            if (length == 0)
            {
                return;
            }

            tokens.push_back(HighlightToken{start, length, style});
        }
    }

    void tokenizeShader(const std::wstring& text, const HighlightConfig& config,
                        std::vector<HighlightToken>& tokens)
    {
        tokens.clear();

        const std::size_t size = text.size();
        if (size == 0)
        {
            return;
        }

        tokens.reserve(size / 8 + 16);

        bool lineStart = true;
        std::size_t index = 0;

        while (index < size)
        {
            const wchar_t ch = text[index];

            // 行尾统一处理：RichEdit 的 EM_GETTEXTEX(GT_DEFAULT) 用 \r 作段落分隔，
            // 外部文件可能用 \n 或 \r\n，三者都必须视为换行，
            // 否则整篇会被并成一行，行首 '#' 会把全文吞成一条预处理指令（表现为全部同色）。
            if (ch == L'\n' || ch == L'\r')
            {
                lineStart = true;
                ++index;
                continue;
            }

            if (ch == L' ' || ch == L'\t')
            {
                ++index;
                continue;
            }

            // 行注释
            if (ch == L'/' && index + 1 < size && text[index + 1] == L'/')
            {
                const std::size_t start = index;
                while (index < size && text[index] != L'\n' && text[index] != L'\r')
                {
                    ++index;
                }
                addToken(tokens, start, index - start, TokenStyle::Comment);
                lineStart = true;
                continue;
            }

            // 块注释
            if (ch == L'/' && index + 1 < size && text[index + 1] == L'*')
            {
                const std::size_t start = index;
                index += 2;
                while (index + 1 < size && !(text[index] == L'*' && text[index + 1] == L'/'))
                {
                    ++index;
                }
                index = (index + 1 < size) ? (index + 2) : size;
                addToken(tokens, start, index - start, TokenStyle::Comment);
                lineStart = false;
                continue;
            }

            // 预处理：仅当 '#' 位于行首（允许前导空白）
            if (ch == L'#' && lineStart)
            {
                const std::size_t start = index;
                while (index < size && text[index] != L'\n' && text[index] != L'\r')
                {
                    ++index;
                }
                addToken(tokens, start, index - start, TokenStyle::Preprocessor);
                lineStart = false;
                continue;
            }

            // 字符串 / 字符字面量
            if (ch == L'"' || ch == L'\'')
            {
                const std::size_t start = index;
                const wchar_t quote = ch;
                ++index;

                while (index < size)
                {
                    if (text[index] == L'\\' && index + 1 < size)
                    {
                        index += 2;
                        continue;
                    }
                    if (text[index] == quote)
                    {
                        ++index;
                        break;
                    }
                    if (text[index] == L'\n' || text[index] == L'\r')
                    {
                        break;
                    }
                    ++index;
                }

                addToken(tokens, start, index - start, TokenStyle::String);
                lineStart = false;
                continue;
            }

            // 数字（含 1.0f / 0x1F / 1e-5 这类写法，简单吞并后续字母与小数点）
            if (isDigitChar(ch) || (ch == L'.' && index + 1 < size && isDigitChar(text[index + 1])))
            {
                const std::size_t start = index;

                while (index < size)
                {
                    const wchar_t current = text[index];
                    if ((current >= L'0' && current <= L'9') ||
                        (current >= L'a' && current <= L'z') ||
                        (current >= L'A' && current <= L'Z') ||
                        current == L'.' || current == L'_' ||
                        ((current == L'+' || current == L'-') &&
                         (text[index - 1] == L'e' || text[index - 1] == L'E')))
                    {
                        ++index;
                        continue;
                    }
                    break;
                }

                addToken(tokens, start, index - start, TokenStyle::Number);
                lineStart = false;
                continue;
            }

            // 标识符：查关键字 / 类型表
            if (isIdentifierStart(ch))
            {
                const std::size_t start = index;
                while (index < size && isIdentifierBody(text[index]))
                {
                    ++index;
                }

                const std::size_t length = index - start;
                if (length > 0 && length < 64)
                {
                    std::wstring word = text.substr(start, length);
                    word = toLowerWide(std::move(word));

                    if (config.keywords.find(word) != config.keywords.end())
                    {
                        addToken(tokens, start, length, TokenStyle::Keyword);
                    }
                    else if (config.types.find(word) != config.types.end())
                    {
                        addToken(tokens, start, length, TokenStyle::Type);
                    }
                }

                lineStart = false;
                continue;
            }

            ++index;
            lineStart = false;
        }
    }

} // namespace vk::engine