#include "Shell/EditorView.hpp"

#include <richedit.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "Core/FileSystem.hpp"
#include "Core/Log.hpp"

namespace vk::engine
{
    namespace
    {
        constexpr int kEditorControlId = 1001;

        constexpr int kFontHeight = 18;
        constexpr int kIndentSpaces = 4;

        // 4 个等宽字符的 Tab 位（RichEdit 里 Tab 的单位是 twips：1 twip = 1/20 磅）
        constexpr LONG kTabStopTwips = 540;

        constexpr COLORREF kEditorBackground = RGB(32, 35, 41);
        constexpr COLORREF kEditorForeground = RGB(214, 219, 228);

        // 高亮防抖：连续输入期间只重置定时器，停止输入后触发一次增量着色
        constexpr UINT_PTR kHighlightTimerId = 0x4B01;
        constexpr UINT kHighlightDelayMs = 160;

        constexpr wchar_t kEditorProperty[] = L"KugaEditorViewInstance";

        HMODULE ensureRichEditLibrary()
        {
            static HMODULE module = nullptr;
            static bool attempted = false;

            if (!attempted)
            {
                attempted = true;
                module = ::LoadLibraryW(L"Msftedit.dll");
                if (module == nullptr)
                {
                    logWarning("Msftedit.dll 加载失败（错误码 %lu），编辑区回落到普通 EDIT，语法高亮不可用",
                               static_cast<unsigned long>(::GetLastError()));
                }
            }

            return module;
        }

        std::wstring trimWide(const std::wstring& value)
        {
            std::size_t begin = 0;
            std::size_t end = value.size();

            auto isBlank = [](wchar_t ch)
            {
                return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
            };

            while (begin < end && isBlank(value[begin]))
            {
                ++begin;
            }
            while (end > begin && isBlank(value[end - 1]))
            {
                --end;
            }

            return value.substr(begin, end - begin);
        }

        // 统计一行里有效的大括号增量：跳过 // 与 /* */ 注释、跳过字符串内容
        int braceDelta(const std::wstring& line)
        {
            int delta = 0;
            bool inBlockComment = false;

            for (std::size_t index = 0; index < line.size(); ++index)
            {
                const wchar_t ch = line[index];
                const wchar_t next = (index + 1 < line.size()) ? line[index + 1] : L'\0';

                if (inBlockComment)
                {
                    if (ch == L'*' && next == L'/')
                    {
                        inBlockComment = false;
                        ++index;
                    }
                    continue;
                }

                if (ch == L'/' && next == L'/')
                {
                    break;
                }
                if (ch == L'/' && next == L'*')
                {
                    inBlockComment = true;
                    ++index;
                    continue;
                }
                if (ch == L'"' || ch == L'\'')
                {
                    const wchar_t quote = ch;
                    ++index;
                    while (index < line.size())
                    {
                        if (line[index] == L'\\' && index + 1 < line.size())
                        {
                            index += 2;
                            continue;
                        }
                        if (line[index] == quote)
                        {
                            break;
                        }
                        ++index;
                    }
                    continue;
                }

                if (ch == L'{')
                {
                    ++delta;
                }
                else if (ch == L'}')
                {
                    --delta;
                }
            }

            return delta;
        }
    }

    EditorView::~EditorView()
    {
        destroy();
    }

    bool EditorView::create(HWND parent)
    {
        if (parent == nullptr)
        {
            logError("编辑区创建失败：父窗口为空");
            return false;
        }

        m_parent = parent;

        createFont();
        m_editBrush = CreateSolidBrush(kEditorBackground);

        const HINSTANCE instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(parent, GWLP_HINSTANCE));

        HMODULE richEditModule = ensureRichEditLibrary();
        const wchar_t* editorClass = (richEditModule != nullptr) ? L"RICHEDIT50W" : L"EDIT";

        const DWORD editorStyle = WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
                                  ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | ES_NOHIDESEL;

