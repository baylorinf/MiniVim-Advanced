#include "Window.hpp"
#include "Motion.hpp"
#include "TextLayout.hpp"

#include <algorithm>

namespace sjtu {


void Window::Resize(ScreenSize terminal_size, size_t gutter) {
    // size_t 是无符号类型，必须先检查再减 1，避免零尺寸下溢。
    viewport_.rows_ = terminal_size.rows_ > 1 ? terminal_size.rows_ - 1 : 1;
    const size_t columns = std::max<size_t>(terminal_size.columns_, 1);
    viewport_.gutter_ = std::min(gutter, columns - 1); // 至少给正文留一列
    viewport_.columns_ = columns - viewport_.gutter_;
}

void Window::ScrollCursorTo(const Buffer& buffer, char where) {
    (void)buffer;
    const size_t height = viewport_.rows_;
    const size_t row = cursor_.row_;
    size_t above = 0; // 光标行上方要显示几行
    if (where == 'z') { above = (height - 1) / 2; }
    if (where == 'b') { above = height - 1; }
    viewport_.top_ = row >= above ? row - above : 0;
}

namespace {
// 把光标放进 [first, last] 行区间；行号变了就按 curswant 选列（与 j/k 相同）
void KeepCursorBetween(const Buffer& buffer, Position& cursor, size_t desired, size_t first, size_t last) {
    size_t row = cursor.row_;
    if (row < first) { row = first; }
    if (row > last) { row = last; }
    if (row != cursor.row_) { cursor = {row, ColumnForDesired(buffer.GetLineAt(row), desired)}; }
}
} // namespace

void Window::ScrollLines(const Buffer& buffer, long lines) {
    const size_t last = buffer.GetLineCount() - 1;
    if (lines > 0) {
        viewport_.top_ = std::min(last, viewport_.top_ + static_cast<size_t>(lines)); // 最多滚到末行在顶部
    } else {
        const size_t up = static_cast<size_t>(-lines);
        viewport_.top_ = viewport_.top_ > up ? viewport_.top_ - up : 0;
    }
    auto cursor = cursor_;
    KeepCursorBetween(buffer, cursor, desired_column_, viewport_.top_,
                      std::min(last, viewport_.top_ + viewport_.rows_ - 1));
    PlaceCursor(buffer, cursor, false); // 保留 curswant
}

bool Window::ScrollHalfPage(const Buffer& buffer, bool down, size_t step) {
    const size_t last = buffer.GetLineCount() - 1;
    if ((down && cursor_.row_ == last) || (!down && cursor_.row_ == 0)) { return false; }
    size_t row = cursor_.row_;
    if (down) {
        // 视口最多滚到末行贴着底部；之后只移动光标
        const size_t max_top = buffer.GetLineCount() > viewport_.rows_ ? buffer.GetLineCount() - viewport_.rows_ : 0;
        if (viewport_.top_ < max_top) { viewport_.top_ = std::min(max_top, viewport_.top_ + step); }
        row = std::min(last, row + step);
    } else {
        viewport_.top_ -= std::min(viewport_.top_, step);
        row -= std::min(row, step);
    }
    PlaceCursor(buffer, {row, ColumnForDesired(buffer.GetLineAt(row), desired_column_)}, false);
    return true;
}

void Window::ApplyMotion(const Buffer& buffer, Motion motion) {
    ApplyMotion(buffer, motion, 1, false);
}

bool Window::ApplyMotion(const Buffer& buffer, Motion motion, size_t count, bool has_count) {
    MotionRequest request;
    request.motion = motion;
    request.count = std::max<size_t>(count, 1);
    request.has_count = has_count;
    return ApplyMotion(buffer, request);
}

bool Window::ApplyMotion(const Buffer& buffer, MotionRequest request) {
    const auto motion = request.motion;
    request.desired_column = desired_column_;
    const auto result = ComputeMotion(buffer, cursor_, request);
    const Position before = cursor_;
    // 失败的 motion 目标就是原位置；b/ge 例外，它们可能在失败前已经走到文件开头
    PlaceCursor(buffer, result.target, request.visual);

    // curswant 规则（README“curswant”一节）
    switch (motion) {
    case Motion::Up:
    case Motion::Down:
        break; // 垂直移动不改变 curswant
    case Motion::LineEnd:
        desired_column_ = kWantLineEnd; // 即使 [count]$ 失败也设为极大值
        break;
    case Motion::Left:
    case Motion::Right:
        if (cursor_ != before) { UpdateDesiredColumn(buffer); } // 没动就保留原值
        break;
    default:
        UpdateDesiredColumn(buffer); // 其余 motion 都以落点为新的期望列
        break;
    }
    return !result.failed && !result.beep;
}

void Window::EnsureCursorVisible(const Buffer& buffer) {
    if (cursor_.row_ < viewport_.top_) {
        viewport_.top_ = cursor_.row_;
    } else if (cursor_.row_ - viewport_.top_ >= viewport_.rows_) {
        viewport_.top_ = cursor_.row_ - viewport_.rows_ + 1;
    }
    // 水平滚动以“展开后的显示列”为单位，不能直接使用含 Tab 的字符下标。
    const size_t column = BufferColumnToRenderColumn(buffer.GetLineAt(cursor_.row_), cursor_.column_);
    if (column < viewport_.left_) {
        viewport_.left_ = column;
    } else if (column - viewport_.left_ >= viewport_.columns_) {
        viewport_.left_ = column - viewport_.columns_ + 1;
    }
}

const Position& Window::GetCursor() const {
    return cursor_;
}

const Viewport& Window::GetViewport() const {
    return viewport_;
}

void Window::SetCursor(const Buffer& buffer, Position position, bool allow_line_end) {
    PlaceCursor(buffer, position, allow_line_end);
    UpdateDesiredColumn(buffer);
}

void Window::PlaceCursor(const Buffer& buffer, Position position, bool allow_line_end) {
    cursor_.row_ = std::min(position.row_, buffer.GetLineCount() - 1);
    const auto& line = buffer.GetLineAt(cursor_.row_);
    const size_t last = allow_line_end || line.empty() ? line.size() : line.size() - 1;
    cursor_.column_ = std::min(position.column_, last);
}

void Window::ClampCursor(const Buffer& buffer, bool allow_line_end) {
    PlaceCursor(buffer, cursor_, allow_line_end);
}

void Window::UpdateDesiredColumn(const Buffer& buffer) {
    desired_column_ = CursorVirtualColumn(buffer);
}

void Window::SetCursorContext(bool insert, std::optional<Position> visual_anchor) {
    insert_context_ = insert;
    anchor_context_ = visual_anchor;
}

size_t Window::CursorVirtualColumn(const Buffer& buffer) const {
    if (vcol_valid_ && vcol_position_ == cursor_ && vcol_version_ == buffer.GetVersion()) { return vcol_; }
    const auto& line = buffer.GetLineAt(cursor_.row_);
    size_t column = BufferColumnToRenderColumn(line, cursor_.column_);
    // Vim getvcol()：Tab 上的光标在 Normal 模式画在最后一格；Insert 中、或可视模式里光标不在 anchor 之后时画在第一格
    const bool before_anchor = anchor_context_ && !(*anchor_context_ < cursor_);
    if (cursor_.column_ < line.size() && line[cursor_.column_] == '\t' && !insert_context_ && !before_anchor) {
        column = BufferColumnToRenderColumn(line, cursor_.column_ + 1) - 1;
    }
    vcol_valid_ = true;
    vcol_position_ = cursor_;
    vcol_version_ = buffer.GetVersion();
    vcol_ = column;
    return column;
}

} // namespace sjtu
