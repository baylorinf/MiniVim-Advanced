#include "Motion.hpp"

#include <algorithm>
#include <cctype>
#include <vector>

#include "TextLayout.hpp"

// 单词移动和 % 的规则细节非常多（空行算一个 word、e 跳过空行、跨行时的停靠点……）。
// 与其自己“猜”规则，这里照搬 Vim 源码（textobject.c / search.c / normal.c）的算法，
// 只把 Vim 的全局光标换成局部的 Walker。注释里标出了对应的 Vim 函数名，方便对照。
namespace sjtu {

namespace {

// Walker 模拟 Vim 的 inc()/dec()：光标除了停在字符上，还可以停在“行尾 NUL”上
// （column == 行长度）。很多单词规则正是靠“走到 NUL 就算越过了行尾”来判断的。
class Walker {
public:
    Walker(const Buffer& buffer, Position position, bool bigword)
        : buffer_(&buffer), pos_(position), bigword_(bigword) {}

    // 返回值与 Vim inc() 一致：0 行内前进到字符；2 前进到行尾 NUL；1 跨到下一行行首；-1 已在文件末尾
    int Inc() {
        const auto& line = buffer_->GetLineAt(pos_.row_);
        if (pos_.column_ < line.size()) {
            ++pos_.column_;
            return pos_.column_ < line.size() ? 0 : 2;
        }
        if (pos_.row_ + 1 < buffer_->GetLineCount()) {
            ++pos_.row_;
            pos_.column_ = 0;
            return 1;
        }
        return -1;
    }

    // 与 Vim dec() 一致：0 行内后退；1 退到上一行的行尾 NUL；-1 已在文件开头
    int Dec() {
        if (pos_.column_ > 0) {
            --pos_.column_;
            return 0;
        }
        if (pos_.row_ > 0) {
            --pos_.row_;
            pos_.column_ = buffer_->GetLineAt(pos_.row_).size();
            return 1;
        }
        return -1;
    }

    // Vim cls()：0 空白(含行尾 NUL)，1 标点等其它非空白，2 单词字符；WORD 模式下非空白都算 1
    int Class() const {
        const auto& line = buffer_->GetLineAt(pos_.row_);
        const char c = pos_.column_ < line.size() ? line[pos_.column_] : '\0';
        if (c == ' ' || c == '\t' || c == '\0') { return 0; }
        if (bigword_) { return 1; }
        const auto byte = static_cast<unsigned char>(c);
        return (std::isalnum(byte) || c == '_') ? 2 : 1;
    }

    bool OnEmptyLine() const { return pos_.column_ == 0 && buffer_->GetLineAt(pos_.row_).empty(); }
    bool OnLastLine() const { return pos_.row_ + 1 == buffer_->GetLineCount(); }

    // Vim skip_chars()：跳过同类字符；撞到文件边界返回 true
    bool SkipClass(int cls, bool forward) {
        while (Class() == cls) {
            if ((forward ? Inc() : Dec()) == -1) { return true; }
        }
        return false;
    }

