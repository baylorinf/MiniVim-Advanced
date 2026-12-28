/*
Undo.cpp
撤销、重做、U 与 . 重复（README“撤销和重做”“重复一个修改”）。

撤销单元怎样形成：
- Buffer 的每次修改都会让版本号 +1。
- 每个交互按键开始时，Editor 记下“候选恢复位置”（ProcessKey）；本单元第一次真正修改时，
  候选位置成为本单元的恢复位置（所以宏里第一条有效编辑决定恢复位置）。
- 交互按键处理完（含它引发的 . / 宏重放）、回到 Normal 且没有未完成命令时，
  若版本号变化过，就把当前状态作为一个历史节点提交（CommitUndoUnit）。
  因而一次 Insert session、一次 @a 宏回放都各自只形成一个撤销单元。
*/
#include "Editor.hpp"
#include "Motion.hpp"
#include "TextLayout.hpp"

namespace sjtu {

void Editor::CommitUndoUnit() {
    if (buffer_.GetVersion() == committed_version_) {
        unit_restore_.reset(); // 没有任何修改（例如 i<Esc>）：不建立节点
        return;
    }
    history_.Push(buffer_, unit_restore_.value_or(window_.GetCursor()));
    committed_version_ = buffer_.GetVersion();
    unit_restore_.reset();
}

void Editor::RestoreFromHistory(Position restore) {
    // 恢复文本；标记采用“快照里有的就恢复，没有的保留当前值”，与 Vim 只恢复当时已设置的标记一致
    auto snapshot = history_.CurrentSnapshot();
    const auto line_snapshot = buffer_.GetLineSnapshot();
    for (std::size_t i = 0; i < snapshot.marks.size(); ++i) {
        if (!snapshot.marks[i]) { snapshot.marks[i] = buffer_.GetMark(static_cast<char>('a' + i)); }
    }
    buffer_.RestoreSnapshot(snapshot);
    // U 的行快照不随普通撤销改变；目标行已经不存在时失效
    if (line_snapshot && line_snapshot->row < buffer_.GetLineCount()) {
        buffer_.SetLineSnapshot(line_snapshot);
    } else {
        buffer_.SetLineSnapshot(std::nullopt);
    }
    buffer_.SetModified(!history_.IsAtSaved()); // modified 按节点身份判断
    committed_version_ = buffer_.GetVersion();
    // 恢复位置在目标文本中钳制；curswant 随之更新。
    // 恢复行已不存在（例如重做“删到文件末尾”）时，与 Vim 一致落在末行的第一个非空白字符。
    if (restore.row_ >= buffer_.GetLineCount()) {
        const auto row = buffer_.GetLineCount() - 1;
        window_.SetCursor(buffer_, {row, FirstNonBlankColumn(buffer_.GetLineAt(row))}, false);
        return;
    }
    window_.SetCursor(buffer_, restore, false);
}

void Editor::Undo(std::size_t count) {
    CommitUndoUnit();
    if (!history_.CanUndo()) {
        // 无可撤销：文本、光标、视口都不动，但 curswant 更新为实际显示列
        window_.UpdateDesiredColumn(buffer_);
        message_ = "Already at oldest change";
        failed_ = true;
        return;
    }
    Position restore{};
    for (std::size_t i = 0; i < count && history_.CanUndo(); ++i) { restore = history_.Undo(); }
    RestoreFromHistory(restore);
}

void Editor::Redo(std::size_t count) {
    CommitUndoUnit();
    if (!history_.CanRedo()) {
        window_.UpdateDesiredColumn(buffer_);
        message_ = "Already at newest change";
        failed_ = true;
        return;
    }
    Position restore{};
    for (std::size_t i = 0; i < count && history_.CanRedo(); ++i) { restore = history_.Redo(); }
    RestoreFromHistory(restore);
}

void Editor::SaveLineForU(std::size_t row) {
    // 在建立快照后的同一行上继续修改，不覆盖原快照；改到另一行时替换
    const auto& current = buffer_.GetLineSnapshot();
    if (current && current->row == row) { return; }
    const auto cursor = window_.GetCursor();
    buffer_.SetLineSnapshot(LineSnapshot{row, buffer_.GetLineAt(row), cursor.row_ == row ? cursor.column_ : 0});
}

bool Editor::UndoLine() {
    const auto snapshot = buffer_.GetLineSnapshot();
    if (!snapshot || snapshot->row >= buffer_.GetLineCount()) {
        window_.UpdateDesiredColumn(buffer_); // 无有效快照：只更新 curswant
        return false;
    }
    CommitUndoUnit(); // U 是一次独立的修改，先结束之前的单元
    const auto cursor = window_.GetCursor();
    const auto row = snapshot->row;
    // 恢复前的行内容成为新的快照，所以连续 U 会在两种内容之间切换
    LineSnapshot next{row, buffer_.GetLineAt(row), cursor.row_ == row ? cursor.column_ : snapshot->column};
    buffer_.ReplaceLine(row, snapshot->content);
    buffer_.SetLineSnapshot(next);
    window_.SetCursor(buffer_, {row, snapshot->column}, false);
    return true;
}

bool Editor::IsRepeatable(const EditorAction& action) {
    switch (action.kind_) {
    case ActionKind::InsertBefore:
    case ActionKind::InsertAfter:
    case ActionKind::InsertAtStart:
    case ActionKind::InsertAtEnd:
    case ActionKind::OpenBelow:
    case ActionKind::OpenAbove:
    case ActionKind::DeleteForward:
    case ActionKind::DeleteBackward:
    case ActionKind::DeleteToEnd:
    case ActionKind::ChangeToEnd:
    case ActionKind::PutAfter:
    case ActionKind::PutBefore:
    case ActionKind::Replace:
    case ActionKind::ToggleCase:
    case ActionKind::Join:
        return true;
    case ActionKind::Operator:
    case ActionKind::OperatorSearch:
        return action.operator_ != Operator::Yank; // y 不修改文本，不能被 . 重复
    default:
        return false;
    }
}

void Editor::Repeat(const EditorAction& action) {
    if (!repeat_) { return; }
    if (repeat_->visual) {
        // 可视操作的重复：从光标处选出同样大小的区域再执行同一个 operator（count 被忽略）
        const auto info = *repeat_->visual;
        const auto keys = repeat_->keys;
        const auto cursor = window_.GetCursor();
        const auto last = buffer_.GetLineCount() - 1;
        const auto end_row = std::min(last, cursor.row_ + info.lines - 1);
        TextRange range;
        if (info.linewise) {
            range = {{cursor.row_, 0}, {end_row, 0}, RangeType::Linewise};
        } else {
            const auto& line = buffer_.GetLineAt(end_row);
            Position end{end_row, 0};
            if (info.vcol == kWantLineEnd) {
                end.column_ = line.size();
            } else {
                const auto base = info.lines <= 1 ? BufferColumnToRenderColumn(line, cursor.column_) : 0;
                const auto display = base + info.vcol - (info.lines <= 1 ? 1 : 0);
                end.column_ = display >= BufferColumnToRenderColumn(line, line.size())
                    ? line.size() : RenderColumnToBufferColumn(line, display);
            }
            visual_anchor_ = cursor;
            if (end.column_ >= line.size()) {
                range = end.row_ < last ? TextRange{cursor, {end.row_ + 1, 0}, RangeType::Exclusive}
                                        : TextRange{cursor, {end.row_, line.size()}, RangeType::Exclusive};
            } else {
                range = {cursor, end, RangeType::Inclusive};
            }
        }
        visual_anchor_ = cursor;
        command_lines_ = buffer_.GetLines();
        pending_visual_replay_ = true;
        ApplyVisualOperator(info.op, range, info.reg, info.levels);
        pending_visual_replay_ = false;
        // c 的插入内容随后重放；重放本身会重新成为 . 记录，这里先保住可视信息
        command_visual_ = info;
        command_repeatable_ = true;
        command_keys_.clear();
        skip_command_key_ = true; // '.' 本身不进入新的记录
        pending_keys_.insert(pending_keys_.begin(), keys.begin(), keys.end());
        return;
    }
    // 重放：count（新给的 count 覆盖记录中的）+ 记录的按键。按键进入待执行队列，
    // 在本次交互按键内执行完，所以整个重复只形成一个撤销单元。
    const auto count = action.has_count_ ? action.count_ : repeat_->count;
    const bool has_count = action.has_count_ || repeat_->has_count;
    std::deque<KeyEvent> keys;
    if (has_count) {
        for (char digit : std::to_string(count)) { keys.push_back(KeyEvent::Character(digit)); }
    }
    keys.insert(keys.end(), repeat_->keys.begin(), repeat_->keys.end());
    pending_keys_.insert(pending_keys_.begin(), keys.begin(), keys.end());
}

} // namespace sjtu
