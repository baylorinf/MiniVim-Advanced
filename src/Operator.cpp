/*
Operator.cpp
Editor 中“修改文本”的那一半：operator（d c y < >）、寄存器、粘贴、r、~、J。

一条 operator 命令的流水线（README“Motion 与 Operator 机制”）：
    解析命令 -> 计算范围 -> 执行修改 -> 更新状态
1. ResolveMotionRange / ResolveLineRange：让 motion 只负责“范围”，不决定最终光标。
2. ApplyOperator：先排序，再做两条 Vim 的范围调整，最后按 operator 分发。
*/
#include "Editor.hpp"
#include "Motion.hpp"
#include "TextLayout.hpp"

#include <algorithm>
#include <cctype>

namespace sjtu {

namespace {

bool IsBlank(char c) { return c == ' ' || c == '\t'; }

// 起点之前是否只有空白（Vim inindent(0)）
bool InIndent(const std::string& line, std::size_t column) {
    for (std::size_t i = 0; i < column && i < line.size(); ++i) {
        if (!IsBlank(line[i])) { return false; }
    }
    return true;
}

// 前导空白的显示宽度（Tab 对齐到 4 的倍数）
std::size_t IndentWidth(const std::string& line) {
    std::size_t width = 0;
    for (char c : line) {
        if (c == ' ') { ++width; }
        else if (c == '\t') { width = (width / 4 + 1) * 4; }
        else { break; }
    }
    return width;
}

} // namespace

bool Editor::ResolveMotionRange(const EditorAction& action, TextRange& range) {
    const auto motion = *action.motion_;
    if (motion == Motion::TextObjectInner || motion == Motion::TextObjectAround) {
        // 文本对象直接给出范围的两端，不以光标为起点
        const auto object = SelectTextObject(buffer_, window_.GetCursor(), nullptr, false, action.argument_,
                                             motion == Motion::TextObjectAround, action.count_);
        if (!object.ok) { return false; }
        range.start = object.start;
        range.end = object.end;
        range.type = object.type;
        return true;
    }
    auto request = MakeMotionRequest(action);
    request.for_operator = true;
    request.change_word = action.operator_ == Operator::Change;
    request.desired_column = window_.GetDesiredColumn();
    const auto result = ComputeMotion(buffer_, window_.GetCursor(), request);
    if (result.failed) { return false; } // motion 失败：取消整条命令，什么都不改
    range.start = window_.GetCursor();
    range.end = result.target;
    range.type = result.type;
    return true;
}

bool Editor::ResolveLineRange(std::size_t count, TextRange& range) {
    const auto cursor = window_.GetCursor();
    const auto last = buffer_.GetLineCount() - 1;
    // 与 Vim 的 cursor_down 一致：已在末行还要求多行时失败；否则截断到文件末尾
    if (count > 1 && cursor.row_ >= last) { return false; }
    range.start = cursor;
    // 终点保留当前列：只有一行时 start == end，yy 之后光标原地不动
    range.end = {std::min(last, cursor.row_ + (count - 1)), cursor.column_};
    range.type = RangeType::Linewise;
    return true;
}

void Editor::ApplyOperator(Operator op, TextRange range, char reg, std::size_t shift_levels, bool adjust) {
    Position start = std::min(range.start, range.end);
    Position end = std::max(range.start, range.end);
    RangeType type = range.type;

    // 空的 exclusive 范围：d/y/</> 无效果且不覆盖寄存器；c 按“空 Change”直接进入 Insert
    if (type == RangeType::Exclusive && start == end) {
        restore_candidate_ = start;
        if (op == Operator::Change) { EnterInsert(start); return; }
        // 光标仍然移到范围起点（Vim 如此）。普通 motion 的起点就是光标；文本对象（如 "" 上的 di"）则不一定
        window_.SetCursor(buffer_, start, false);
        return;
    }
    // Vim 规则 1：exclusive 且终点在较后一行的第 0 列 -> 终点退到上一行行尾变成 inclusive；
    // 若起点之前只有空白，则整个范围变成 linewise（README 中 w/cw 的跨行特例就来自这里）
    if (adjust && type == RangeType::Exclusive && end.column_ == 0 && end.row_ > start.row_) {
        --end.row_;
        if (InIndent(buffer_.GetLineAt(start.row_), start.column_)) {
            type = RangeType::Linewise;
        } else {
            const auto length = buffer_.GetLineAt(end.row_).size();
            end.column_ = length;
            if (length > 0) {
                end.column_ = length - 1;
                type = RangeType::Inclusive;
            }
        }
    }
    // Vim 规则 2（只对 d）：跨行的字符删除，若起点之前只有空白、终点之后也只有空白，改为整行删除
    if (adjust && op == Operator::Delete && type != RangeType::Linewise && end.row_ > start.row_) {
        const auto& last = buffer_.GetLineAt(end.row_);
        std::size_t after = end.column_ + (type == RangeType::Inclusive ? 1 : 0);
        while (after < last.size() && IsBlank(last[after])) { ++after; }
        if (after >= last.size() && InIndent(buffer_.GetLineAt(start.row_), start.column_)) {
            type = RangeType::Linewise;
        }
    }

    if (type == RangeType::Linewise) {
        const std::size_t first = start.row_;
        const std::size_t count = end.row_ - start.row_ + 1;
        // 撤销恢复位置：整行 d 取第一受影响行（就是原光标行时保留原列）；整行 c 与缩进取第 0 列
        const auto cursor = window_.GetCursor();
        restore_candidate_ = {first, op == Operator::Delete && first == cursor.row_ ? cursor.column_ : 0};
        // Vim 的怪癖：多行的整行 c 先把光标下移一行、删掉后面的行，撤销记录的光标因此是第二行
        if (op == Operator::Change && count > 1) { restore_candidate_ = {first + 1, 0}; }
        if (count == 1 && op != Operator::Delete && op != Operator::Yank) { SaveLineForU(first); }
        if (op == Operator::ShiftLeft || op == Operator::ShiftRight) {
            ShiftLines(first, end.row_, op == Operator::ShiftRight, shift_levels);
            return;
        }
        if (op == Operator::ToggleCase) {
            ToggleCaseRange({first, 0}, {end.row_, 0}, true);
            window_.SetCursor(buffer_, start, false);
            return;
        }
        RegisterContent content;
        content.linewise = true;
        for (std::size_t row = first; row <= end.row_; ++row) { content.pieces.push_back(buffer_.GetLineAt(row)); }
        registers_.Write(reg, std::move(content));
        switch (op) {
        case Operator::Yank:
            // 向后复制保留原光标；向前复制回到 motion 目标（start 就是两者中较早的那个）
            window_.SetCursor(buffer_, start, false);
            return;
        case Operator::Delete: {
            buffer_.EraseLines(first, count);
            const auto row = std::min(first, buffer_.GetLineCount() - 1);
            window_.SetCursor(buffer_, {row, FirstNonBlankColumn(buffer_.GetLineAt(row))}, false);
            return;
        }
        case Operator::Change:
            // 删除其余各行，把第一行清空并在其中插入（不自动缩进）
            if (count > 1) { buffer_.EraseLines(first + 1, count - 1); }
            buffer_.ReplaceLine(first, std::string{});
            EnterInsert({first, 0});
            return;
        default: return;
        }
    }

    // 字符范围：换算成半开区间 [from, to)
    const Position from = start;
    Position to = end;
    if (type == RangeType::Inclusive) {
        to.column_ = std::min(end.column_ + 1, buffer_.GetLineAt(end.row_).size());
    }
    restore_candidate_ = from; // 字符范围的恢复位置：规范化后的范围起点
    if (from.row_ == to.row_ && op != Operator::Yank) { SaveLineForU(from.row_); }
    if (op == Operator::ShiftLeft || op == Operator::ShiftRight) {
        restore_candidate_ = {from.row_, 0};
        // 缩进按“范围中实际包含字符或换行的行”处理
        ShiftLines(from.row_, to.row_, op == Operator::ShiftRight, shift_levels);
        return;
    }
    if (op == Operator::ToggleCase) {
        ToggleCaseRange(from, to, false);
        window_.SetCursor(buffer_, from, false);
        return;
    }
    if (!(from < to)) {
        // 例如在空行上 d$：inclusive 但没有字符可取
        if (op == Operator::Change) { EnterInsert(from); }
        return;
    }
    registers_.Write(reg, RegisterContent{buffer_.GetText(from, to), false});
    switch (op) {
    case Operator::Yank:
        window_.SetCursor(buffer_, from, false);
        return;
    case Operator::Delete:
        buffer_.EraseText(from, to);
        window_.SetCursor(buffer_, from, false); // 删到行尾时 SetCursor 自动退到最后一个字符
        return;
    case Operator::Change:
        buffer_.EraseText(from, to);
        EnterInsert(from);
        return;
    default: return;
    }
}

void Editor::ToggleCaseRange(Position from, Position to, bool linewise) {
    // 翻转 [from, to) 中字母的大小写；linewise 时处理 from.row_..to.row_ 的整行。没有字母变化就不算修改。
    for (std::size_t row = from.row_; row <= to.row_ && row < buffer_.GetLineCount(); ++row) {
        const auto& line = buffer_.GetLineAt(row);
        std::size_t begin = linewise || row != from.row_ ? 0 : from.column_;
        std::size_t end = linewise || row != to.row_ ? line.size() : std::min(to.column_, line.size());
        std::string updated = line;
        for (std::size_t i = begin; i < end; ++i) {
            const auto c = static_cast<unsigned char>(updated[i]);
            if (std::islower(c)) { updated[i] = static_cast<char>(std::toupper(c)); }
            else if (std::isupper(c)) { updated[i] = static_cast<char>(std::tolower(c)); }
        }
        if (updated != line) {
            if (from.row_ == to.row_) { SaveLineForU(row); }
            buffer_.ReplaceLine(row, std::move(updated));
        }
    }
}

void Editor::ShiftLines(std::size_t first, std::size_t last, bool right, std::size_t levels) {
    // 前导空白统一换成空格：右移 W + 4*levels，左移 max(0, W - 4*levels)；真正空行保持为空
    for (std::size_t row = first; row <= last; ++row) {
        const auto& line = buffer_.GetLineAt(row);
        if (line.empty()) { continue; }
        const auto width = IndentWidth(line);
        const auto amount = MultiplyCount(4, levels);
        const auto target = right ? width + amount : (width > amount ? width - amount : 0);
        const auto body = line.find_first_not_of(" \t");
        std::string updated(target, ' ');
        if (body != std::string::npos) { updated += line.substr(body); }
        if (updated != line) { buffer_.ReplaceLine(row, std::move(updated)); }
    }
    // 光标到第一条受影响行，列按 ^ 的规则（即使文本没有变化）
    window_.SetCursor(buffer_, {first, FirstNonBlankColumn(buffer_.GetLineAt(first))}, false);
}

bool Editor::Put(const EditorAction& action) {
    const auto& stored = registers_.Read(action.register_);
    if (!stored) {
        message_ = "E353: Nothing in register ";
        message_ += action.register_ == 0 ? '"' : action.register_;
        return false;
    }
    const RegisterContent content = *stored; // 复制一份：粘贴不能改变寄存器
    const bool after = action.kind_ == ActionKind::PutAfter;
    const auto cursor = window_.GetCursor();
    const auto count = action.count_;

    if (content.linewise) {
        std::vector<std::string> lines;
        lines.reserve(content.pieces.size() * std::min<std::size_t>(count, 4096));
        for (std::size_t i = 0; i < count; ++i) { lines.insert(lines.end(), content.pieces.begin(), content.pieces.end()); }
        const auto row = cursor.row_ + (after ? 1 : 0);
        buffer_.InsertLines(row, lines);
        // 光标：新插入第一行的第一个非空白字符（全空白时停在最后一个字符）
        window_.SetCursor(buffer_, {row, FirstNonBlankColumn(buffer_.GetLineAt(row))}, false);
        return true;
    }

    // 字符型：count 份首尾相接（多段时，上一份的最后一段和下一份的第一段在同一行）
    std::vector<std::string> pieces;
    for (std::size_t i = 0; i < count; ++i) {
        if (pieces.empty()) {
            pieces = content.pieces;
        } else {
            pieces.back() += content.pieces.front();
            pieces.insert(pieces.end(), content.pieces.begin() + 1, content.pieces.end());
        }
    }
    const auto& line = buffer_.GetLineAt(cursor.row_);
    Position at = cursor;
    if (after && !line.empty()) { at.column_ = cursor.column_ + 1; } // p 插在当前字符之后
    if (pieces.size() == 1) { SaveLineForU(cursor.row_); }
    const auto end = buffer_.InsertText(at, pieces);
    if (pieces.size() == 1) {
        // 单行：光标停在最后一个被插入的字符上
        const auto column = end.column_ > at.column_ ? end.column_ - 1 : at.column_;
        window_.SetCursor(buffer_, {at.row_, column}, false);
    } else {
        // 多行：与 Vim 一致，光标停在第一个被插入的字符上
        window_.SetCursor(buffer_, at, false);
    }
    return true;
}

bool Editor::ReplaceCharacters(std::size_t count, char value) {
    const auto cursor = window_.GetCursor();
    const auto& line = buffer_.GetLineAt(cursor.row_);
    // 剩余字符不足 count 个（含空行）：整个命令失败，什么都不改
    if (line.empty() || count > line.size() - cursor.column_) { return false; }
    std::string updated = line;
    for (std::size_t i = 0; i < count; ++i) { updated[cursor.column_ + i] = value; }
    SaveLineForU(cursor.row_);
    buffer_.ReplaceLine(cursor.row_, std::move(updated)); // 相同字符也算一次编辑
    window_.SetCursor(buffer_, {cursor.row_, cursor.column_ + count - 1}, false);
    return true;
}

bool Editor::ToggleCase(std::size_t count) {
    const auto cursor = window_.GetCursor();
    const auto& line = buffer_.GetLineAt(cursor.row_);
    if (line.empty()) { return false; }
    const auto n = std::min(count, line.size() - cursor.column_);
    std::string updated = line;
    for (std::size_t i = cursor.column_; i < cursor.column_ + n; ++i) {
        const auto c = static_cast<unsigned char>(updated[i]);
        if (std::islower(c)) { updated[i] = static_cast<char>(std::toupper(c)); }
        else if (std::isupper(c)) { updated[i] = static_cast<char>(std::tolower(c)); }
    }
    // 全部不是字母时不算修改，但光标照样移动
    if (updated != line) {
        SaveLineForU(cursor.row_);
        buffer_.ReplaceLine(cursor.row_, std::move(updated));
    }
    window_.SetCursor(buffer_, {cursor.row_, cursor.column_ + n}, false);
    return true;
}

bool Editor::JoinLines(std::size_t count) {
    const auto row = window_.GetCursor().row_;
    if (row + 1 >= buffer_.GetLineCount()) { return false; } // 已是末行：无效果
    const auto total = std::min(std::max<std::size_t>(count, 2), buffer_.GetLineCount() - row);
    std::size_t cursor_column = 0;
    for (std::size_t step = 1; step < total; ++step) {
        std::string current = buffer_.GetLineAt(row);
        const auto& next_line = buffer_.GetLineAt(row + 1);
        const auto body = next_line.find_first_not_of(" \t");
        const std::string next = body == std::string::npos ? std::string{} : next_line.substr(body);
        // 规则：下一行去掉前导空白后非空、累计结果非空且末尾不是空白、下一行不以 ) 开头 -> 加一个空格
        const bool space = !next.empty() && !current.empty() && !IsBlank(current.back()) && next.front() != ')';
        cursor_column = current.size(); // 最后一次拼接之前累计结果的长度
        if (space) { current += ' '; }
        buffer_.ReplaceLine(row + 1, next);
        buffer_.ReplaceLine(row, current);
        buffer_.JoinLine(row); // 用 JoinLine 合并，下一行的标记会随文字搬到本行
    }
    window_.SetCursor(buffer_, {row, cursor_column}, false); // 超出合法范围时 SetCursor 钳制到行末
    return true;
}

void Editor::ExecuteOperatorAction(const EditorAction& action) {
    TextRange range;
    const bool ok = action.motion_ ? ResolveMotionRange(action, range) : ResolveLineRange(action.count_, range);
    if (!ok) {
        failed_ = true;
        return;
    }
    ApplyOperator(action.operator_, range, action.register_);
}

} // namespace sjtu
