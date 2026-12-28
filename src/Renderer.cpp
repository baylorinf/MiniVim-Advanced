#include "Renderer.hpp"
#include "TextLayout.hpp"

#include <algorithm>
#include <vector>

namespace sjtu {

// 控制序列告诉终端移动光标、清屏等；正文绘制仍集中在下面的辅助函数。
// 延用框架序列，仅修正整行写满后 ESC[K 擦掉末列的边界问题（由官方 vtemu 复现）。   
namespace {

void AppendClearedLine(std::string& frame, std::string_view contents, std::size_t width, bool newline) {
    // 只输出可见宽度以内的内容；不足一行时，清除剩余位置的上一帧旧字符。
    // 注意真实终端写满最后一列后，光标并不会移到一个不存在的 width+1 列，
    // 而是停在末列并进入“下一字符才自动换行”的状态。此时 ESC[K 会把刚写出的
    // 最后一个字符也擦掉。因此只有没有写满一行时才清行；写满时已覆盖全部旧内容。
    const auto visible = contents.substr(0, width);
    frame.append(visible);
    if (visible.size() < width) {
        frame += "\x1b[K";
    }
    // raw 模式关闭了自动输出转换，需要显式回车再换行；回车同时取消待换行状态。
    if (newline) {
        frame += "\r\n";
    }
}

// 选区高亮：与 Vim 相同的显式前景/背景色（黑字、浅灰底），不用 SGR 7 反显
constexpr std::string_view kHighlightOn = "\x1b[38;5;0m\x1b[48;5;248m";
constexpr std::string_view kHighlightOff = "\x1b[39;49m";

// 带高亮的一行：highlight[i] 表示第 i 个显示列是否高亮（最后多一格表示行尾换行）
void AppendHighlightedLine(std::string& frame, const std::string& expanded, const std::vector<bool>& highlight,
                           std::size_t left, std::size_t width) {
    std::size_t written = 0;
    bool on = false;
    for (std::size_t column = left; column < highlight.size() && written < width; ++column, ++written) {
        const bool want = highlight[column];
        if (want != on) {
            frame += want ? kHighlightOn : kHighlightOff;
            on = want;
        }
        frame += column < expanded.size() ? expanded[column] : ' ';
    }
    if (on) { frame += kHighlightOff; }
    if (written < width) { frame += "\x1b[K"; }
    frame += "\r\n";
}

// 行号栏：Vim 的 LineNr 颜色（前景 130）。nu+rnu 时当前行显示绝对行号且左对齐，其它情况右对齐
void AppendGutter(std::string& frame, const RenderState& state, std::size_t gutter, std::size_t row, std::size_t cursor_row) {
    if (gutter == 0) { return; }
    const bool current = row == cursor_row;
    const std::size_t relative = row > cursor_row ? row - cursor_row : cursor_row - row;
    const std::size_t shown = (state.number_ && (!state.relative_number_ || current)) ? row + 1 : relative;
    std::string number = std::to_string(shown);
    std::string cell;
    if (state.number_ && state.relative_number_ && current) {
        cell = number + std::string(gutter - 1 > number.size() ? gutter - 1 - number.size() : 0, ' ');
    } else {
        cell = std::string(gutter - 1 > number.size() ? gutter - 1 - number.size() : 0, ' ') + number;
    }
    frame += "\x1b[38;5;130m";
    frame += cell;
    frame += " \x1b[39m";
}

std::string CursorSequence(std::size_t row, std::size_t column) {
    //生成定位光标的ANSI转义序列,这里接收的行列都从1开始
    return "\x1b[" + std::to_string(row) + ';' + std::to_string(column) + 'H';
}

}

std::string Renderer::Render(const Buffer& buffer, const Window& window, const RenderState& state) const {
    //1. 隐藏光标并回到屏幕左上角,开始拼接新的一帧(一帧就是一个长string)
    //2. 按视口逐行取Buffer内容,展开Tab后再横向截取;超出文件的行显示~
    //3. 绘制底部一行,优先显示命令行,其次是提示信息,最后是Insert模式标记
    //4. 根据当前模式计算光标的屏幕位置,追加定位序列并重新显示光标
    //你应该区分我们的Cursor光标(它代表当前用户在修改文件的哪个位置)和终端显示的白色亮条,白色亮条在屏幕中的位置是由光标位置和视口位置计算的
    auto& viewport = window.GetViewport();
    auto width = std::max<std::size_t>(viewport.columns_, 1);  // 正文宽度
    const auto gutter = viewport.gutter_;
    const auto full_width = width + gutter;                     // 整个终端宽度（~ 行与底部一行）

    std::string frame;
    frame.reserve((viewport.rows_ + 1) * (width + 8));
    frame += "\x1b[?25l";
    frame += "\x1b[H";

    for (std::size_t screen_row = 0; screen_row < viewport.rows_; ++screen_row) {
        const auto row = viewport.top_ + screen_row;
        if (row >= buffer.GetLineCount()) {
            // 与 Vim 一致，文件之外的 ~ 用前景色 12（NonText）。颜色只在带颜色采样时可见，不影响文本比较
            frame += "\x1b[38;5;12m";
            AppendClearedLine(frame, "~", full_width, false); // ~ 行没有行号栏
            frame += "\x1b[39m\r\n";
            continue;
        }
        // 必须先展开整行 Tab，再按显示列截取，才能正确绘制从 Tab 中间开始的视口。
        const auto& text = buffer.GetLineAt(row);
        const auto expanded = ExpandForDisplay(text);
        AppendGutter(frame, state, gutter, row, window.GetCursor().row_);
        const auto& selection = state.selection_;
        if (selection.active && row >= selection.start.row_ && row <= selection.end.row_) {
            // 可视选区：按显示列标记高亮；包含换行的行在行尾多高亮一格；光标所在格不高亮（与 Vim 相同）
            std::vector<bool> highlight(expanded.size() + 1, false);
            std::size_t first = 0;
            std::size_t last = text.size(); // 含：last == size 表示换行
            if (!selection.linewise) {
                if (row == selection.start.row_) { first = selection.start.column_; }
                if (row == selection.end.row_) { last = std::min(selection.end.column_, text.size()); }
            }
            for (std::size_t column = first; column <= last; ++column) {
                const auto from = BufferColumnToRenderColumn(text, column);
                const auto to = column < text.size() ? BufferColumnToRenderColumn(text, column + 1) : from + 1;
                for (std::size_t cell = from; cell < to && cell < highlight.size(); ++cell) { highlight[cell] = true; }
            }
            const auto& cursor = window.GetCursor();
            if (cursor.row_ == row) {
                const auto cell = window.CursorVirtualColumn(buffer);
                if (cell < highlight.size()) { highlight[cell] = false; }
            }
            AppendHighlightedLine(frame, expanded, highlight, viewport.left_, width);
            continue;
        }
        const auto left = std::min(viewport.left_, expanded.size());
        AppendClearedLine(frame, std::string_view(expanded).substr(left), width, true);
    }

    std::string bottom;
    if (state.mode_ == Mode::CommandLine) {
        bottom = state.prompt_ + state.command_;
    } else if (!state.message_.empty()) {
        bottom = ExpandForDisplay(state.message_);
    } else if (state.mode_ == Mode::Insert) {
        bottom = "-- INSERT --";
    } else if (state.mode_ == Mode::Visual) {
        bottom = state.selection_.linewise ? "-- VISUAL LINE --" : "-- VISUAL --";
    }
    if (state.mode_ != Mode::CommandLine && state.message_.empty() && state.recording_ != 0) {
        bottom += std::string("recording @") + state.recording_; // Vim 把它接在模式提示之后
    }
    // 超长命令只滚动底部，保留一个光标单元；正文视口不受命令长度影响。
    const std::size_t command_left = state.mode_ == Mode::CommandLine && bottom.size() >= full_width
        ? bottom.size() - full_width + 1 : 0;
    AppendClearedLine(frame, std::string_view(bottom).substr(command_left), full_width, false);

    std::size_t cursor_row{0};
    std::size_t cursor_column{0};

    if (state.mode_ == Mode::CommandLine) {
        cursor_row = viewport.rows_ + 1;
        cursor_column = bottom.size() - command_left + 1;
    } else {
        const auto& cursor = window.GetCursor();
        // Tab 上的光标画在第一格还是最后一格由 Window 决定（模拟 Vim 的 w_virtcol 缓存，见 Window.hpp）
        const auto column = window.CursorVirtualColumn(buffer);
        // Buffer/Viewport 用零基坐标，而 ANSI CUP 命令必须使用一基坐标。
        cursor_row = cursor.row_ - viewport.top_ + 1;
        cursor_column = gutter + column - viewport.left_ + 1;
    }

    frame += CursorSequence(cursor_row, cursor_column);
    frame += "\x1b[?25h";
    return frame;
}

std::size_t Renderer::GutterWidth(bool number, bool relative, std::size_t line_count, std::size_t height) {
    if (!number && !relative) { return 0; }
    std::size_t value = number ? line_count : height;
    std::size_t digits = 1;
    while (value >= 10) { value /= 10; ++digits; }
    return std::max<std::size_t>(digits + 1, 4);
}

std::string Renderer::ExpandForDisplay(std::string_view line) {
    std::string expanded;
    expanded.reserve(line.size());
    for (const char value : line) {
        if (value == '\t') {
            const auto next = NextScreenColumn(expanded.size(), value);
            expanded.append(next - expanded.size(), ' ');
        } else {
            const auto byte = static_cast<unsigned char>(value);
            // 输入文件超出课程的 ASCII 范围时只显示占位符，不把 ESC 等控制字节发给终端。
            expanded.push_back(byte >= 0x20 && byte <= 0x7e ? value : '?');
        }
    }
    return expanded;
}
} // namespace sjtu
