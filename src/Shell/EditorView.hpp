#pragma once

#include <Windows.h>

#include <optional>
#include <string>
#include <vector>

#include "Core/FileSystem.hpp"
#include "Shell/HighlightConfig.hpp"
#include "Shell/ViewLayout.hpp"

namespace vk::engine
{
    // 主窗口编辑分区的实现。
    //
    // 本次改造的三件事：
    //   1. 编辑控件从 "EDIT" 换成 RichEdit（msftedit.dll 的 RICHEDIT50W），
    //      用 EM_SETCHARFORMAT 做字符级着色，这是语法高亮的唯一可行路径；
    //   2. Tab 不再插入制表符，改为 4 个空格（缩进宽度按 4 个字符设定制表位）；
    //   3. 高亮规则（关键字 + 颜色）全部来自外部 config/highlight.xml，
    //      缺失时自动生成默认文件，菜单里可以「重新加载高亮配置」。
    //
    // 仍然保持的结构：编辑区只有自己一个控件，底部状态栏已经移除，
    // setStatus 保留只为兼容调用方，文本只进日志，界面不再渲染。
    class EditorView
    {
    public:
        EditorView() = default;
        ~EditorView();

        EditorView(const EditorView&) = delete;
        EditorView& operator=(const EditorView&) = delete;

        bool create(HWND parent);
        void destroy();

        void layout(const ViewLayout& viewLayout);
        void setStatus(const std::string& utf8Text, bool success);

        std::string text() const;
        void setText(const std::string& utf8Text);

        bool loadFrom(const Path& filePath);
        bool saveTo(const Path& filePath) const;

        // ---- 高亮 --------------------------------------------------------
        // 立即按当前配置重绘整篇（保存/恢复选区与滚动位置，不冻结重绘）
        void applyHighlight();

        // 重新从磁盘读取 highlight.xml，缺文件时回落到内置默认
        bool reloadHighlightConfig();

        const Path& highlightConfigPath() const { return m_highlight.loadedFrom; }
        std::size_t highlightKeywordCount() const { return m_highlight.keywords.size(); }

        // ---- 缩进 --------------------------------------------------------
        // 按花括号层级，用 4 个空格重排每行行首缩进，并去掉行尾空白；
        // 换行符原样保留，空行保持为空。返回是否有实际改动。
        bool formatIndentation();

        // 父窗口（主窗口）在 WndProc 中先转发到这里，用于深色配色等控件级消息
        std::optional<LRESULT> handleMessage(HWND window, UINT message, WPARAM wparam, LPARAM lparam);

        HWND handle() const { return m_editor; }
        bool ready() const { return m_editor != nullptr; }

        void focus() const;
        void selectAll() const;

    private:
        void createFont();
        HBRUSH brushOrDefault(HBRUSH brush, int stockObject) const;

        // ---- RichEdit 初始化 --------------------------------------------
        void setupRichEdit();
        // 只在控件创建后（文本为空）调用一次，设默认字体 / 字号 / 前景色
        void applyDefaultFormat();

        // ---- 高亮调度 ----------------------------------------------------
        void scheduleHighlight();
        void cancelHighlightTimer();

        // 增量着色入口：forceFull = true 时整篇重算，否则只重设样式发生变化的行
        void highlightContent(bool forceFull);
        void resetHighlightCache();

        // 为每行样式序列算一个指纹，位置与风格都参与，位置变化能检测出来
        std::vector<unsigned long long> fingerprintLines(const std::wstring& text,
                                                         std::vector<std::size_t>& lineStarts) const;

        // 只对 dirty 行设色：先恢复 plain，再把落在这些行的 token 逐个上色
        void paintDirtyLines(const std::wstring& text,
                             const std::vector<std::size_t>& lineStarts,
                             const std::vector<bool>& dirty);

        // 抽样读回字符颜色，写日志证明不止一种颜色
        void logColorStats();

        void resetCharFormat(long start, long length, TokenStyle style);

        // ---- Tab ---------------------------------------------------------
        void insertIndent();

        // ---- 文本辅助 ----------------------------------------------------
        std::wstring editorText() const;
        void setEditorText(const std::wstring& wideText);

        static LRESULT CALLBACK editorSubclassProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);

        HWND m_parent = nullptr;
        HWND m_editor = nullptr;

        HFONT m_font = nullptr;
        HBRUSH m_editBrush = nullptr;

        WNDPROC m_previousEditorProc = nullptr;

        HighlightConfig m_highlight;
        std::vector<HighlightToken> m_tokens;

        // 增量着色缓存：每行的样式指纹 + 行首字符位置
        std::vector<unsigned long long> m_lineFingerprints;
        std::vector<std::size_t> m_lineStarts;

        bool m_highlightReady = false;
        bool m_highlightPending = false;
        bool m_suppressChange = false;

        bool m_statusSuccess = true;
        std::string m_statusText = "就绪";
    };

} // namespace vk::engine