    const Buffer* buffer_;
    Position pos_;
    bool bigword_;
};

// Vim fwd_word()：eol 为 true（operator 中）时，最后一次计数在行尾停下，不越到下一行。
bool ForwardWord(Walker& w, size_t count, bool eol) {
    while (count-- > 0) {
        const int start_class = w.Class();
        const bool last_line = w.OnLastLine();
        int i = w.Inc();
        if (i == -1 || (i >= 1 && last_line)) { return false; } // 已在文件最后一个字符
        if (i >= 1 && eol && count == 0) { return true; }      // 已在行尾字符
        // 先走出当前单词
        if (start_class != 0) {
            while (w.Class() == start_class) {
                i = w.Inc();
                if (i == -1 || (i >= 1 && eol && count == 0)) { return true; }
            }
        }
        // 再跳过空白；空行本身算一个 word，所以落到空行就停
        while (w.Class() == 0) {
            if (w.OnEmptyLine()) { break; }
            i = w.Inc();
            if (i == -1 || (i >= 1 && eol && count == 0)) { return true; }
        }
    }
    return true;
}

// Vim end_word()：stop 用于 cw（第一次不跨词），empty 为 true 时在空行停下（e 传 false，所以跳过空行）。
bool EndWord(Walker& w, size_t count, bool stop, bool empty) {
    while (count-- > 0) {
        const int start_class = w.Class();
        if (w.Inc() == -1) { return false; }
        if (w.Class() == start_class && start_class != 0) {
            // 在单词中间：走到本单词末尾即可
            if (w.SkipClass(start_class, true)) { return false; }
        } else if (!stop || start_class == 0) {
            // 已在单词末尾：跳过空白，再走到下一个单词的末尾
            bool stopped_on_empty = false;
            while (w.Class() == 0) {
                if (w.OnEmptyLine() && empty) { stopped_on_empty = true; break; }
                if (w.Inc() == -1) { return false; }
            }
            if (stopped_on_empty) { stop = false; continue; }
            if (w.SkipClass(w.Class(), true)) { return false; }
        }
        w.Dec(); // 多走了一个字符，退回到单词最后一个字符上
        stop = false;
    }
    return true;
}

// Vim bck_word()：向后到第 count 个单词的开头；遇到空行也停。
bool BackWord(Walker& w, size_t count, bool stop) {
    while (count-- > 0) {
        const int start_class = w.Class();
        if (w.Dec() == -1) { return false; } // 本来就在文件开头
        bool finished = false;
        if (!stop || start_class == w.Class() || start_class == 0) {
            // 跳过单词前的空白；空行算一个 word
            while (w.Class() == 0) {
                if (w.OnEmptyLine()) { finished = true; break; }
                if (w.Dec() == -1) { return true; } // 撞到文件开头就停在这里
            }
            if (!finished && w.SkipClass(w.Class(), false)) { return true; }
        }
        if (!finished) { w.Inc(); } // 多退了一格
        stop = false;
    }
    return true;
}

// Vim bckend_word()：向后到第 count 个单词的结尾（ge / gE）。
// eol 为 true（文本对象中）时，一旦退到上一行就停下。
bool BackEndWord(Walker& w, size_t count, bool eol = false) {
    while (count-- > 0) {
        const int start_class = w.Class();
        int i = w.Dec();
        if (i == -1) { return false; }
        if (eol && i == 1) { return true; }
        if (start_class != 0) {
            while (w.Class() == start_class) {
                i = w.Dec();
                if (i == -1 || (eol && i == 1)) { return true; }
            }
        }
        while (w.Class() == 0) {
            if (w.OnEmptyLine()) { break; }
            i = w.Dec();
            if (i == -1 || (eol && i == 1)) { return true; }
        }
    }
    return true;
}

// Vim adjust_cursor()：光标不能停在非空行的行尾 NUL 上；退回一格，并让 operator 的范围变为 inclusive。
bool AdjustOffEnd(const Buffer& buffer, Position& pos) {
    const auto& line = buffer.GetLineAt(pos.row_);
    if (pos.column_ > 0 && pos.column_ >= line.size()) {
        pos.column_ = line.size() - 1;
        return true;
    }
    return false;
}

MotionResult WordMotion(const Buffer& buffer, Position cursor, const MotionRequest& request) {
    const auto m = request.motion;
    const bool big = m == Motion::BigWordForward || m == Motion::BigWordEnd
        || m == Motion::BigWordBackward || m == Motion::BigWordEndBackward;
    Walker w(buffer, cursor, big);
    MotionResult result;

    if (m == Motion::WordBackward || m == Motion::BigWordBackward
        || m == Motion::WordEndBackward || m == Motion::BigWordEndBackward) {
        const bool backward_end = m == Motion::WordEndBackward || m == Motion::BigWordEndBackward;
        const bool ok = backward_end ? BackEndWord(w, request.count) : BackWord(w, request.count, false);
        result.target = w.pos_;
        AdjustOffEnd(buffer, result.target);
        result.type = backward_end ? RangeType::Inclusive : RangeType::Exclusive;
        result.failed = !ok; // Vim 在这里 clearopbeep：operator 被取消，但光标可能已经移动
        return result;
    }

    bool word_end = m == Motion::WordEnd || m == Motion::BigWordEnd;
    bool stop = false;
    if (!word_end && request.change_word) {
        // 课程特例 cw：在非空白字符上 cw == ce；在空白上仍按普通 w
        const auto& line = buffer.GetLineAt(cursor.row_);
        if (cursor.column_ < line.size() && line[cursor.column_] != ' ' && line[cursor.column_] != '\t') {
            word_end = true;
            stop = true;
        }
    }
    bool inclusive = word_end;
    const bool ok = word_end ? EndWord(w, request.count, stop, false)
                             : ForwardWord(w, request.count, request.for_operator);
    result.target = w.pos_;
    if (cursor < result.target && !request.visual && AdjustOffEnd(buffer, result.target)) {
        inclusive = true; // 课程特例：dw 到行尾时包含最后一个字符但不包含换行
    }
    result.type = inclusive ? RangeType::Inclusive : RangeType::Exclusive;
    // Vim：w/e 失败时，operator 照常执行；单独移动则响铃（光标已经停在文件末尾）
    if (!ok && !request.for_operator) { result.beep = true; }
    return result;
}

// 检查 col 前一个字符是否为 ch（Vim check_prevcol），并把 col 改成前一列。
bool PrevColumnIs(const std::string& line, long& col, char ch) {
    --col;
    return col >= 0 && line[static_cast<size_t>(col)] == ch;
}

int CountBackslashesBefore(const std::string& line, long col) {
    int count = 0;
    while (PrevColumnIs(line, col, '\\')) { ++count; }
    return count;
}

// Vim findmatchlimit() 中与括号有关的部分：从光标处向右找第一个括号，再找它的配对。
// 双引号内的括号被跳过（仅当本行引号成对时），反斜杠转义的括号与未转义的不配对。
bool FindMatchingBracket(const Buffer& buffer, Position cursor, Position& out) {
    const std::string pairs = "(){}[]";
    const std::string* line = &buffer.GetLineAt(cursor.row_);
    long row = static_cast<long>(cursor.row_);
    long col = static_cast<long>(cursor.column_);
    if (col >= static_cast<long>(line->size()) && col > 0) { col = static_cast<long>(line->size()) - 1; }
    char initc = 0;
    char findc = 0;
    bool backwards = false;
    for (; col < static_cast<long>(line->size()); ++col) {
        const auto index = pairs.find((*line)[static_cast<size_t>(col)]);
        if (index != std::string::npos) {
            initc = pairs[index];
            findc = pairs[index ^ 1U];
            backwards = (index & 1U) != 0;
            break;
        }
    }
    if (initc == 0) { return false; } // 当前行没有候选，失败且不尝试别的候选
    const bool match_escaped = (CountBackslashesBefore(*line, col) & 1) != 0;

    int do_quotes = -1;
    int start_in_quotes = -1; // -1 = MAYBE
    bool inquote = false;
    int depth = 0;
    const long last_row = static_cast<long>(buffer.GetLineCount()) - 1;
    while (true) {
        // 前进/后退一个位置（行尾的 NUL 也算一个位置，用来重置引号状态）
        if (backwards) {
            if (col == 0) {
                if (row == 0) { break; }
                --row;
                line = &buffer.GetLineAt(static_cast<size_t>(row));
                col = static_cast<long>(line->size());
                do_quotes = -1;
            } else {
                --col;
            }
        } else {
            if (col >= static_cast<long>(line->size())) {
                if (row == last_row) { break; }
                ++row;
                line = &buffer.GetLineAt(static_cast<size_t>(row));
                col = 0;
                do_quotes = -1;
            } else {
                ++col;
            }
        }

        if (do_quotes == -1) {
            // 统计本行引号个数（跳过 \" 和 '"'），只有成对时才忽略引号内的括号
            int quotes = 0;
            int at_start = 0;
            const std::string& l = *line;
            size_t p = 0;
            for (; p < l.size(); ++p) {
                if (static_cast<long>(p) == col + (backwards ? 1 : 0)) { at_start = quotes & 1; }
                if (l[p] == '"' && (p == 0 || l[p - 1] != '\'' || p + 1 >= l.size() || l[p + 1] != '\'')) {
                    ++quotes;
                }
                if (l[p] == '\\' && p + 1 < l.size()) { ++p; }
            }
            do_quotes = (quotes & 1) == 0 ? 1 : 0;
            if (!do_quotes) {
                inquote = false;
                if (!l.empty() && l.back() == '\\') {
                    do_quotes = 1;
                    if (start_in_quotes == -1) { inquote = true; start_in_quotes = 1; }
                    else if (backwards) { inquote = true; }
                }
                if (row > 0) {
                    const auto& prev = buffer.GetLineAt(static_cast<size_t>(row - 1));
                    if (!prev.empty() && prev.back() == '\\') {
                        do_quotes = 1;
                        if (start_in_quotes == -1) {
                            inquote = at_start != 0;
                            if (inquote) { start_in_quotes = 1; }
                        } else if (!backwards) {
                            inquote = true;
                        }
                    }
                }
            }
        }
        if (start_in_quotes == -1) { start_in_quotes = 0; }

        const std::string& l = *line;
        const char c = col < static_cast<long>(l.size()) ? l[static_cast<size_t>(col)] : '\0';
        if (c == '\0') {
            if (col == 0 || l[static_cast<size_t>(col - 1)] != '\\') { inquote = false; start_in_quotes = 0; }
            continue;
        }
        if (c == '"') {
            if (do_quotes) {
                long k = col - 1;
                while (k >= 0 && l[static_cast<size_t>(k)] == '\\') { --k; }
                if (((col - 1 - k) & 1) == 0) { inquote = !inquote; start_in_quotes = 0; }
            }
            continue;
        }
        if (c == '\'') {
            // 跳过 'x' 与 '\x' 这样的字符常量
            if (backwards) {
                if (col > 1) {
                    if (l[static_cast<size_t>(col - 1)] == '\\' && l[static_cast<size_t>(col - 2)] == '\'') { col -= 2; continue; }
                    if (l[static_cast<size_t>(col - 2)] == '\'') { col -= 2; continue; }
                }
            } else if (col + 1 < static_cast<long>(l.size())) {
                if (l[static_cast<size_t>(col + 1)] == '\\' && col + 3 < static_cast<long>(l.size())
                    && l[static_cast<size_t>(col + 3)] == '\'') { col += 3; continue; }
                if (col + 2 < static_cast<long>(l.size()) && l[static_cast<size_t>(col + 2)] == '\'') { col += 2; continue; }
            }
        }
        if ((!inquote || start_in_quotes == 1) && (c == initc || c == findc)) {
            const bool escaped = (CountBackslashesBefore(l, col) & 1) != 0;
            if (escaped == match_escaped) {
                if (c == initc) {
                    ++depth;
                } else {
                    if (depth == 0) {
                        out = {static_cast<size_t>(row), static_cast<size_t>(col)};
                        return true;
                    }
                    --depth;
                }
            }
        }
    }
    return false;
}

Position LineTarget(const Buffer& buffer, size_t row) {
    row = std::min(row, buffer.GetLineCount() - 1);
    return {row, FirstNonBlankColumn(buffer.GetLineAt(row))};
}

} // namespace

std::optional<Position> FindMatch(const Buffer& buffer, Position from, const std::string& pattern,
                                  bool forward, size_t count, bool* wrapped) {
    if (pattern.empty()) { return std::nullopt; }
    // 收集所有匹配的起点。每行从左到右找、找到后从匹配末尾继续，所以匹配互不重叠：
    // 在 aaaa 中找 aa 得到第 0、2 列（Vim 默认 cpoptions 含 'c' 的行为）。
    std::vector<Position> matches;
    for (size_t row = 0; row < buffer.GetLineCount(); ++row) {
        const auto& line = buffer.GetLineAt(row);
        for (auto col = line.find(pattern); col != std::string::npos; col = line.find(pattern, col + pattern.size())) {
            matches.push_back({row, col});
        }
    }
    if (matches.empty()) { return std::nullopt; }
    const size_t total = matches.size();
    count = std::max<size_t>(count, 1);
    size_t index = 0;
    bool wrap = false;
    if (forward) {
        // 第一个严格在光标之后的匹配；没有则从文件开头环绕
        const auto it = std::upper_bound(matches.begin(), matches.end(), from);
        size_t first = static_cast<size_t>(it - matches.begin());
        if (first == total) { first = 0; wrap = true; }
        index = (first + (count - 1) % total) % total;
        if (first + (count - 1) >= total) { wrap = true; }
    } else {
        // 最后一个严格在光标之前的匹配；没有则从文件末尾环绕
        const auto it = std::lower_bound(matches.begin(), matches.end(), from);
        size_t first = 0;
        if (it == matches.begin()) { first = total - 1; wrap = true; }
        else { first = static_cast<size_t>(it - matches.begin()) - 1; }
        const size_t back = (count - 1) % total;
        index = (first + total - back) % total;
        if (count - 1 > first) { wrap = true; }
    }
    if (wrapped) { *wrapped = wrap; }
    return matches[index];
}

size_t FirstNonBlankColumn(const std::string& line) {
    size_t column = 0;
    while (column < line.size() && (line[column] == ' ' || line[column] == '\t') && column + 1 < line.size()) {
        ++column;
    }
    return column;
}

size_t ColumnForDesired(const std::string& line, size_t desired_column) {
    if (line.empty()) { return 0; }
    return std::min(RenderColumnToBufferColumn(line, desired_column), line.size() - 1);
}

MotionResult ComputeMotion(const Buffer& buffer, Position cursor, const MotionRequest& request) {
    const size_t count = std::max<size_t>(request.count, 1);
    const size_t last_row = buffer.GetLineCount() - 1;
    const auto& line = buffer.GetLineAt(cursor.row_);
    MotionResult result;
    result.target = cursor;

    switch (request.motion) {
    case Motion::Left:
        // 行首按 h：不移动、响铃；operator 得到空范围（dh 什么也不删）
        if (cursor.column_ == 0) { result.beep = true; return result; }
        result.target.column_ -= std::min(count, cursor.column_);
        return result;
    case Motion::Right:
        if (request.for_operator) {
            // operator 的终点是“插入位置” min(col+count, 行长)，所以 dl 在行尾仍删掉最后一个字符
            result.target.column_ = std::min(line.size(), cursor.column_ + std::min(count, line.size()));
            return result;
        }
        {
            const size_t last = line.empty() ? 0 : line.size() - 1;
            if (cursor.column_ >= last) { result.beep = true; return result; }
            result.target.column_ += std::min(count, last - cursor.column_);
        }
        return result;
    case Motion::Up:
    case Motion::Down: {
        result.type = RangeType::Linewise;
        const bool down = request.motion == Motion::Down;
        // 已经在边界行时 motion 失败（dj 在末行什么都不做）；count 过大则停在首/末行
        if ((down && cursor.row_ == last_row) || (!down && cursor.row_ == 0)) {
            result.failed = true;
            return result;
        }
        result.target.row_ = down ? cursor.row_ + std::min(count, last_row - cursor.row_)
                                  : cursor.row_ - std::min(count, cursor.row_);
        result.target.column_ = ColumnForDesired(buffer.GetLineAt(result.target.row_), request.desired_column);
        return result;
    }
    case Motion::NextLineStart:
    case Motion::PrevLineStart: {
        result.type = RangeType::Linewise;
        const bool down = request.motion == Motion::NextLineStart;
        if ((down && cursor.row_ == last_row) || (!down && cursor.row_ == 0)) {
            result.failed = true;
            return result;
        }
        const size_t row = down ? cursor.row_ + std::min(count, last_row - cursor.row_)
                                : cursor.row_ - std::min(count, cursor.row_);
        result.target = LineTarget(buffer, row);
        return result;
    }
    case Motion::LineStart:
        result.target.column_ = 0;
        return result;
    case Motion::FirstNonBlank:
        result.target.column_ = FirstNonBlankColumn(line);
        return result;
    case Motion::LineEnd: {
        result.type = RangeType::Inclusive;
        // [count]$ 先下移 count-1 行；已在末行还要求 count>1 则失败
        if (count > 1 && cursor.row_ == last_row) { result.failed = true; return result; }
        result.target.row_ = cursor.row_ + std::min(count - 1, last_row - cursor.row_);
        const auto& target = buffer.GetLineAt(result.target.row_);
        result.target.column_ = target.empty() ? 0 : target.size() - 1;
        return result;
    }
    case Motion::FirstLine:
    case Motion::LastLine: {
        result.type = RangeType::Linewise;
        size_t row = 0;
        if (request.has_count) { row = std::min(count, last_row + 1) - 1; }
        else if (request.motion == Motion::LastLine) { row = last_row; }
        result.target = LineTarget(buffer, row);
        return result;
    }
    case Motion::MatchPair: {
        if (request.has_count) {
            // N% 跳到第 ceil(N * 行数 / 100) 行；N 必须在 1..100
            if (count > 100) { result.failed = true; return result; }
            result.type = RangeType::Linewise;
            const size_t lines = last_row + 1;
            const size_t row = (count * lines + 99) / 100;
            result.target = LineTarget(buffer, row == 0 ? 0 : row - 1);
            return result;
        }
        result.type = RangeType::Inclusive;
        Position match;
        if (!FindMatchingBracket(buffer, cursor, match)) { result.failed = true; return result; }
        result.target = match;
        return result;
    }
    case Motion::SearchNext:
    case Motion::SearchPrevious: {
        if (request.search == nullptr || request.search->text.empty()) { result.failed = true; return result; }
        const bool forward = request.search->forward == (request.motion == Motion::SearchNext);
        const auto match = FindMatch(buffer, cursor, request.search->text, forward, count);
        if (!match) { result.failed = true; return result; }
        result.target = *match;
        return result; // 搜索是 exclusive motion；跳回原位时自然得到空范围
    }
    case Motion::MarkExact:
    case Motion::MarkLine: {
        const auto mark = buffer.GetMark(request.argument);
        if (!mark || mark->row_ >= buffer.GetLineCount()) { result.failed = true; return result; }
        if (request.motion == Motion::MarkLine) {
            result.type = RangeType::Linewise;
            result.target = LineTarget(buffer, mark->row_);
        } else {
            const auto& target = buffer.GetLineAt(mark->row_);
            // 标记的列可能因为行内删除而超出行尾：跳转时钳制到合法位置
            result.target = {mark->row_, target.empty() ? 0 : std::min(mark->column_, target.size() - 1)};
        }
        return result;
    }
    case Motion::FindForward:
    case Motion::FindBackward:
    case Motion::TillForward:
    case Motion::TillBackward: {
        // 在当前行内找第 count 个字符；找不到则 motion 失败。f/t 是 inclusive，F/T 是 exclusive
        const auto& line = buffer.GetLineAt(cursor.row_);
        const bool forward = request.motion == Motion::FindForward || request.motion == Motion::TillForward;
        const bool till = request.motion == Motion::TillForward || request.motion == Motion::TillBackward;
        long col = static_cast<long>(cursor.column_);
        for (size_t i = 0; i < count; ++i) {
            do {
                col += forward ? 1 : -1;
                if (col < 0 || col >= static_cast<long>(line.size())) { result.failed = true; return result; }
            } while (line[static_cast<size_t>(col)] != request.argument);
        }
        if (till) { col += forward ? -1 : 1; }
        result.target = {cursor.row_, static_cast<size_t>(col)};
        result.type = forward ? RangeType::Inclusive : RangeType::Exclusive;
        return result;
    }
    case Motion::TextObjectInner:
    case Motion::TextObjectAround:
        // 文本对象不是普通 motion：由 SelectTextObject 单独处理，这里不应该到达
        result.failed = true;
        return result;
    default:
        return WordMotion(buffer, cursor, request);
    }
}


// ======================================================================
// 文本对象（README“文本对象”）：照搬 Vim textobject.c 的
// current_word / current_sent / current_par / current_block / current_quote。
// 它们和 Vim 一样直接移动“光标”（这里是 Walker），最后给出选区的两端。
// ======================================================================
namespace {

char CharAt(const Buffer& buffer, Position pos) {
    const auto& line = buffer.GetLineAt(pos.row_);
    return pos.column_ < line.size() ? line[pos.column_] : '\0';
}

bool IsWhite(char c) { return c == ' ' || c == '\t'; }

// Vim incl()/decl()：与 Inc/Dec 相同，但不停在行尾 NUL 上
int Incl(Walker& w) {
    int r = w.Inc();
    if (r >= 1 && w.pos_.column_ != 0) { r = w.Inc(); }
    return r;
}
int Decl(Walker& w) {
    int r = w.Dec();
    if (r == 1 && w.pos_.column_ != 0) { r = w.Dec(); }
    return r;
}
bool OneLeft(Walker& w) {
    if (w.pos_.column_ == 0) { return false; }
    --w.pos_.column_;
    return true;
}

// Vim back_in_line()：退到当前同类字符段的开头（不跨行）
void BackInLine(Walker& w) {
    const int start_class = w.Class();
    while (w.pos_.column_ != 0) {
        w.Dec();
        if (w.Class() != start_class) {
            w.Inc();
            break;
        }
    }
}

// 只含空白（或为空）的行
bool LineWhite(const Buffer& buffer, size_t row) {
    return buffer.GetLineAt(row).find_first_not_of(" \t") == std::string::npos;
}

// Vim inmacro()：nroff 宏名匹配（两字符一组，空格可匹配行尾）
bool InMacro(const char* option, const std::string& line, size_t offset) {
    const char s0 = offset < line.size() ? line[offset] : '\0';
    const char s1 = offset + 1 < line.size() ? line[offset + 1] : '\0';
    for (const char* macro = option; macro[0] != '\0'; ++macro) {
        if ((macro[0] == s0 || (macro[0] == ' ' && (s0 == '\0' || s0 == ' ')))
            && (macro[1] == s1 || ((macro[1] == '\0' || macro[1] == ' ') && (s0 == '\0' || s1 == '\0' || s1 == ' ')))) {
            return true;
        }
        ++macro;
        if (macro[0] == '\0') { break; }
    }
    return false;
}

// Vim startPS(lnum, NUL, FALSE)：空行、换页符或 nroff 段落/章节宏开头的行是段落边界
bool StartParagraph(const Buffer& buffer, size_t row) {
    const auto& line = buffer.GetLineAt(row);
    if (line.empty() || line[0] == '\f') { return true; }
    return line[0] == '.' && (InMacro("SHNHH HUnhsh", line, 1) || InMacro("IPLPPPQPP TPHPLIPpLpItpplpipbp", line, 1));
}

// ---------------- word / WORD ----------------
bool CurrentWord(const Buffer& buffer, Position cursor, Position* visual, size_t count, bool include, bool bigword,
                 Position& start_out, Position& end_out, bool& inclusive_out) {
    Walker w(buffer, cursor, bigword);
    Position start_pos{};
    bool inclusive = true;
    bool include_white = false;

    if (visual == nullptr || cursor == *visual) {
        // 选中光标下的单词和/或空白
        BackInLine(w);
        start_pos = w.pos_;
        if ((w.Class() == 0) == include) {
            if (!EndWord(w, 1, true, true)) { return false; }
        } else {
            ForwardWord(w, 1, true);
            if (w.pos_.column_ == 0) { Decl(w); } else { OneLeft(w); }
            if (include) { include_white = true; }
        }
        if (visual != nullptr) { *visual = start_pos; } else { start_out = start_pos; }
        --count;
    }
    // count 仍大于 0：继续扩展更多对象
    while (count > 0) {
        inclusive = true;
        if (visual != nullptr && w.pos_ < *visual) {
            if (Decl(w) == -1) { return false; }
            if (include != (w.Class() != 0)) {
                if (!BackWord(w, 1, true)) { return false; }
            } else {
                if (!BackEndWord(w, 1, true)) { return false; }
                Incl(w);
            }
        } else {
            if (Incl(w) == -1) { return false; }
            if (include != (w.Class() == 0)) {
                if (!ForwardWord(w, 1, true) && count > 1) { return false; }
                if (!OneLeft(w)) { inclusive = false; } // 停在新行行首：不包含该行的第一个字符
            } else {
                if (!EndWord(w, 1, true, true)) { return false; }
            }
        }
        --count;
    }
    if (include_white && (w.Class() != 0 || (w.pos_.column_ == 0 && !inclusive))) {
        // 结尾没有空白可带时，改为带上前面的空白（但不带行首缩进），这样 daw 删最后一个单词更自然
        const Position end = w.pos_;
        w.pos_ = start_pos;
        if (OneLeft(w)) {
            BackInLine(w);
            if (w.Class() == 0 && w.pos_.column_ > 0) {
                if (visual != nullptr) { *visual = w.pos_; } else { start_out = w.pos_; }
            }
        }
        w.pos_ = end;
    }
    end_out = w.pos_;
    inclusive_out = inclusive;
    return true;
}

// ---------------- sentence ----------------
// Vim findsent()：dir 为 true 向前。在 w 上移动。
bool FindSentence(Walker& w, bool forward, size_t count) {
    const Buffer& buffer = *w.buffer_;
    Walker pos = w;
    auto step = [&](Walker& p) { return forward ? Incl(p) : Decl(p); };
    while (count-- > 0) {
        bool noskip = false;
        bool found = false;
        if (CharAt(buffer, pos.pos_) == '\0') {
            // 在空行上：跳到非空行
            do {
                if (step(pos) == -1) { break; }
            } while (CharAt(buffer, pos.pos_) == '\0');
            if (forward) { found = true; }
        } else if (forward && pos.pos_.column_ == 0 && StartParagraph(buffer, pos.pos_.row_)) {
            if (pos.pos_.row_ + 1 >= buffer.GetLineCount()) { return false; }
            ++pos.pos_.row_;
            found = true;
        } else if (!forward) {
            Decl(pos);
        }
        if (!found) {
            // 退回到前一个非空白、非标点字符
            bool found_dot = false;
            for (char c = CharAt(buffer, pos.pos_);
                 IsWhite(c) || (std::string(".!?)]\"'").find(c) != std::string::npos && c != '\0');
                 c = CharAt(buffer, pos.pos_)) {
                Walker t = pos;
                if (Decl(t) == -1 || (buffer.GetLineAt(t.pos_.row_).empty() && forward)) { break; }
                if (found_dot) { break; }
                if (c == '.' || c == '!' || c == '?') { found_dot = true; }
                const char tc = CharAt(buffer, t.pos_);
                if (std::string(")]\"'").find(c) != std::string::npos
                    && (tc == '\0' || std::string(".!?)]\"'").find(tc) == std::string::npos)) {
                    break;
                }
                Decl(pos);
            }
            const size_t start_row = pos.pos_.row_;
            while (true) { // 找句子结尾
                const char c = CharAt(buffer, pos.pos_);
                if (c == '\0' || (pos.pos_.column_ == 0 && StartParagraph(buffer, pos.pos_.row_))) {
                    if (!forward && pos.pos_.row_ != start_row) { ++pos.pos_.row_; pos.pos_.column_ = 0; }
                    break;
                }
                if (c == '.' || c == '!' || c == '?') {
                    Walker t = pos;
                    int r = 0;
                    char tc = '\0';
                    do {
                        r = t.Inc();
                        if (r == -1) { break; }
                        tc = CharAt(buffer, t.pos_);
                    } while (tc != '\0' && std::string(")]\"'").find(tc) != std::string::npos);
                    if (r == -1 || IsWhite(tc) || tc == '\0') {
                        pos = t;
                        if (CharAt(buffer, pos.pos_) == '\0') { pos.Inc(); } // 跳过行尾 NUL
                        break;
                    }
                }
                if (step(pos) == -1) {
                    if (count > 0) { return false; }
                    noskip = true;
                    break;
                }
            }
        }
        // 跳过空白
        while (!noskip && IsWhite(CharAt(buffer, pos.pos_))) {
            if (Incl(pos) == -1) { break; }
        }
    }
    w = pos;
    return true;
}

void FindFirstBlank(Walker& w) {
    while (Decl(w) != -1) {
        if (!IsWhite(CharAt(*w.buffer_, w.pos_))) {
            Incl(w);
            break;
        }
    }
}

void FindSentenceForward(Walker& w, size_t count, bool at_start_sentence) {
    while (count-- > 0) {
        FindSentence(w, true, 1);
        if (at_start_sentence) { FindFirstBlank(w); }
        if (count == 0 || at_start_sentence) { Decl(w); }
        at_start_sentence = !at_start_sentence;
    }
}

bool CurrentSentence(const Buffer& buffer, Position cursor, Position* visual, size_t count, bool include,
                     Position& start_out, Position& end_out, bool& inclusive_out) {
    Walker w(buffer, cursor, false);
    Walker start(buffer, cursor, false);
    Walker pos(buffer, cursor, false);
    FindSentence(w, true, 1); // 下一个句子的开头
    // 光标在空白上：看它是不是紧挨着下一个句子之前
    while (IsWhite(CharAt(buffer, pos.pos_))) { Incl(pos); }
    bool start_blank = false;
    if (pos.pos_ == w.pos_) {
        start_blank = true;
        FindFirstBlank(start); // 回到这段空白的开头
    } else {
        FindSentence(w, false, 1);
        start = w;
    }
    size_t ncount = include ? count * 2 : count;
    if (!include && start_blank) { --ncount; }
    if (ncount > 0) { FindSentenceForward(w, ncount, true); } else { Decl(w); }
    if (include) {
        // 包含了句子前的空白，就不再包含句子后的空白；没有后随空白时改为包含前导空白
        if (start_blank) {
            FindFirstBlank(w);
            if (IsWhite(CharAt(buffer, w.pos_))) { Decl(w); }
        } else if (!IsWhite(CharAt(buffer, w.pos_))) {
            FindFirstBlank(start);
        }
    }
    start_out = start.pos_;
    if (visual != nullptr) {
        *visual = start.pos_;
        end_out = w.pos_;
        inclusive_out = true;
        return true;
    }
    // operator：句子之后若有换行，把它也包含进来（exclusive 到下一行行首）
    inclusive_out = Incl(w) == -1;
    end_out = w.pos_;
    return true;
}

// ---------------- paragraph ----------------
// visual_linewise：当前是否为行可视模式；keep_mode 返回 true 表示只扩展了选区，不切换可视模式（Vim 如此）
bool CurrentParagraph(const Buffer& buffer, Position cursor, Position* visual, bool visual_linewise, size_t count,
                      bool include, Position& start_out, Position& end_out, bool& keep_mode) {
    const size_t last = buffer.GetLineCount() - 1;
    size_t start_row = cursor.row_;
    auto extend = [&](size_t& row) {
        // 可视选区已跨多行：按方向再扩展 count 个段落（或空白行块）
        const bool backward = row < visual->row_;
        bool ok = true;
        for (size_t i = count; i-- > 0;) {
            if (row == (backward ? 0 : last)) { ok = false; break; }
            int prev_white = -1;
            for (int t = 0; t < 2; ++t) {
                row = backward ? row - 1 : row + 1;
                const int white = LineWhite(buffer, row) ? 1 : 0;
                if (prev_white == white) { row = backward ? row + 1 : row - 1; break; }
                while (row != (backward ? 0 : last)) {
                    const size_t next = backward ? row - 1 : row + 1;
                    if ((white != 0) != LineWhite(buffer, next)
                        || (!white && StartParagraph(buffer, backward ? row : row + 1))) {
                        break;
                    }
                    row = next;
                }
                if (!include) { break; }
                if (row == (backward ? 0 : last)) { break; }
                prev_white = white;
            }
        }
        start_out = *visual;
        end_out = {row, 0};
        keep_mode = true;
        return ok;
    };
    if (visual != nullptr && start_row != visual->row_) { return extend(start_row); }

    // 先退到本段（或本空白行块）的第一行
    const bool white_in_front = LineWhite(buffer, start_row);
    while (start_row > 0) {
        if (white_in_front) {
            if (!LineWhite(buffer, start_row - 1)) { break; }
        } else if (LineWhite(buffer, start_row - 1) || StartParagraph(buffer, start_row)) {
            break;
        }
        --start_row;
    }
    // 越过开头的空白行
    size_t end_row = start_row;
    while (end_row <= last && LineWhite(buffer, end_row)) { ++end_row; }
    // end_row 现在是第一条非空白行；退一行（可能回到 start_row 之前一行，用 long 处理）
    long end = static_cast<long>(end_row) - 1;
    size_t i = count;
    if (!include && white_in_front) { --i; }
    while (i-- > 0) {
        if (end == static_cast<long>(last)) { return false; }
        bool do_white = false;
        if (!include) { do_white = LineWhite(buffer, static_cast<size_t>(end + 1)); }
        if (include || !do_white) {
            ++end;
            while (end < static_cast<long>(last) && !LineWhite(buffer, static_cast<size_t>(end + 1))
                   && !StartParagraph(buffer, static_cast<size_t>(end + 1))) {
                ++end;
            }
        }
        if (i == 0 && white_in_front && include) { break; }
        if (include || do_white) {
            while (end < static_cast<long>(last) && LineWhite(buffer, static_cast<size_t>(end + 1))) { ++end; }
        }
    }
    // 结尾没有空行时，改为包含前面的空行
    if (!white_in_front && !LineWhite(buffer, static_cast<size_t>(end)) && include) {
        while (start_row > 0 && LineWhite(buffer, start_row - 1)) { --start_row; }
    }
    if (visual != nullptr) {
        if (visual_linewise && start_row == cursor.row_) {
            size_t row = start_row;
            return extend(row); // Vipipip：行可视模式且光标在段首时，改用扩展逻辑，否则会原地不动
        }
        if (visual->row_ != start_row) { *visual = {start_row, 0}; }
        start_out = *visual;
    } else {
        start_out = {start_row, 0};
    }
    end_out = {static_cast<size_t>(end), 0};
    return true;
}

// ---------------- (), [], {}, <> ----------------
// Vim findmatchlimit()（cpoptions 含 '%' 时的简单版本：不特殊处理引号）：
// 从 from 的下一个位置开始，向 backwards 方向找未配对的 findc；遇到 initc 计数嵌套。
bool FindUnmatched(const Buffer& buffer, Position from, char initc, char findc, bool backwards, Position& out) {
    const auto& start_line = buffer.GetLineAt(from.row_);
    const bool match_escaped = (CountBackslashesBefore(start_line, static_cast<long>(from.column_)) & 1) != 0;
    long row = static_cast<long>(from.row_);
    long col = static_cast<long>(from.column_);
    const long last_row = static_cast<long>(buffer.GetLineCount()) - 1;
    int depth = 0;
    while (true) {
        const std::string* line = &buffer.GetLineAt(static_cast<size_t>(row));
        if (backwards) {
            if (col == 0) {
                if (row == 0) { return false; }
                --row;
                line = &buffer.GetLineAt(static_cast<size_t>(row));
                col = static_cast<long>(line->size());
            } else {
                --col;
            }
        } else {
            if (col >= static_cast<long>(line->size())) {
                if (row == last_row) { return false; }
                ++row;
                line = &buffer.GetLineAt(static_cast<size_t>(row));
                col = 0;
            } else {
                ++col;
            }
        }
        if (col >= static_cast<long>(line->size())) { continue; }
        const char c = (*line)[static_cast<size_t>(col)];
        if (c != initc && c != findc) { continue; }
        const bool escaped = (CountBackslashesBefore(*line, col) & 1) != 0;
        if (escaped != match_escaped) { continue; } // 转义的括号只和转义的配对
        if (c == initc) {
            ++depth;
        } else if (depth == 0) {
            out = {static_cast<size_t>(row), static_cast<size_t>(col)};
            return true;
        } else {
            --depth;
        }
    }
}

// Vim inindent(extra)：光标（加 extra）是否还在行首缩进之内
bool InIndentAt(const Buffer& buffer, Position pos, size_t extra) {
    const auto& line = buffer.GetLineAt(pos.row_);
    size_t indent = 0;
    while (indent < line.size() && IsWhite(line[indent])) { ++indent; }
    return indent >= pos.column_ + extra;
}

bool CurrentBlock(const Buffer& buffer, Position cursor, Position* visual, size_t count, bool include,
                  char what, char other, Position& start_out, Position& end_out, bool& inclusive_out) {
    Walker cur(buffer, cursor, false);
    Position old_start = cursor;
    Position old_end = cursor;
    if (visual == nullptr || *visual == cursor) {
        if (what == '{') { // 忽略缩进
            while (InIndentAt(buffer, cur.pos_, 1)) {
                if (cur.Inc() != 0) { break; }
            }
        }
        if (CharAt(buffer, cur.pos_) == what) { ++cur.pos_.column_; } // 在左括号上：从它后面开始找
    } else if (*visual < cursor) {
        old_start = *visual;
        cur.pos_ = *visual;
    } else {
        old_end = *visual;
    }
    // 反向找第 count 个未闭合的左括号；光标不在任何块内时改为向前找下一个左括号
    Position start_pos{};
    Position found{};
    bool have = false;
    if (FindUnmatched(buffer, cur.pos_, other, what, true, found)) {
        while (count-- > 0) {
            if (!FindUnmatched(buffer, cur.pos_, other, what, true, found)) { have = false; break; }
            cur.pos_ = found;
            start_pos = found;
            have = true;
        }
    } else {
        while (count-- > 0) {
            if (!FindUnmatched(buffer, cur.pos_, other, what, false, found)) { have = false; break; }
            cur.pos_ = found;
            start_pos = found;
            have = true;
        }
    }
    Position end_pos{};
    if (!have || !FindUnmatched(buffer, cur.pos_, what, other, false, end_pos)) { return false; }
    cur.pos_ = end_pos;

    // i( 不包含括号本身；右括号前只有缩进时，连缩进一起排除
    bool sol = false;
    Walker start(buffer, start_pos, false);
    while (!include) {
        Incl(start);
        sol = cur.pos_.column_ == 0;
        Decl(cur);
        while (InIndentAt(buffer, cur.pos_, 1)) {
            sol = true;
            if (Decl(cur) != 0) { break; }
        }
        // 可视模式：结果不比原选区大时，扩展到外一层再排除
        if (visual != nullptr && !(start.pos_ < old_start) && !(old_end < cur.pos_) && !(start.pos_ == cur.pos_)) {
            cur.pos_ = old_start;
            Decl(cur);
            if (!FindUnmatched(buffer, cur.pos_, other, what, true, found)) { return false; }
            start.pos_ = found;
            cur.pos_ = found;
            if (!FindUnmatched(buffer, cur.pos_, what, other, false, end_pos)) { return false; }
            cur.pos_ = end_pos;
        } else {
            break;
        }
    }
    if (visual != nullptr) {
        if (sol && CharAt(buffer, cur.pos_) != '\0') { cur.Inc(); } // 包含换行
        *visual = start.pos_;
        start_out = start.pos_;
        end_out = cur.pos_;
        inclusive_out = true;
        return true;
    }
    start_out = start.pos_;
    inclusive_out = false;
    if (sol) {
        Incl(cur);
    } else if (start.pos_ <= cur.pos_) {
        inclusive_out = true; // 包含光标下的字符
    } else {
        cur.pos_ = start.pos_; // 空块（如 ()）：不操作任何文本
    }
    end_out = cur.pos_;
    return true;
}

// ---------------- 引号 ----------------
// Vim find_next_quote / find_prev_quote；escape 为 true 时反斜杠转义下一个字符（'quoteescape'）
long FindNextQuote(const std::string& line, long col, char quote, bool escape) {
    while (true) {
        if (col >= static_cast<long>(line.size())) { return -1; }
        const char c = line[static_cast<size_t>(col)];
        if (escape && c == '\\') {
            ++col;
            if (col >= static_cast<long>(line.size())) { return -1; }
        } else if (c == quote) {
            return col;
        }
        ++col;
    }
}

long FindPrevQuote(const std::string& line, long col, char quote, bool escape) {
    while (col > 0) {
        --col;
        long n = 0;
        if (escape) {
            while (col - n > 0 && line[static_cast<size_t>(col - n - 1)] == '\\') { ++n; }
        }
        if (n & 1) {
            col -= n; // 奇数个转义符：跳过
        } else if (line[static_cast<size_t>(col)] == quote) {
            break;
        }
    }
    return col;
}

bool CurrentQuote(const Buffer& buffer, Position cursor, Position* visual, size_t count, bool include, char quote,
                  Position& start_out, Position& end_out, bool& inclusive_out) {
    const auto& line = buffer.GetLineAt(cursor.row_);
    auto at = [&](long i) { return i >= 0 && i < static_cast<long>(line.size()) ? line[static_cast<size_t>(i)] : '\0'; };
    long col_start = static_cast<long>(cursor.column_);
    long col_end = 0;
    bool vis_empty = true;
    bool vis_before_cursor = false;
    bool inside_quotes = false;
    bool selected_quote = false;
    if (visual != nullptr) {
        if (visual->row_ != cursor.row_) { return false; } // 只在一行内有效
        vis_before_cursor = *visual < cursor;
        vis_empty = *visual == cursor;
        if (!vis_empty) {
            long i = 0;
            const long vc = static_cast<long>(visual->column_);
            const long cc = static_cast<long>(cursor.column_);
            if (vis_before_cursor) {
                inside_quotes = vc > 0 && at(vc - 1) == quote && at(cc) != '\0' && at(cc + 1) == quote;
                i = vc;
                col_end = cc;
            } else {
                inside_quotes = cc > 0 && at(cc - 1) == quote && at(vc) != '\0' && at(vc + 1) == quote;
                i = cc;
                col_end = vc;
            }
            while (i <= col_end) {
                if (at(i) == '\0') { break; }
                if (at(i++) == quote) { selected_quote = true; break; }
            }
        }
    }
    if (!vis_empty && at(col_start) == quote) {
        // 已经选中了内容且停在引号上：找下一个引号字符串
        if (vis_before_cursor) {
            col_start = FindNextQuote(line, col_start + 1, quote, false);
            if (col_start < 0) { return false; }
            col_end = FindNextQuote(line, col_start + 1, quote, true);
            if (col_end < 0) {
                col_end = col_start;
                col_start = static_cast<long>(cursor.column_);
            }
        } else {
            col_end = FindPrevQuote(line, col_start, quote, false);
            if (at(col_end) != quote) { return false; }
            col_start = FindPrevQuote(line, col_end, quote, true);
            if (at(col_start) != quote) {
                col_start = col_end;
                col_end = static_cast<long>(cursor.column_);
            }
        }
    } else if (at(col_start) == quote || !vis_empty) {
        long first_col = col_start;
        if (!vis_empty) {
            first_col = vis_before_cursor ? FindNextQuote(line, col_start, quote, false)
                                          : FindPrevQuote(line, col_start, quote, false);
        }
        // 光标在引号上，不知道是开引号还是闭引号：从行首开始成对地找
        col_start = 0;
        while (true) {
            col_start = FindNextQuote(line, col_start, quote, false);
            if (col_start < 0 || col_start > first_col) { return false; }
            col_end = FindNextQuote(line, col_start + 1, quote, true);
            if (col_end < 0) { return false; }
            if (col_start <= first_col && first_col <= col_end) { break; }
            col_start = col_end + 1;
        }
    } else {
        // 向后找开引号；光标前没有就向前找
        col_start = FindPrevQuote(line, col_start, quote, true);
        if (at(col_start) != quote) {
            col_start = FindNextQuote(line, col_start, quote, false);
            if (col_start < 0) { return false; }
        }
        col_end = FindNextQuote(line, col_start + 1, quote, true);
        if (col_end < 0) { return false; }
    }
    // a" 包含闭引号后的空白；没有时包含开引号前的空白
    if (include) {
        if (IsWhite(at(col_end + 1))) {
            while (IsWhite(at(col_end + 1))) { ++col_end; }
        } else {
            while (col_start > 0 && IsWhite(at(col_start - 1))) { --col_start; }
        }
    }
    // 起点：i" 不含开引号（vi" 之后再 i" 才包含）
    if (!include && count < 2 && (vis_empty || !inside_quotes)) { ++col_start; }
    const Position start{cursor.row_, static_cast<size_t>(col_start)};
    if (visual != nullptr) {
        if (vis_empty || (vis_before_cursor && !selected_quote
                          && (inside_quotes || (at(static_cast<long>(visual->column_)) != quote
                                                && (visual->column_ == 0 || at(static_cast<long>(visual->column_) - 1) != quote))))) {
            *visual = start;
        }
    }
    start_out = start;
    // 终点
    Walker end(buffer, {cursor.row_, static_cast<size_t>(col_end)}, false);
    bool inclusive = false;
    if ((include || count > 1 || (!vis_empty && inside_quotes)) && end.Inc() == 2) { inclusive = true; }
    if (visual != nullptr) {
        if (vis_empty || vis_before_cursor) { end.Dec(); }
        start_out = *visual;
        end_out = end.pos_;
        inclusive_out = true;
        return true;
    }
    end_out = end.pos_;
    inclusive_out = inclusive;
    return true;
}

} // namespace

TextObjectResult SelectTextObject(const Buffer& buffer, Position cursor, const Position* visual_anchor,
                                  bool visual_linewise, char object, bool include, size_t count) {
    TextObjectResult result;
    Position visual{};
    Position* visual_ptr = nullptr;
    if (visual_anchor != nullptr) {
        visual = *visual_anchor;
        visual_ptr = &visual;
    }
    count = std::max<size_t>(count, 1);
    Position start{};
    Position end{};
    bool inclusive = true;
    bool ok = false;
    switch (object) {
    case 'w':
    case 'W':
        ok = CurrentWord(buffer, cursor, visual_ptr, count, include, object == 'W', start, end, inclusive);
        break;
    case 's':
        ok = CurrentSentence(buffer, cursor, visual_ptr, count, include, start, end, inclusive);
        break;
    case 'p':
        ok = CurrentParagraph(buffer, cursor, visual_ptr, visual_linewise, count, include, start, end,
                              result.keep_mode);
        result.linewise = true;
        break;
    case '(': case ')': case 'b':
        ok = CurrentBlock(buffer, cursor, visual_ptr, count, include, '(', ')', start, end, inclusive);
        break;
    case '[': case ']':
        ok = CurrentBlock(buffer, cursor, visual_ptr, count, include, '[', ']', start, end, inclusive);
        break;
    case '{': case '}': case 'B':
        ok = CurrentBlock(buffer, cursor, visual_ptr, count, include, '{', '}', start, end, inclusive);
        break;
    case '<': case '>':
        ok = CurrentBlock(buffer, cursor, visual_ptr, count, include, '<', '>', start, end, inclusive);
        break;
    case '"': case '\'': case '`':
        ok = CurrentQuote(buffer, cursor, visual_ptr, count, include, object, start, end, inclusive);
        break;
    default:
        return result;
    }
    if (!ok) { return result; }
    result.ok = true;
    result.start = visual_ptr != nullptr ? visual : start;
    result.end = end;
    if (result.linewise) {
        result.type = RangeType::Linewise;
    } else {
        result.type = inclusive ? RangeType::Inclusive : RangeType::Exclusive;
    }
    return result;
}

} // namespace sjtu
