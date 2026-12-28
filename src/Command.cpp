#include "Command.hpp"

#include <string>

namespace sjtu {

namespace {

bool IsLowerLetter(const KeyEvent& key) {
    return key.code_ == KeyCode::Character && key.value_ >= 'a' && key.value_ <= 'z';
}

Operator OperatorFor(char key) {
    switch (key) {
    case 'd': return Operator::Delete;
    case 'c': return Operator::Change;
    case 'y': return Operator::Yank;
    case '<': return Operator::ShiftLeft;
    case '>': return Operator::ShiftRight;
    default: return Operator::None;
    }
}

} // namespace

EditorAction NormalModeParser::Feed(KeyEvent key) {
    consumed_count_ = false;
    if (key.code_ == KeyCode::Escape) {
        Reset();
        return {};
    }
    if (awaiting_register_) {
        // "{a-z}：只接受小写字母，其它键取消整条命令
        awaiting_register_ = false;
        if (!IsLowerLetter(key)) { Reset(); return {}; }
        register_ = key.value_;
        return {};
    }
    if (prefix_ == 'r') {
        // r{char}：可打印字符或 Tab；<CR>、Esc 与其它控制键都取消命令（课程规则）
        prefix_ = 0;
        const bool ok = key.code_ == KeyCode::Character
            && ((key.value_ >= 0x20 && key.value_ <= 0x7e) || key.value_ == '\t');
        if (!ok) { Reset(); return {}; }
        return GenerateCommand(ActionKind::Replace, key.value_);
    }
    if (prefix_ == 'm') {
        prefix_ = 0;
        if (!IsLowerLetter(key)) { Reset(); return {}; }
        return GenerateCommand(ActionKind::SetMark, key.value_);
    }
    if (prefix_ == 'z') {
        prefix_ = 0;
        if (!key.IsCharacter('t') && !key.IsCharacter('z') && !key.IsCharacter('b')) { Reset(); return {}; }
        return GenerateCommand(ActionKind::ScrollCursor, key.value_);
    }
    if (prefix_ == 'q') {
        prefix_ = 0;
        if (!IsLowerLetter(key)) { Reset(); return {}; }
        return GenerateCommand(ActionKind::RecordStart, key.value_);
    }
    if (prefix_ == '@') {
        prefix_ = 0;
        if (!IsLowerLetter(key) && !key.IsCharacter('@')) { Reset(); return {}; }
        return GenerateCommand(ActionKind::ExecuteRegister, key.value_);
    }
    if (prefix_ == 'g' || prefix_ == '`' || prefix_ == '\'' || prefix_ == 'i' || prefix_ == 'a' || prefix_ == 'f'
        || prefix_ == 'F' || prefix_ == 't' || prefix_ == 'T') {
        // 这些前缀只能组成 motion，交给 FeedMotionKey 完成
        auto action = FeedMotionKey(key);
        if (action.kind_ == ActionKind::None) { Reset(); }
        return action;
    }

    if (key.code_ == KeyCode::Character) {
        const auto value = key.value_;
        // 数字：开头的 0 是行首命令；已开始输入 count 后 0 属于 count
        if (value >= '0' && value <= '9' && (value != '0' || count_ != 0)) {
            count_ = AppendDigit(count_, static_cast<std::size_t>(value - '0'));
            consumed_count_ = true;
            return {};
        }
        if (operator_ == Operator::None) {
            // 视口命令：普通模式与可视模式都可用；operator 之后不是 motion，走下面的取消逻辑
            switch (value) {
            case 'z': prefix_ = 'z'; return {};
            case ControlKey('e'): return GenerateCommand(ActionKind::ScrollLineDown);
            case ControlKey('y'): return GenerateCommand(ActionKind::ScrollLineUp);
            case ControlKey('d'): return GenerateCommand(ActionKind::HalfPageDown);
            case ControlKey('u'): return GenerateCommand(ActionKind::HalfPageUp);
            default: break;
            }
        }
        if (visual_) {
            // 可视模式：operator 立即生成动作（count 作为 < > 的缩进级数）
            Operator op = OperatorFor(value);
            if (value == 'x') { op = Operator::Delete; }
            if (value == '~') { op = Operator::ToggleCase; }
            if (op != Operator::None) {
                auto action = GenerateCommand(ActionKind::VisualOperator);
                action.operator_ = op;
                return action;
            }
            if (value == 'v') { return GenerateCommand(ActionKind::VisualChar); }
            if (value == 'V') { return GenerateCommand(ActionKind::VisualLine); }
            if (value == 'o') { return GenerateCommand(ActionKind::VisualSwap); }
            if (value == '"') { awaiting_register_ = true; return {}; }
            auto action = FeedMotionKey(key);
            if (action.kind_ == ActionKind::None && prefix_ == 0) { Reset(); }
            return action;
        }
        if (operator_ != Operator::None) {
            // Pending 状态：同一个 operator 再按一次 = doubled（整行）；否则必须是 motion 或搜索
            if (value == operator_key_) { return GenerateCommand(ActionKind::Operator); }
            if (value == '/' || value == '?') { return GenerateCommand(ActionKind::OperatorSearch, value); }
            auto action = FeedMotionKey(key);
            if (action.kind_ == ActionKind::None && prefix_ == 0) { Reset(); } // 不支持的键：取消并丢弃
            return action;
        }
        if (value == '"') {
            awaiting_register_ = true;
            return {};
        }
        const auto op = OperatorFor(value);
        if (op != Operator::None) {
            operator_ = op;
            operator_key_ = value;
            operator_count_ = count_;
            count_ = 0;
            return {};
        }
        switch (value) {
        case 'm':
        case 'r':
        case '@': prefix_ = value; return {};
        case 'q':
            if (recording_) { return GenerateCommand(ActionKind::RecordStop); }
            prefix_ = value;
            return {};
        case 'Q': return GenerateCommand(ActionKind::ReplayRecorded);
        case '/': return GenerateCommand(ActionKind::SearchForward);
        case '?': return GenerateCommand(ActionKind::SearchBackward);
        case 'i': return GenerateCommand(ActionKind::InsertBefore);
        case 'a': return GenerateCommand(ActionKind::InsertAfter);
        case 'I': return GenerateCommand(ActionKind::InsertAtStart);
        case 'A': return GenerateCommand(ActionKind::InsertAtEnd);
        case 'o': return GenerateCommand(ActionKind::OpenBelow);
        case 'O': return GenerateCommand(ActionKind::OpenAbove);
        case 'x': return GenerateCommand(ActionKind::DeleteForward);
        case 'X': return GenerateCommand(ActionKind::DeleteBackward);
        case 'D': return GenerateCommand(ActionKind::DeleteToEnd);
        case 'C': return GenerateCommand(ActionKind::ChangeToEnd);
        case 'Y': return GenerateCommand(ActionKind::YankLines);
        case 'p': return GenerateCommand(ActionKind::PutAfter);
        case 'P': return GenerateCommand(ActionKind::PutBefore);
        case '~': return GenerateCommand(ActionKind::ToggleCase);
        case 'J': return GenerateCommand(ActionKind::Join);
        case 'v': return GenerateCommand(ActionKind::VisualChar);
        case 'V': return GenerateCommand(ActionKind::VisualLine);
        case ':': return GenerateCommand(ActionKind::EnterCommandLine);
        case 'u': return GenerateCommand(ActionKind::Undo);
        case 'U': return GenerateCommand(ActionKind::LineUndo);
        case '.': return GenerateCommand(ActionKind::Repeat);
        case ControlKey('r'): return GenerateCommand(ActionKind::Redo);
        default: break;
        }
    }
    if (visual_ && key.code_ == KeyCode::Delete) { // 可视模式中 <Del> 等同于 d
        auto action = GenerateCommand(ActionKind::VisualOperator);
        action.operator_ = Operator::Delete;
        return action;
    }
    if (operator_ == Operator::None && key.code_ == KeyCode::Delete) {
        return GenerateCommand(ActionKind::DeleteForward);
    }
    // 剩下的只可能是 motion（含方向键）；operator 之后同样适用
    auto action = FeedMotionKey(key);
    if (action.kind_ == ActionKind::None && prefix_ == 0) {
        Reset(); // 非法按键也必须丢弃计数和 pending operator，且不把它当成新命令执行。
    }
    return action;
}

EditorAction NormalModeParser::FeedMotionKey(KeyEvent key) {
    if (prefix_ == 'g') {
        prefix_ = 0;
        if (key.IsCharacter('g')) { return GenerateMotion(Motion::FirstLine); }
        if (key.IsCharacter('e')) { return GenerateMotion(Motion::WordEndBackward); }
        if (key.IsCharacter('E')) { return GenerateMotion(Motion::BigWordEndBackward); }
        return {}; // 不支持的 g 前缀组合整体取消，不把后一个键误当成独立命令。
    }
    if (prefix_ == '`' || prefix_ == '\'') {
        const char prefix = prefix_;
        prefix_ = 0;
        if (!IsLowerLetter(key)) { return {}; }
        return GenerateMotion(prefix == '`' ? Motion::MarkExact : Motion::MarkLine, key.value_);
    }
    if (prefix_ == 'f' || prefix_ == 'F' || prefix_ == 't' || prefix_ == 'T') {
        // f/F/t/T{char}：目标字符可以是任意可打印字符或 Tab
        const char prefix = prefix_;
        prefix_ = 0;
        if (key.code_ != KeyCode::Character || !((key.value_ >= 0x20 && key.value_ <= 0x7e) || key.value_ == '\t')) {
            return {};
        }
        const Motion motion = prefix == 'f' ? Motion::FindForward : prefix == 'F' ? Motion::FindBackward
                            : prefix == 't' ? Motion::TillForward : Motion::TillBackward;
        return GenerateMotion(motion, key.value_);
    }
    if (prefix_ == 'i' || prefix_ == 'a') {
        // 文本对象：i/a 后面跟对象字符
        const char prefix = prefix_;
        prefix_ = 0;
        static const std::string kObjects = "wWsp()b[]{}B<>\"'`";
        if (key.code_ != KeyCode::Character || kObjects.find(key.value_) == std::string::npos) { return {}; }
        return GenerateMotion(prefix == 'i' ? Motion::TextObjectInner : Motion::TextObjectAround, key.value_);
    }
    if (key.code_ == KeyCode::Character) {
        switch (key.value_) {
        case 'h': return GenerateMotion(Motion::Left);
        case 'j': return GenerateMotion(Motion::Down);
        case 'k': return GenerateMotion(Motion::Up);
        case 'l':
        case ' ': return GenerateMotion(Motion::Right);
        case '0': return GenerateMotion(Motion::LineStart);
        case '^': return GenerateMotion(Motion::FirstNonBlank);
        case '$': return GenerateMotion(Motion::LineEnd);
        case 'G': return GenerateMotion(Motion::LastLine);
        case 'w': return GenerateMotion(Motion::WordForward);
        case 'b': return GenerateMotion(Motion::WordBackward);
        case 'e': return GenerateMotion(Motion::WordEnd);
        case 'W': return GenerateMotion(Motion::BigWordForward);
        case 'B': return GenerateMotion(Motion::BigWordBackward);
        case 'E': return GenerateMotion(Motion::BigWordEnd);
        case '%': return GenerateMotion(Motion::MatchPair);
        case 'n': return GenerateMotion(Motion::SearchNext);
        case '+':
        case ControlKey('m'): return GenerateMotion(Motion::NextLineStart);
        case '-': return GenerateMotion(Motion::PrevLineStart);
        case ControlKey('j'): // <NL>：和 j 相同（宏里整行寄存器的换行就是它）
        case ControlKey('n'): return GenerateMotion(Motion::Down);
        case ControlKey('p'): return GenerateMotion(Motion::Up);
        case 'N': return GenerateMotion(Motion::SearchPrevious);
        case 'g':
        case '`':
        case '\'':
        case 'f':
        case 'F':
        case 't':
        case 'T': prefix_ = key.value_; return {};
        case 'i':
        case 'a':
            // 普通模式中的 i/a 是插入命令，已在 Feed 中处理；能走到这里说明在 operator 之后或可视模式中
            if (visual_ || operator_ != Operator::None) { prefix_ = key.value_; }
            return {};
        default: return {};
        }
    }
    // 复用框架已经解析好的特殊键；普通模式中方向键等价于 hjkl，<BS> 等价于 h。
    switch (key.code_) {
    case KeyCode::Backspace:
    case KeyCode::ArrowLeft: return GenerateMotion(Motion::Left);
    case KeyCode::ArrowRight: return GenerateMotion(Motion::Right);
    case KeyCode::ArrowUp: return GenerateMotion(Motion::Up);
    case KeyCode::ArrowDown: return GenerateMotion(Motion::Down);
    case KeyCode::Home: return GenerateMotion(Motion::LineStart);
    case KeyCode::Enter: return GenerateMotion(Motion::NextLineStart); // 普通模式的 <CR> 等同于 +
    case KeyCode::End: return GenerateMotion(Motion::LineEnd);
    default: return {};
    }
}

void NormalModeParser::Reset() noexcept {
    count_ = 0;
    operator_count_ = 0;
    prefix_ = 0;
    operator_ = Operator::None;
    operator_key_ = 0;
    register_ = 0;
    awaiting_register_ = false;
}

std::size_t NormalModeParser::TotalCount() const noexcept {
    // [count1] operator [count2] motion：两侧相乘，缺省为 1（相乘同样在 COUNT_MAX 饱和）
    const std::size_t left = operator_count_ == 0 ? 1 : operator_count_;
    const std::size_t right = count_ == 0 ? 1 : count_;
    return MultiplyCount(left, right);
}

EditorAction NormalModeParser::GenerateMotion(Motion motion, char argument) {
    // operator 之后的 motion 产生 Operator 动作；否则是普通移动
    auto action = GenerateCommand(operator_ != Operator::None ? ActionKind::Operator : ActionKind::Move, argument);
    action.motion_ = motion;
    return action;
}

EditorAction NormalModeParser::GenerateCommand(ActionKind kind, char argument) {
    EditorAction action;
    action.kind_ = kind;
    action.count_ = TotalCount();
    action.has_count_ = HasCount();
    action.argument_ = argument;
    action.operator_ = operator_;
    action.register_ = register_;
    Reset(); // 完整动作带走本次状态，下一条指令必须从干净状态开始。
    return action;
}

} // namespace sjtu
