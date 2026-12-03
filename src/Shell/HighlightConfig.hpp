#pragma once

#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

#include "Core/FileSystem.hpp"

namespace vk::engine
{
    // ---------------------------------------------------------------------------
    // 语法高亮的纯数据层（不依赖任何 Win32 控件，便于单独测试）
    //
    // 设计约束：
    //   1. 不引入第三方库，XML 用轻量手写解析器（只认 <style> / <word> 两种结构）；
    //   2. 关键字与配色全部来自外部 config/highlight.xml，程序里只保留一份默认值；
    //   3. 分词结果用「字符区间」表达，正好对应 RichEdit 的字符索引（UTF-16 码位），
    //      交给 EM_SETCHARFORMAT 时可原样使用。
    // ---------------------------------------------------------------------------

    struct HighlightColor
    {
        std::uint8_t red = 214;
        std::uint8_t green = 219;
        std::uint8_t blue = 228;
    };

    enum class TokenStyle
    {
        Keyword = 0,
        Type,
        Number,
        Comment,
        String,
        Preprocessor,
        Plain,
        Count
    };

    constexpr int kHighlightStyleCount = static_cast<int>(TokenStyle::Count);

    inline int styleIndexOf(TokenStyle style)
    {
        return static_cast<int>(style);
    }

    struct HighlightStyle
    {
        HighlightColor color{};
        bool bold = false;
    };

    struct HighlightConfig
    {
        // 六种具名风格的当前取值（Plain 也占一格，作为整篇默认字符色）
        HighlightStyle styles[kHighlightStyleCount]{};
        std::unordered_set<std::wstring> keywords;
        std::unordered_set<std::wstring> types;

        // 最近一次成功加载的位置；仅用于日志与状态栏提示
        Path loadedFrom;
    };

    struct HighlightToken
    {
        std::size_t start = 0;
        std::size_t length = 0;
        TokenStyle style = TokenStyle::Plain;
    };

    // 默认配置的 XML 文本（首次运行、配置文件损坏时落盘的内容）
    std::wstring defaultHighlightXml();

    // <highlight>
    //   <style name="keyword" color="#C792EA" bold="true">
    //     <word>void</word> ...
    //   </style>
    // </highlight>
    bool parseHighlightXml(const std::wstring& xml, HighlightConfig& config, std::string& error);

    bool loadHighlightConfig(const Path& filePath, HighlightConfig& config, std::string& error);

    struct HighlightConfigLoad
    {
        bool loaded = false;        // 是否从既有文件读到
        bool createdDefault = false; // 本次是否新建了默认配置文件
        Path path;
    };

    // 依次探测：exe/config、exe、exe 上三级/config、cwd/config、cwd。
    // 全部不存在时在 exe/config 下生成默认文件，并返回其路径。
    HighlightConfigLoad loadOrCreateDefaultHighlightConfig(HighlightConfig& config);

    // 注释 / 字符串 / 预处理 / 数字内置识别，关键字与类型查配置表。
    void tokenizeShader(const std::wstring& text, const HighlightConfig& config,
                        std::vector<HighlightToken>& tokens);

} // namespace vk::engine