        m_editor = CreateWindowExW(WS_EX_STATICEDGE,
                                   editorClass,
                                   L"",
                                   editorStyle,
                                   0, 0, 10, 10,
                                   parent,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditorControlId)),
                                   instance,
                                   nullptr);

        if (m_editor == nullptr)
        {
            logError("编辑区创建失败：EDIT 控件创建失败（错误码 %lu）",
                     static_cast<unsigned long>(GetLastError()));
            return false;
        }

        if (m_font != nullptr)
        {
            SendMessageW(m_editor, WM_SETFONT, reinterpret_cast<WPARAM>(m_font), FALSE);
        }
        SendMessageW(m_editor, EM_SETLIMITTEXT, static_cast<WPARAM>(0x7FFFFFFE), 0);

        // 深色底色由 RichEdit 自己画（它不吃父窗口的 WM_CTLCOLOREDIT）
        SendMessageW(m_editor, EM_SETBKGNDCOLOR, 0, static_cast<LPARAM>(kEditorBackground));

        // 缩进宽度：Tab 位按 4 个等宽字符
        const LONG tabStops[1] = {kTabStopTwips};
        SendMessageW(m_editor, EM_SETTABSTOPS, 1, reinterpret_cast<LPARAM>(tabStops));

        setupRichEdit();

        // 高亮配置：loadOrCreate 内部自带默认回填。
        // 此时文本为空，先按 plain 设一次默认字符格式（字体/字号/前景），
        // 之后所有着色都只按区间改颜色，绝不再对全文 SCF_ALL 重刷。
        m_highlightReady = true;
        applyDefaultFormat();
        reloadHighlightConfig();

        logInfo("编辑区就绪（RichEdit 4.1 字符级着色 / Tab 缩进 4 空格 / 缩进按 4 字符）");
        return true;
    }

    void EditorView::setupRichEdit()
    {
        if (m_editor == nullptr)
        {
            return;
        }

        // 事件掩码：需要 EN_CHANGE 才能在键入后延迟重着色
        SendMessageW(m_editor, EM_SETEVENTMASK, 0, ENM_CHANGE);

        SetPropW(m_editor, kEditorProperty, this);

        m_previousEditorProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(m_editor, GWLP_WNDPROC,
                              reinterpret_cast<LONG_PTR>(&EditorView::editorSubclassProc)));
    }

    void EditorView::destroy()
    {
        cancelHighlightTimer();

        if (m_editor != nullptr)
        {
            if (m_previousEditorProc != nullptr)
            {
                SetWindowLongPtrW(m_editor, GWLP_WNDPROC,
                                  reinterpret_cast<LONG_PTR>(m_previousEditorProc));
                m_previousEditorProc = nullptr;
            }

            RemovePropW(m_editor, kEditorProperty);

            DestroyWindow(m_editor);
            m_editor = nullptr;
        }

        if (m_font != nullptr)
        {
            DeleteObject(m_font);
            m_font = nullptr;
        }

        if (m_editBrush != nullptr)
        {
            DeleteObject(m_editBrush);
            m_editBrush = nullptr;
        }

        resetHighlightCache();

        m_parent = nullptr;
        m_highlightReady = false;
    }

    void EditorView::createFont()
    {
        if (m_font != nullptr)
        {
            return;
        }

        m_font = CreateFontW(-kFontHeight,
                             0, 0, 0,
                             FW_NORMAL,
                             FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET,
                             OUT_TT_PRECIS,
                             CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY,
                             FIXED_PITCH | FF_MODERN,
                             L"Consolas");
    }

    void EditorView::layout(const ViewLayout& viewLayout)
    {
        if (m_editor != nullptr)
        {
            if (viewLayout.editorVisible())
            {
                MoveWindow(m_editor,
                           viewLayout.editor.x,
                           viewLayout.editor.y,
                           viewLayout.editor.width,
                           viewLayout.editor.height,
                           TRUE);
                ShowWindow(m_editor, SW_SHOW);
                InvalidateRect(m_editor, nullptr, TRUE);
            }
            else
            {
                ShowWindow(m_editor, SW_HIDE);
            }
        }
    }

    void EditorView::setStatus(const std::string& utf8Text, bool success)
    {
        // 状态栏控件已移除：这里只把文本进日志，界面不再有任何渲染动作。
        // 调用方（App）继续按老签名调用即可，行为上是「可用但不显示」。
        m_statusSuccess = success;

        if (m_statusText == utf8Text)
        {
            return;
        }

        m_statusText = utf8Text;
        logInfo("[状态] %s%s", utf8Text.c_str(), success ? "" : "（失败）");
    }

    // ---------------------------------------------------------------------------
    // 文本读写（RichEdit 要用 EM_GETTEXTEX，WM_GETTEXT 有 32K 的老限制）
    // ---------------------------------------------------------------------------
    std::wstring EditorView::editorText() const
    {
        if (m_editor == nullptr)
        {
            return {};
        }

        GETTEXTLENGTHEX lengthInfo{};
        lengthInfo.flags = GTL_DEFAULT;
        lengthInfo.codepage = 1200;

        const LRESULT length = SendMessageW(m_editor, EM_GETTEXTLENGTHEX,
                                             reinterpret_cast<WPARAM>(&lengthInfo), 0);
        if (length <= 0)
        {
            return {};
        }

        std::wstring buffer(static_cast<std::size_t>(length) + 2, L'\0');

        GETTEXTEX info{};
        info.cb = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
        info.flags = GT_DEFAULT;
        info.codepage = 1200;

        const LRESULT copied = SendMessageW(m_editor, EM_GETTEXTEX,
                                             reinterpret_cast<WPARAM>(&info),
                                             reinterpret_cast<LPARAM>(buffer.data()));
        if (copied <= 0)
        {
            return {};
        }

        buffer.resize(static_cast<std::size_t>(copied));
        return buffer;
    }

    void EditorView::setEditorText(const std::wstring& wideText)
    {
        if (m_editor == nullptr)
        {
            return;
        }

        m_suppressChange = true;
        SendMessageW(m_editor, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(wideText.c_str()));
        m_suppressChange = false;
    }

    std::string EditorView::text() const
    {
        return toUtf8(editorText());
    }

    void EditorView::setText(const std::string& utf8Text)
    {
        if (m_editor == nullptr)
        {
            return;
        }

        setEditorText(toWide(utf8Text));

        // 打开文件后立刻着色，不等定时器
        POINT origin{0, 0};
        SendMessageW(m_editor, EM_SETSEL, 0, 0);
        SendMessageW(m_editor, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&origin));

        highlightContent(true);
    }

    bool EditorView::loadFrom(const Path& filePath)
    {
        if (!pathExists(filePath))
        {
            logWarning("编辑区加载失败，文件不存在：%s", displayPath(filePath).c_str());
            return false;
        }

        const std::string content = readTextFile(filePath);
        setText(content);
        return true;
    }

    bool EditorView::saveTo(const Path& filePath) const
    {
        const std::string content = text();
        if (!writeTextFile(filePath, content))
        {
            logError("保存失败：%s", displayPath(filePath).c_str());
            return false;
        }

        logInfo("已保存：%s（%u 字节）",
                displayPath(filePath).c_str(),
                static_cast<unsigned>(content.size()));
        return true;
    }

    void EditorView::focus() const
    {
        if (m_editor != nullptr)
        {
            SetFocus(m_editor);
        }
    }

    void EditorView::selectAll() const
    {
        if (m_editor != nullptr)
        {
            SendMessageW(m_editor, EM_SETSEL, 0, static_cast<LPARAM>(-1));
        }
    }

    HBRUSH EditorView::brushOrDefault(HBRUSH brush, int stockObject) const
    {
        if (brush != nullptr)
        {
            return brush;
        }

        return static_cast<HBRUSH>(GetStockObject(stockObject));
    }

    // ---------------------------------------------------------------------------
    // 字符级着色
    // ---------------------------------------------------------------------------
    // 只在控件刚创建（文本为空）时调用一次：设默认字体 / 字号 / 前景色。
    // 之后的高亮一律走 EM_EXSETSEL + SCF_SELECTION 按区间改色，
    // 绝不再用 SCF_ALL 全文重刷 —— 那会把前面所有 token 的颜色覆盖掉，
    // 也是「整篇同一种颜色 + 每次重绘闪一下」的直接原因。
    void EditorView::applyDefaultFormat()
    {
        if (m_editor == nullptr)
        {
            return;
        }

        const HighlightStyle& plain = m_highlight.styles[styleIndexOf(TokenStyle::Plain)];

        CHARFORMAT2W format{};
        format.cbSize = sizeof(format);
        format.dwMask = CFM_FACE | CFM_SIZE | CFM_CHARSET | CFM_COLOR | CFM_BOLD;
        format.dwEffects = 0;
        format.yHeight = 200; // 1/20 磅：200 = 10 磅
        format.bCharSet = DEFAULT_CHARSET;
        format.bPitchAndFamily = (FIXED_PITCH | FF_MODERN);
        format.crTextColor = RGB(plain.color.red, plain.color.green, plain.color.blue);
        wcscpy_s(format.szFaceName, LF_FACESIZE, L"Consolas");

        SendMessageW(m_editor, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&format));
    }

    void EditorView::resetCharFormat(long start, long length, TokenStyle style)
    {
        if (m_editor == nullptr || length <= 0)
        {
            return;
        }

        const int index = styleIndexOf(style);
        if (index < 0 || index >= kHighlightStyleCount)
        {
            return;
        }

        const HighlightStyle& target = m_highlight.styles[index];

        CHARFORMAT2W format{};
        format.cbSize = sizeof(format);
        format.dwMask = CFM_COLOR | CFM_BOLD;
        format.dwEffects = (target.bold && (style == TokenStyle::Keyword || style == TokenStyle::Type))
                               ? CFE_BOLD
                               : 0;
        format.crTextColor = RGB(target.color.red, target.color.green, target.color.blue);

        SendMessageW(m_editor, EM_SETSEL, static_cast<WPARAM>(start),
                     static_cast<LPARAM>(start + length));
        SendMessageW(m_editor, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&format));
    }

    // 增量着色的核心：
    //   - 不为「重绘」而冻结重绘（不再 WM_SETREDRAW(FALSE)/TRUE + 全窗口 InvalidateRect）；
    //   - 先给每行算样式指纹，只有指纹变化的行才重设字符格式；
    //   - 变化行先恢复 plain 色，再把落在这些行的 token 上色，没变的行一个字节都不碰。
    // 这样既能保证多色正确，也不会出现整段文字闪一下。
    void EditorView::highlightContent(bool forceFull)
    {
        if (m_editor == nullptr || !m_highlightReady)
        {
            return;
        }

        cancelHighlightTimer();

        const std::wstring content = editorText();
        tokenizeShader(content, m_highlight, m_tokens);

        std::vector<std::size_t> lineStarts;
        std::vector<unsigned long long> fingerprints = fingerprintLines(content, lineStarts);

        const std::size_t lineCount = lineStarts.size();
        std::vector<bool> dirty(lineCount, false);

        const bool cacheUsable = !forceFull &&
                                 m_lineFingerprints.size() == fingerprints.size() &&
                                 !m_lineFingerprints.empty();

        if (!cacheUsable)
        {
            dirty.assign(lineCount, true);
        }
        else
        {
            for (std::size_t line = 0; line < lineCount; ++line)
            {
                dirty[line] = (fingerprints[line] != m_lineFingerprints[line]);
            }
        }

        bool anyDirty = false;
        for (std::size_t line = 0; line < dirty.size(); ++line)
        {
            if (dirty[line])
            {
                anyDirty = true;
                break;
            }
        }

        if (anyDirty)
        {
            CHARRANGE selection{};
            SendMessageW(m_editor, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&selection));

            POINT scroll{};
            SendMessageW(m_editor, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));

            paintDirtyLines(content, lineStarts, dirty);

            // 只在 caret/选区真的被动过时才恢复，避免无谓的视口跳动
            const long total = static_cast<long>(content.size());
            const long wantMin = std::max(0L, std::min(selection.cpMin, total));
            const long wantMax = std::max(wantMin, std::min(selection.cpMax, total));

            CHARRANGE current{};
            SendMessageW(m_editor, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&current));

            if (current.cpMin != wantMin || current.cpMax != wantMax)
            {
                CHARRANGE restore{wantMin, wantMax};
                SendMessageW(m_editor, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&restore));
            }

            POINT currentScroll{};
            SendMessageW(m_editor, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&currentScroll));

            if (currentScroll.x != scroll.x || currentScroll.y != scroll.y)
            {
                SendMessageW(m_editor, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
            }
        }

        m_lineFingerprints = std::move(fingerprints);
        m_lineStarts = std::move(lineStarts);

        if (forceFull)
        {
            logColorStats();
        }
    }

    void EditorView::resetHighlightCache()
    {
        m_lineFingerprints.clear();
        m_lineStarts.clear();
    }

    std::vector<unsigned long long> EditorView::fingerprintLines(
        const std::wstring& text, std::vector<std::size_t>& lineStarts) const
    {
        lineStarts.clear();
        lineStarts.push_back(0);

        // RichEdit 里取回来可能是 \r 也可能是 \r\n，\n 也认；
        // 不认 \r 的话整篇会被当成一行，增量着色就退化成整篇重刷。
        for (std::size_t index = 0; index < text.size(); ++index)
        {
            if (text[index] == L'\r')
            {
                if (index + 1 < text.size() && text[index + 1] == L'\n')
                {
                    ++index;
                }
                lineStarts.push_back(index + 1);
            }
            else if (text[index] == L'\n')
            {
                lineStarts.push_back(index + 1);
            }
        }

        const std::size_t lineCount = lineStarts.size();

        std::vector<std::size_t> lineEnds(lineCount, text.size());
        for (std::size_t line = 0; line + 1 < lineCount; ++line)
        {
            lineEnds[line] = lineStarts[line + 1];
        }

        // 行尾去掉换行符（\r 或 \r\n 或 \n）
        for (std::size_t line = 0; line < lineCount; ++line)
        {
            while (lineEnds[line] > lineStarts[line])
            {
                const wchar_t last = text[lineEnds[line] - 1];
                if (last == L'\r' || last == L'\n')
                {
                    --lineEnds[line];
                }
                else
                {
                    break;
                }
            }
        }

        // FNV-1a：字体风格 + 每行 token 的相对位置/长度参与，位置变化也能检测出来
        std::vector<unsigned long long> result(lineCount, 1469598103934665603ull);

        auto mix = [](unsigned long long& seed, unsigned long long value)
        {
            seed ^= value;
            seed *= 1099511628211ull;
            seed ^= (seed >> 29);
        };

        for (std::size_t line = 0; line < lineCount; ++line)
        {
            mix(result[line], static_cast<unsigned long long>(lineEnds[line] - lineStarts[line]));
            mix(result[line], 0x9E3779B97F4A7C15ull);
        }

        for (const HighlightToken& token : m_tokens)
        {
            if (token.length == 0 || token.start >= text.size())
            {
                continue;
            }

            const std::size_t tokenEnd = std::min(token.start + token.length, text.size());

            std::size_t line = static_cast<std::size_t>(
                std::upper_bound(lineStarts.begin(), lineStarts.end(), token.start) - lineStarts.begin());
            if (line > 0)
            {
                --line;
            }

            for (std::size_t index = line; index < lineCount && lineStarts[index] < tokenEnd; ++index)
            {
                const std::size_t begin = std::max(token.start, lineStarts[index]);
                const std::size_t finish = std::min(tokenEnd, lineEnds[index]);
                if (finish <= begin)
                {
                    continue;
                }

                mix(result[index], static_cast<unsigned long long>(token.style) * 2654435761ull + 1ull);
                mix(result[index], static_cast<unsigned long long>(begin - lineStarts[index]));
                mix(result[index], static_cast<unsigned long long>(finish - begin));
            }
        }

        return result;
    }

    void EditorView::paintDirtyLines(const std::wstring& text,
                                     const std::vector<std::size_t>& lineStarts,
                                     const std::vector<bool>& dirty)
    {
        if (m_editor == nullptr || lineStarts.empty() || dirty.empty())
        {
            return;
        }

        const std::size_t lineCount = lineStarts.size();

        std::vector<std::size_t> lineEnds(lineCount, text.size());
        for (std::size_t line = 0; line + 1 < lineCount; ++line)
        {
            lineEnds[line] = lineStarts[line + 1];
        }

        for (std::size_t line = 0; line < lineCount; ++line)
        {
            while (lineEnds[line] > lineStarts[line])
            {
                const wchar_t last = text[lineEnds[line] - 1];
                if (last == L'\r' || last == L'\n')
                {
                    --lineEnds[line];
                }
                else
                {
                    break;
                }
            }
        }

        // 1) 脏行整行先回到 plain
        for (std::size_t line = 0; line < lineCount && line < dirty.size(); ++line)
        {
            if (!dirty[line] || lineEnds[line] <= lineStarts[line])
            {
                continue;
            }

            resetCharFormat(static_cast<long>(lineStarts[line]),
                            static_cast<long>(lineEnds[line] - lineStarts[line]),
                            TokenStyle::Plain);
        }

        // 2) 只有落在脏行上的 token 才重新上色
        for (const HighlightToken& token : m_tokens)
        {
            if (token.style == TokenStyle::Plain || token.length == 0)
            {
                continue;
            }

            const std::size_t tokenEnd = token.start + token.length;

            std::size_t line = static_cast<std::size_t>(
                std::upper_bound(lineStarts.begin(), lineStarts.end(), token.start) - lineStarts.begin());
            if (line > 0)
            {
                --line;
            }

            bool affected = false;
            for (std::size_t index = line; index < lineCount && lineStarts[index] < tokenEnd; ++index)
            {
                if (index < dirty.size() && dirty[index])
                {
                    affected = true;
                    break;
                }
            }

            if (!affected)
            {
                continue;
            }

            resetCharFormat(static_cast<long>(token.start),
                            static_cast<long>(token.length),
                            token.style);
        }
    }

    void EditorView::logColorStats()
    {
        if (m_editor == nullptr)
        {
            return;
        }

        const long total = static_cast<long>(SendMessageW(m_editor, WM_GETTEXTLENGTH, 0, 0));
        if (total <= 0)
        {
            logInfo("语法着色：文本为空，颜色抽样跳过");
            return;
        }

        CHARRANGE saved{};
        SendMessageW(m_editor, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&saved));

        std::vector<COLORREF> colors;
        const long step = std::max(1L, total / 64);

        for (long position = 0; position < total; position += step)
        {
            CHARRANGE range{position, position + 1};
            SendMessageW(m_editor, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&range));

            CHARFORMAT2W format{};
            format.cbSize = sizeof(format);
            SendMessageW(m_editor, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&format));

            if (std::find(colors.begin(), colors.end(), format.crTextColor) == colors.end())
            {
                colors.push_back(format.crTextColor);
            }
        }

        SendMessageW(m_editor, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&saved));

        std::string summary;
        char item[32] = {};

        for (COLORREF color : colors)
        {
            std::snprintf(item,
                          sizeof(item),
                          "#%02X%02X%02X ",
                          static_cast<unsigned>(GetRValue(color)),
                          static_cast<unsigned>(GetGValue(color)),
                          static_cast<unsigned>(GetBValue(color)));
            summary += item;
        }

        logInfo("语法着色完成：token=%u 行=%u 颜色种类=%u（%s）",
                static_cast<unsigned>(m_tokens.size()),
                static_cast<unsigned>(m_lineFingerprints.size()),
                static_cast<unsigned>(colors.size()),
                summary.c_str());
    }

    void EditorView::applyHighlight()
    {
        highlightContent(true);
    }

    void EditorView::scheduleHighlight()
    {
        if (m_editor == nullptr || m_parent == nullptr || !m_highlightReady)
        {
            return;
        }

        // 同 id 的 SetTimer 会重置倒计时：连续输入期间这个定时器一次都不会到期，
        // 因此不会出现「每敲一个字就全量重刷」的频闪。
        m_highlightPending = true;
        SetTimer(m_parent, kHighlightTimerId, kHighlightDelayMs, nullptr);
    }

    void EditorView::cancelHighlightTimer()
    {
        if (m_parent != nullptr)
        {
            KillTimer(m_parent, kHighlightTimerId);
        }
        m_highlightPending = false;
    }

    bool EditorView::reloadHighlightConfig()
    {
        const HighlightConfigLoad load = loadOrCreateDefaultHighlightConfig(m_highlight);

        if (!load.loaded)
        {
            logWarning("语法高亮配置未从磁盘加载（%s），使用内置默认值",
                       load.path.empty() ? "无路径" : displayPath(load.path).c_str());
        }
        else if (load.path != m_highlight.loadedFrom)
        {
            m_highlight.loadedFrom = load.path;
        }

        m_highlightReady = true;
        highlightContent(true);
        return load.loaded;
    }

    // ---------------------------------------------------------------------------
    // Tab：插入 4 个空格，而不是制表符
    // ---------------------------------------------------------------------------
    void EditorView::insertIndent()
    {
        if (m_editor == nullptr)
        {
            return;
        }

        static const wchar_t kIndent[] = L"    ";
        SendMessageW(m_editor, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(kIndent));
    }

    LRESULT CALLBACK EditorView::editorSubclassProc(HWND window, UINT message,
                                                    WPARAM wparam, LPARAM lparam)
    {
        EditorView* self = reinterpret_cast<EditorView*>(GetPropW(window, kEditorProperty));

        if (self != nullptr)
        {
            if (message == WM_CHAR && wparam == L'\t')
            {
                self->insertIndent();
                return 0;
            }

            if (message == WM_KEYDOWN && wparam == VK_TAB &&
                (::GetKeyState(VK_CONTROL) & 0x8000) != 0)
            {
                return 0; // 不让 RichEdit 把 Ctrl+Tab 当成焦点切换
            }

            if (self->m_previousEditorProc != nullptr)
            {
                return CallWindowProcW(self->m_previousEditorProc, window, message, wparam, lparam);
            }
        }

        return DefWindowProcW(window, message, wparam, lparam);
    }

    // ---------------------------------------------------------------------------
    // 按花括号层级重排缩进
    // ---------------------------------------------------------------------------
    bool EditorView::formatIndentation()
    {
        if (m_editor == nullptr)
        {
            return false;
        }

        const std::wstring source = editorText();
        if (source.empty())
        {
            return false;
        }

        std::wstring formatted;
        formatted.reserve(source.size() + source.size() / 8 + 64);

        int depth = 0;
        std::size_t cursor = 0;
        bool changed = false;

        while (true)
        {
            const std::size_t lineEnd = source.find_first_of(L"\r\n", cursor);
            const std::size_t contentEnd = (lineEnd == std::wstring::npos) ? source.size() : lineEnd;

            const std::wstring line = source.substr(cursor, contentEnd - cursor);

            std::wstring eol;
            if (contentEnd < source.size())
            {
                eol.push_back(source[contentEnd]);
                if (source[contentEnd] == L'\r' && contentEnd + 1 < source.size() &&
                    source[contentEnd + 1] == L'\n')
                {
                    eol.push_back(L'\n');
                }
            }

            const std::wstring trimmed = trimWide(line);

            if (trimmed.empty())
            {
                // 空行保持为空（同时清掉行尾空白）
                if (!line.empty())
                {
                    changed = true;
                }
            }
            else
            {
                int indentDepth = depth;
                if (trimmed.front() == L'}')
                {
                    indentDepth = std::max(0, depth - 1);
                }
                else if (trimmed.front() == L')' || trimmed.front() == L']')
                {
                    indentDepth = depth;
                }

                std::wstring reindented(static_cast<std::size_t>(indentDepth) * kIndentSpaces, L' ');
                reindented += trimmed;
                formatted += reindented;

                if (reindented != line)
                {
                    changed = true;
                }

                depth = std::max(0, depth + braceDelta(trimmed));
            }

            formatted += eol;

            if (contentEnd >= source.size())
            {
                cursor = source.size();
                break;
            }

            cursor = contentEnd + eol.size();
            if (cursor > source.size())
            {
                break;
            }
        }

        if (!changed)
        {
            return false;
        }

        CHARRANGE selection{};
        SendMessageW(m_editor, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&selection));

        setEditorText(formatted);

        const long total = static_cast<long>(formatted.size());
        selection.cpMin = std::max(0L, std::min(selection.cpMin, total));
        selection.cpMax = std::max(selection.cpMin, std::min(selection.cpMax, total));
        SendMessageW(m_editor, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&selection));

        highlightContent(true);
        return true;
    }

    // ---------------------------------------------------------------------------
    // 消息
    // ---------------------------------------------------------------------------
    std::optional<LRESULT> EditorView::handleMessage(HWND window, UINT message,
                                                    WPARAM wparam, LPARAM lparam)
    {
        (void)window;

        switch (message)
        {
        case WM_CTLCOLOREDIT:
        {
            HDC deviceContext = reinterpret_cast<HDC>(wparam);
            HWND control = reinterpret_cast<HWND>(lparam);

            if (control == m_editor && deviceContext != nullptr)
            {
                SetBkColor(deviceContext, kEditorBackground);
                SetTextColor(deviceContext, kEditorForeground);
                return reinterpret_cast<LRESULT>(brushOrDefault(m_editBrush, WHITE_BRUSH));
            }

            break;
        }
        case WM_COMMAND:
        {
            if (m_editor != nullptr && reinterpret_cast<HWND>(lparam) == m_editor &&
                HIWORD(wparam) == EN_CHANGE && !m_suppressChange)
            {
                scheduleHighlight();
            }

            // 不吞掉：主窗口还要看菜单命令
            break;
        }
        case WM_TIMER:
        {
            if (static_cast<UINT_PTR>(wparam) == kHighlightTimerId)
            {
                // 防抖到期：只做一次增量着色，然后立刻停表，
                // 连续输入过程中不会反复全量重刷。
                KillTimer(m_parent, kHighlightTimerId);
                m_highlightPending = false;
                highlightContent(false);
                return 0;
            }

            break;
        }
        case WM_DESTROY:
        {
            cancelHighlightTimer();
            break;
        }
        default:
            break;
        }

        return std::nullopt;
    }

} // namespace vk::engine