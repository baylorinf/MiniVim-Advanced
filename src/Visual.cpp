/*
Visual.cpp
可视模式（README“Visual 模式”）。

- 选区由 anchor（按 v/V 时的位置）和当前光标两端确定，二者谁在前都可以。
- 与 Vim 一致：可视模式中光标可以停在非空行的行尾（换行处），
  这时选区包含这一行的换行（例如 v$、在短行上 j、l 走过最后一个字符）。
- operator 不等待 motion，直接作用于选区；范围就是选区本身，不做 Normal 模式的两条范围调整。
- [count]v / [count]V：重用上次可视操作的模式与大小（乘以 count），起点为当前光标。
*/
#include "Editor.hpp"
#include "Motion.hpp"
#include "TextLayout.hpp"

#include <algorithm>

namespace sjtu {

namespace {

std::size_t DisplayWidth(const std::string& line) { return BufferColumnToRenderColumn(line, line.size()); }

// 光标所在字符占据的最后一个显示列（Tab 占多列）
std::size_t EndDisplayColumn(const std::string& line, std::size_t column) {
    if (column >= line.size()) { return DisplayWidth(line); }
    return BufferColumnToRenderColumn(line, column + 1) - 1;
}

// 可视模式中按显示列取列：超过行宽时落在行尾（换行处），所以选区能包含换行
std::size_t VisualColumnFor(const std::string& line, std::size_t display) {
    if (line.empty()) { return 0; }
    if (display >= DisplayWidth(line)) { return line.size(); }
    return RenderColumnToBufferColumn(line, display);
}

} // namespace

void Editor::EnterVisual(bool linewise, const EditorAction& action) {
    visual_anchor_ = window_.GetCursor();
    visual_linewise_ = linewise;
    mode_ = Mode::Visual;
    message_.clear();
    normal_parser_.SetVisual(true);
    SyncCursorContext();
    if (!action.has_count_) { return; }

    const auto cursor = window_.GetCursor();
    const auto last = buffer_.GetLineCount() - 1;
    if (!last_visual_) {
        // 没有历史：v 选中 count 个字符（右移 count-1 次）；V 选中 count 行
        if (linewise) {
            window_.SetCursor(buffer_, {std::min(last, cursor.row_ + action.count_ - 1), cursor.column_}, false);
        } else {
            const auto& line = buffer_.GetLineAt(cursor.row_);
            const auto column = line.empty() ? 0 : std::min(line.size(), cursor.column_ + action.count_ - 1);
            window_.SetCursor(buffer_, {cursor.row_, column}, true);
        }
        return;
    }
    // 有历史：重用上次的模式；字符数（显示宽度）或行数乘以 count
    const auto& previous = *last_visual_;
    visual_linewise_ = previous.linewise;
    Position target = cursor;
    if (!previous.linewise) {
        const auto& line = buffer_.GetLineAt(cursor.row_);
        if (previous.vcol == kWantLineEnd) {
            target.column_ = line.size();
        } else if (previous.lines <= 1) {
            const auto start = BufferColumnToRenderColumn(line, cursor.column_);
            target.column_ = VisualColumnFor(line, start + MultiplyCount(previous.vcol, action.count_) - 1);
        } else {
            target.column_ = VisualColumnFor(line, previous.vcol);
        }
    }
    if (previous.lines > 1) {
        target.row_ = std::min(last, cursor.row_ + MultiplyCount(previous.lines, action.count_) - 1);
    }
    window_.SetCursor(buffer_, target, true);
    if (previous.vcol == kWantLineEnd) { window_.SetDesiredColumn(kWantLineEnd); }
}

void Editor::LeaveVisual() {
    mode_ = Mode::Normal;
    normal_parser_.SetVisual(false);
    SyncCursorContext();
    // 光标可能停在行尾的换行处：回到 Normal 时退回最后一个字符，并按实际位置更新 curswant（Vim 如此）
    const auto cursor = window_.GetCursor();
    const auto& line = buffer_.GetLineAt(cursor.row_);
    if (cursor.column_ > 0 && cursor.column_ >= line.size()) {
        window_.SetCursor(buffer_, cursor, false);
    }
}

void Editor::HandleVisual(KeyEvent key) {
    if (key.code_ == KeyCode::Escape) {
        LeaveVisual();
        return;
    }
    const auto action = normal_parser_.Feed(key);
    switch (action.kind_) {
    case ActionKind::None: return;
    case ActionKind::Move: VisualMove(action); return;
    case ActionKind::VisualChar:
    case ActionKind::VisualLine: {
        // 同类型再按一次退出；另一种类型则切换
        const bool linewise = action.kind_ == ActionKind::VisualLine;
        if (linewise == visual_linewise_) { LeaveVisual(); } else { visual_linewise_ = linewise; }
        return;
    }
    case ActionKind::VisualSwap: {
        const auto cursor = window_.GetCursor();
        const auto anchor = visual_anchor_;
        visual_anchor_ = cursor;
        SyncCursorContext();
        window_.SetCursor(buffer_, anchor, true);
        return;
    }
    case ActionKind::VisualOperator:
        ApplyVisualOperator(action.operator_, VisualRange(), action.register_, action.count_);
        return;
    case ActionKind::ScrollCursor:
    case ActionKind::ScrollLineDown:
    case ActionKind::ScrollLineUp:
    case ActionKind::HalfPageDown:
    case ActionKind::HalfPageUp:
        if (!ExecuteScroll(action)) { failed_ = true; }
        return;
    case ActionKind::SearchForward:
    case ActionKind::SearchBackward:
    default:
        return; // 其它命令在可视模式中不支持，忽略
    }
}

void Editor::VisualMove(const EditorAction& action) {
    const auto motion = *action.motion_;
    const auto cursor = window_.GetCursor();
    if (motion == Motion::TextObjectInner || motion == Motion::TextObjectAround) {
        // 文本对象：重新决定选区的两端；段落切换到行可视模式，其它对象切换到字符可视模式（Vim 如此）
        const auto object = SelectTextObject(buffer_, cursor, &visual_anchor_, visual_linewise_, action.argument_,
                                             motion == Motion::TextObjectAround, action.count_);
        if (!object.ok) { failed_ = true; return; }
        visual_anchor_ = object.start;
        SyncCursorContext();
        window_.SetCursor(buffer_, object.end, true);
        if (!object.keep_mode) { visual_linewise_ = object.linewise; }
        return;
    }
    if (motion == Motion::Right) {
        // 可视模式中 l 可以走到行尾的换行处
        const auto& line = buffer_.GetLineAt(cursor.row_);
        if (line.empty() || cursor.column_ >= line.size()) { failed_ = true; return; }
        window_.SetCursor(buffer_, {cursor.row_, std::min(line.size(), cursor.column_ + action.count_)}, true);
        return;
    }
    auto request = MakeMotionRequest(action);
    request.visual = true;
    if (!window_.ApplyMotion(buffer_, request)) {
        failed_ = true;
        return; // motion 失败（如行首按 h）：光标不动，也不做下面的行尾调整
    }
    // 竖直移动或 $ 之后：curswant 超过行宽时停在换行处
    const bool vertical = motion == Motion::Up || motion == Motion::Down;
    const auto desired = window_.GetDesiredColumn();
    if (vertical || desired == kWantLineEnd) {
        const auto position = window_.GetCursor();
        const auto& line = buffer_.GetLineAt(position.row_);
        if (!line.empty() && (desired == kWantLineEnd || desired >= DisplayWidth(line))) {
            window_.PlaceCursor(buffer_, {position.row_, line.size()}, true);
        }
    }
}

TextRange Editor::VisualRange() const {
    Position start = std::min(visual_anchor_, window_.GetCursor());
    Position end = std::max(visual_anchor_, window_.GetCursor());
    if (visual_linewise_) {
        start.column_ = 0; // Vim：整行可视操作的起点在第 0 列
        return {start, end, RangeType::Linewise};
    }
    const auto& last = buffer_.GetLineAt(end.row_);
    if (end.column_ >= last.size()) {
        // 终点在行尾（空行或换行处）：包含这一行的换行
        if (end.row_ + 1 < buffer_.GetLineCount()) { return {start, {end.row_ + 1, 0}, RangeType::Exclusive}; }
        return {start, {end.row_, last.size()}, RangeType::Exclusive};
    }
    return {start, end, RangeType::Inclusive};
}

void Editor::ApplyVisualOperator(Operator op, TextRange range, char reg, std::size_t levels) {
    // 记下本次选区的大小：[count]v 与 . 都用它在别处重新选出同样大小的区域
    VisualRepeat info;
    info.linewise = range.type == RangeType::Linewise;
    info.op = op;
    info.reg = reg;
    info.levels = levels;
    const auto start = range.start;
    const auto active = std::max(visual_anchor_, window_.GetCursor());
    info.lines = active.row_ - start.row_ + 1;
    if (window_.GetDesiredColumn() == kWantLineEnd) {
        info.vcol = kWantLineEnd;
    } else {
        const auto& end_line = buffer_.GetLineAt(active.row_);
        const auto end_vcol = EndDisplayColumn(end_line, active.column_);
        if (info.lines <= 1) {
            info.vcol = end_vcol - BufferColumnToRenderColumn(buffer_.GetLineAt(start.row_), start.column_) + 1;
        } else {
            info.vcol = end_vcol;
        }
    }
    last_visual_ = info;
    if (!pending_visual_replay_) {
        // 交互执行的可视操作成为 . 的记录：只记录 operator 之后的按键（c 的插入内容）
        command_visual_ = info;
        command_lines_ = buffer_.GetLines();
        command_repeatable_ = true;
        command_count_ = 1;
        command_has_count_ = false;
        command_keys_.clear();
        skip_command_key_ = true;
    }

    // 退出可视模式，再按普通 operator 执行（不做范围调整）
    mode_ = Mode::Normal;
    normal_parser_.SetVisual(false);
    SyncCursorContext();
    restore_candidate_ = range.start; // 撤销恢复位置：选择范围起点
    window_.PlaceCursor(buffer_, window_.GetCursor(), false);
    ApplyOperator(op, range, reg, levels, false);
    const bool multi_line_change = op == Operator::Change && range.type == RangeType::Linewise
        && range.end.row_ > range.start.row_;
    if (!multi_line_change) { restore_candidate_ = range.start; } // 多行整行 c 保留 ApplyOperator 的特殊位置
}

RenderSelection Editor::CurrentSelection() const {
    RenderSelection selection;
    if (mode_ != Mode::Visual) { return selection; }
    selection.active = true;
    selection.linewise = visual_linewise_;
    selection.start = std::min(visual_anchor_, window_.GetCursor());
    selection.end = std::max(visual_anchor_, window_.GetCursor());
    return selection;
}

} // namespace sjtu
