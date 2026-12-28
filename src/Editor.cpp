#include "Editor.hpp"
#include "Motion.hpp"

#include <algorithm>
#include <cctype>
#include <exception>
#include <stdexcept>
#include <utility>

// Editor 是状态协调层：Buffer 管文本，Window 管位置，Parser 管语法，Renderer 管画面。
// 让每次按键处理后重新满足光标约束，比在每个模块中互相修改状态更容易维护。
namespace sjtu {

namespace {
//匿名namespace,提供了只给当前文件使用的辅助函数

std::string Trim(std::string value) {
    // 不按空格切成多个 token，因为文件名中间可能包含空格。
    const auto begin = value.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return {};
    }
    return value.substr(begin, value.find_last_not_of(" \t\r\n") - begin + 1);
}

//判断是否为ASCII可打印字符,Tab由插入模式另外处理
bool IsPrintable(char value) {
    const auto byte = static_cast<unsigned char>(value);
    return byte >= 0x20 && byte <= 0x7e;
}

} // namespace

//用path初始化文件缓冲区,Terminal构造时会准备好终端输入环境
Editor::Editor(const std::filesystem::path& path) : buffer_(path), terminal_() {
    // Vim 打开文件时光标在第 1 行的第一个非空白字符上（'startofline'）
    window_.SetCursor(buffer_, {0, FirstNonBlankColumn(buffer_.GetLineAt(0))}, false);
    history_.Reset(buffer_);
    committed_version_ = buffer_.GetVersion();
}

void Editor::Run() {
    //每轮先刷新画面,再读取并处理一个按键;退出循环后清屏
    while (running_) {
        RefreshScreen();
        HandleTypedKey(terminal_.ReadKey());
    }
    terminal_.ClearScreen();
}

//返回编辑器是否还需要继续运行
bool Editor::IsRunning() const noexcept { return running_; }

void Editor::RefreshScreen() {
    const auto size = terminal_.GetScreenSize();
    const std::size_t height = size.rows_ > 1 ? size.rows_ - 1 : 1;
    window_.Resize(size, Renderer::GutterWidth(number_, relative_number_, buffer_.GetLineCount(), height));
    window_.EnsureCursorVisible(buffer_);
    SyncCursorContext();
    const RenderState state{mode_, command_, message_, prompt_, CurrentSelection(), recording_register_,
                            number_, relative_number_};
    terminal_.WriteOutput(renderer_.Render(buffer_, window_, state));
}

void Editor::HandleTypedKey(KeyEvent key) {
    RecordTypedKey(key); // 只录制用户真正按下的键；重放产生的按键不录
    failed_ = false;
    ProcessKey(key);
    if (failed_) { pending_keys_.clear(); }
    while (running_ && !pending_keys_.empty()) {
        const auto next = pending_keys_.front();
        pending_keys_.pop_front();
        failed_ = false;
        ProcessKey(next);
        // 命令失败：Vim 响铃并丢弃尚未执行的 typeahead，所以宏（以及 . 的重放）在这里中止
        if (failed_) { pending_keys_.clear(); }
    }
    // 回到 Normal 且没有未完成的命令时，本次按键（含它引发的重放）的修改成为一个撤销单元
    if (mode_ == Mode::Normal && normal_parser_.IsIdle()) { CommitUndoUnit(); }
}

void Editor::ProcessKey(KeyEvent key) {
    const bool command_start = mode_ == Mode::Normal && normal_parser_.IsIdle();
    if (command_start) {
        // 新命令开始：重新记录它的按键，供 . 使用
        command_keys_.clear();
        command_version_ = buffer_.GetVersion();
        command_repeatable_ = false;
    }
    // 候选恢复位置：Normal 命令默认是命令开始时的光标；Insert 中是进入插入时的插入点。
    // ApplyOperator 等会在执行中把它改成 README 表格规定的位置。
    restore_candidate_ = mode_ == Mode::Insert ? insert_restore_ : window_.GetCursor();
    const auto version = buffer_.GetVersion();

    DispatchKey(key);

    if (buffer_.GetVersion() != version && !unit_restore_) { unit_restore_ = restore_candidate_; }
    if (skip_command_key_) {
        skip_command_key_ = false; // 可视 operator 本身不进入 . 的按键记录
    } else if (!(mode_ == Mode::Normal && normal_parser_.ConsumedCount())) {
        command_keys_.push_back(key);
    }
    if (mode_ == Mode::Normal && normal_parser_.IsIdle()) {
        // 命令结束：成功修改了文本的可重复命令成为新的 . 记录。
        // 只看版本号不够：ix<BS><Esc>、在 a 上 ra 都动过 Buffer，但文本没有变，不能覆盖原来的记录
        if (command_repeatable_ && buffer_.GetVersion() != command_version_ && buffer_.GetLines() != command_lines_) {
            repeat_ = RepeatRecord{command_keys_, command_count_, command_has_count_, command_visual_};
        }
        command_repeatable_ = false;
        command_visual_.reset();
        command_keys_.clear();
    }
}

bool Editor::ExecuteScroll(const EditorAction& action) {
    const auto last = buffer_.GetLineCount() - 1;
    switch (action.kind_) {
    case ActionKind::ScrollCursor:
        if (action.has_count_) {
            // [count]zt：先把光标移到第 count 行（列号钳制到合法范围，curswant 不变），再调整视口
            const auto row = std::min(last, action.count_ - 1);
            const auto& line = buffer_.GetLineAt(row);
            const auto column = line.empty() ? 0 : std::min(window_.GetCursor().column_, line.size() - 1);
            window_.PlaceCursor(buffer_, {row, column}, false);
        }
        window_.ScrollCursorTo(buffer_, action.argument_);
        return true;
    case ActionKind::ScrollLineDown:
        window_.ScrollLines(buffer_, static_cast<long>(std::min<std::size_t>(action.count_, last + 1)));
        return true;
    case ActionKind::ScrollLineUp:
        window_.ScrollLines(buffer_, -static_cast<long>(std::min<std::size_t>(action.count_, last + 1)));
        return true;
    case ActionKind::HalfPageDown:
    case ActionKind::HalfPageUp: {
        // 步长：有 count 用 count，否则半屏（README；Vim 会把 count 记进 'scroll' 选项，这里按 README 不记）
        const auto rows = window_.GetViewport().rows_;
        const std::size_t step = action.has_count_ ? action.count_ : std::max<std::size_t>(1, rows / 2);
        return window_.ScrollHalfPage(buffer_, action.kind_ == ActionKind::HalfPageDown, step);
    }
    default:
        return false;
    }
}

void Editor::SyncCursorContext() {
    window_.SetCursorContext(mode_ == Mode::Insert,
                             mode_ == Mode::Visual ? std::optional<Position>(visual_anchor_) : std::nullopt);
}

void Editor::DispatchKey(KeyEvent key) {
    SyncCursorContext();
    // <NL>（Ctrl-J）在 Insert 与命令行中和回车一样；普通/可视模式中它是 j，由解析器处理
    if ((mode_ == Mode::Insert || mode_ == Mode::CommandLine) && key.IsCharacter('\n')) {
        key = KeyEvent{KeyCode::Enter, 0};
    }
    // 搜索输入框忽略所有其他控制键（README），所以 Ctrl-Q 在那里也不退出
    if (key.IsControl('q') && !(mode_ == Mode::CommandLine && prompt_ != ':')) {
        running_ = false; // 调试用紧急退出；与 q! 一样不保存，使用时应谨慎。
        return;
    }
    switch (mode_) {
    case Mode::CommandLine: HandleCommandLine(key); break;
    case Mode::Insert: HandleInsert(key); break;
    case Mode::Visual: HandleVisual(key); break;
    case Mode::Normal:
        message_.clear();
        Execute(normal_parser_.Feed(key));
        break;
    }
}

void Editor::Execute(const EditorAction& action) {
    if (IsRepeatable(action)) {
        command_repeatable_ = true;
        command_lines_ = buffer_.GetLines();
        command_count_ = action.count_;
        command_has_count_ = action.has_count_;
    }
    //根据Action的种类调用对应模块
    switch (action.kind_) {
    case ActionKind::Undo: Undo(action.count_); return;
    case ActionKind::Redo: Redo(action.count_); return;
    case ActionKind::LineUndo:
        if (!UndoLine()) { failed_ = true; }
        return;
    case ActionKind::Repeat: Repeat(action); return;
    case ActionKind::ScrollCursor:
    case ActionKind::ScrollLineDown:
    case ActionKind::ScrollLineUp:
    case ActionKind::HalfPageDown:
    case ActionKind::HalfPageUp:
        if (!ExecuteScroll(action)) { failed_ = true; }
        return;
    case ActionKind::RecordStart: StartRecording(action.argument_); return;
    case ActionKind::RecordStop: StopRecording(); return;
    case ActionKind::ExecuteRegister:
        if (!ExecuteRegister(action.argument_, action.count_)) { failed_ = true; }
        return;
    case ActionKind::ReplayRecorded:
        if (!ExecuteRegister(last_recorded_, action.count_)) { failed_ = true; }
        return;
    case ActionKind::VisualChar:
    case ActionKind::VisualLine:
        EnterVisual(action.kind_ == ActionKind::VisualLine, action);
        return;
    case ActionKind::VisualSwap:
    case ActionKind::VisualOperator:
        return; // 只在可视模式中出现，由 HandleVisual 处理
    case ActionKind::None:
        return;
    case ActionKind::Move:
        // 移动规则（含 curswant）全部在 Window/Motion 中；失败时光标不动
        if (!action.motion_) { return; }
        if (!window_.ApplyMotion(buffer_, MakeMotionRequest(action))) {
            failed_ = true;
            if (*action.motion_ == Motion::SearchNext || *action.motion_ == Motion::SearchPrevious) {
                message_ = last_search_ ? "E486: Pattern not found: " + last_search_->text
                                        : "E35: No previous regular expression";
            } else if (*action.motion_ == Motion::MarkExact || *action.motion_ == Motion::MarkLine) {
                message_ = "E20: Mark not set";
            }
        } else if (*action.motion_ == Motion::SearchNext || *action.motion_ == Motion::SearchPrevious) {
            // Vim 在底部回显本次实际使用的方向和模式
            const bool forward = last_search_->forward == (*action.motion_ == Motion::SearchNext);
            message_ = (forward ? "/" : "?") + last_search_->text;
        }
        return;
    case ActionKind::InsertBefore:
        EnterInsert(window_.GetCursor(), action.count_);
        return;
    case ActionKind::InsertAfter: {
        auto position = window_.GetCursor();
        if (!buffer_.GetLineAt(position.row_).empty()) {
            ++position.column_; // 非空行从字符之后插入；空行仍只能使用第 0 列。
        }
        EnterInsert(position, action.count_);
        return;
    }
    case ActionKind::InsertAtStart: {
        // 课程固定规则：有非空白字符时插在第一个非空白之前；整行只有空白（或空行）时在第 0 列。
        const auto& line = buffer_.GetLineAt(window_.GetCursor().row_);
        const auto column = line.find_first_not_of(" \t");
        EnterInsert({window_.GetCursor().row_, column == std::string::npos ? 0 : column}, action.count_);
        return;
    }
    case ActionKind::InsertAtEnd: {
        auto position = window_.GetCursor();
        position.column_ = buffer_.GetLineAt(position.row_).size();
        EnterInsert(position, action.count_);
        return;
    }
    case ActionKind::OpenAbove:
    case ActionKind::OpenBelow: {
        // 直接插入一整行空行（不自动缩进）。用整行插入而不是“拆行”，标记才会正确地
        // 只在“新行插在标记行及之前”时后移。
        const auto row = window_.GetCursor().row_ + (action.kind_ == ActionKind::OpenBelow ? 1 : 0);
        buffer_.InsertLines(row, {std::string{}});
        EnterInsert({row, 0}, action.count_, true);
        return;
    }
    case ActionKind::SearchForward:
    case ActionKind::SearchBackward:
        search_count_ = action.count_;
        EnterPrompt(action.kind_ == ActionKind::SearchForward ? '/' : '?');
        return;
    case ActionKind::SetMark:
        buffer_.SetMark(action.argument_, window_.GetCursor());
        return;
    case ActionKind::DeleteForward:
    case ActionKind::DeleteBackward:
    case ActionKind::DeleteToEnd:
    case ActionKind::ChangeToEnd: {
        // x == dl、X == dh、D == d$、C == c$：直接改写成 operator + motion，规则全部复用
        EditorAction rewritten = action;
        rewritten.kind_ = ActionKind::Operator;
        switch (action.kind_) {
        case ActionKind::DeleteForward: rewritten.operator_ = Operator::Delete; rewritten.motion_ = Motion::Right; break;
        case ActionKind::DeleteBackward: rewritten.operator_ = Operator::Delete; rewritten.motion_ = Motion::Left; break;
        case ActionKind::DeleteToEnd: rewritten.operator_ = Operator::Delete; rewritten.motion_ = Motion::LineEnd; break;
        default: rewritten.operator_ = Operator::Change; rewritten.motion_ = Motion::LineEnd; break;
        }
        ExecuteOperatorAction(rewritten);
        return;
    }
    case ActionKind::YankLines: {
        EditorAction rewritten = action; // Y == yy
        rewritten.kind_ = ActionKind::Operator;
        rewritten.operator_ = Operator::Yank;
        rewritten.motion_.reset();
        ExecuteOperatorAction(rewritten);
        return;
    }
    case ActionKind::Operator:
        ExecuteOperatorAction(action);
        return;
    case ActionKind::OperatorSearch:
        // 先打开搜索输入框；回车后 ExecuteSearch 用这个 operator 处理搜索得到的范围
        pending_search_operator_ = action;
        search_count_ = action.count_;
        EnterPrompt(action.argument_);
        return;
    case ActionKind::PutAfter:
    case ActionKind::PutBefore:
        if (!Put(action)) { failed_ = true; }
        return;
    case ActionKind::Replace:
        if (!ReplaceCharacters(action.count_, action.argument_)) { failed_ = true; }
        return;
    case ActionKind::ToggleCase:
        if (!ToggleCase(action.count_)) { failed_ = true; }
        return;
    case ActionKind::Join:
        if (!JoinLines(action.count_)) { failed_ = true; }
        return;
    case ActionKind::EnterCommandLine:
        EnterPrompt(':');
        return;
    }
}

//Insert模式下Editor对于KeyEvent的处理.
void Editor::HandleInsert(KeyEvent key) {
    if (key.code_ == KeyCode::Escape) {
        LeaveInsert();
        return;
    }
    insert_keys_.push_back(key); // 记录本次 session 的按键，带 count 的插入在 Esc 时重放
    ApplyInsertKey(key);
}

void Editor::ApplyInsertKey(KeyEvent key) {
    auto position = window_.GetCursor();
    switch (key.code_) {
    case KeyCode::Enter:
        buffer_.SplitLine(position.row_, position.column_);
        ++position.row_;
        position.column_ = 0; // 换行重新建立列意图，不能沿用上一行的 curswant。
        break;
    case KeyCode::Backspace:
        if (position.column_ > 0) {
            SaveLineForU(position.row_);
            buffer_.EraseCharacter(position.row_, --position.column_);
        } else if (position.row_ > 0) {
            --position.row_;
            // 必须在合并之前记录上一行的长度，合并后光标应处于两段文字的连接处。
            position.column_ = buffer_.GetLineAt(position.row_).size();
            buffer_.JoinLine(position.row_);
        }
        break;
    case KeyCode::Delete:
        if (position.column_ < buffer_.GetLineAt(position.row_).size()) {
            SaveLineForU(position.row_);
            buffer_.EraseCharacter(position.row_, position.column_);
        } else {
            buffer_.JoinLine(position.row_); // 行尾 Del 删除行分隔；文件末尾则不做任何修改。
        }
        break;
    case KeyCode::Character:
        if (IsPrintable(key.value_) || key.value_ == '\t') {
            SaveLineForU(position.row_);
            buffer_.InsertCharacter(position.row_, position.column_, key.value_);
            ++position.column_; // Tab 在 Buffer 中只占一个字符，屏幕宽度由布局模块处理。
        }
        break;
    default: break;
    }
    window_.SetCursor(buffer_, position, true);
}
void Editor::EnterInsert(Position position, std::size_t count, bool opens_line) {
    insert_restore_ = position; // 撤销恢复位置：完成进入定位后的插入点
    insert_count_ = count;
    insert_opens_line_ = opens_line;
    insert_keys_.clear();
    mode_ = Mode::Insert;
    message_.clear();
    normal_parser_.Reset();
    SyncCursorContext();
    window_.InvalidateVirtualColumn(); // Vim edit()：光标在 Tab 上时需要重新定位
    window_.SetCursor(buffer_, position, true);
}

void Editor::LeaveInsert() {
    // [count]i/a/I/A/o/O：在当前位置把刚才的有效按键再执行 count-1 次（o/O 每次先换行）
    for (std::size_t i = 1; i < insert_count_; ++i) {
        if (insert_opens_line_) { ApplyInsertKey(KeyEvent{KeyCode::Enter, 0}); }
        for (const auto& key : insert_keys_) { ApplyInsertKey(key); }
    }
    insert_count_ = 1;
    insert_keys_.clear();
    auto position = window_.GetCursor();
    if (position.column_ > 0) {
        --position.column_;
    }
    mode_ = Mode::Normal;
    SyncCursorContext();
    window_.InvalidateVirtualColumn(); // Vim ins_esc()：同上
    window_.SetCursor(buffer_, position, false);
    // 单独 i<Esc> 可能只移动光标；此处不能人为制造一次文本修改。
}



void Editor::HandleCommandLine(KeyEvent key) {
    switch (key.code_) {
    case KeyCode::Escape: LeaveCommandLine(); break;
    case KeyCode::Enter:
        if (prompt_ == ':') { ExecuteCommandLine(); } else { ExecuteSearch(); }
        break;
    case KeyCode::Backspace:
        // ':' 与 Vim 一致：输入为空时再按退格就退出。搜索框按 README 只有 <Esc> 能打断，空时退格不做任何事
        if (!command_.empty()) { command_.pop_back(); } else if (prompt_ == ':') { LeaveCommandLine(); }
        break;
    case KeyCode::Delete:
        if (prompt_ == ':' && !command_.empty()) { command_.pop_back(); } // 搜索框忽略 <Del>
        break;
    case KeyCode::Character:
        if (IsPrintable(key.value_)) { command_.push_back(key.value_); }
        break;
    default: break;
    }
}

namespace {
// Vim 的命令缩写：name 必须是 full 的前缀，且至少有 shortest 个字符（w / wr / ... / write）
bool IsAbbreviation(const std::string& name, const std::string& full, std::size_t shortest) {
    return name.size() >= shortest && name.size() <= full.size() && full.compare(0, name.size(), name) == 0;
}
} // namespace

void Editor::ExecuteCommandLine() {
    const auto command = Trim(command_);
    LeaveCommandLine(); // 先恢复 Normal；命令错误也不能把编辑器卡在命令输入状态。
    if (command.empty()) { return; }

    const auto split = command.find_first_of(" \t");
    auto name = command.substr(0, split);
    auto argument = split == std::string::npos ? std::string{} : Trim(command.substr(split + 1));
    const bool force = !name.empty() && name.back() == '!';
    if (force) { name.pop_back(); }
    // 文件命令最多一个参数；含空格的路径要用一层匹配的单双引号括起来。
    const bool quoted = argument.size() >= 2 && ((argument.front() == '"' && argument.back() == '"')
        || (argument.front() == '\'' && argument.back() == '\''));
    if (quoted) {
        argument = argument.substr(1, argument.size() - 2);
    } else if (argument.find_first_of(" \t") != std::string::npos) {
        message_ = "E172: Only one file name allowed"; // 参数个数不合法：整条命令不执行
        return;
    }

    try {
        if (name == "set" || name == "se") {
            // 只支持四个行号选项（及其全称）；重复执行不改变任何其它状态
            if (argument == "nu" || argument == "number") { number_ = true; }
            else if (argument == "nonu" || argument == "nonumber") { number_ = false; }
            else if (argument == "rnu" || argument == "relativenumber") { relative_number_ = true; }
            else if (argument == "nornu" || argument == "norelativenumber") { relative_number_ = false; }
            else { message_ = "E518: Unknown option: " + argument; return; }
            // Vim 的 P_CURSWANT 选项：设置后按光标当前显示列重算 curswant（$ 之后的“行尾”除外）。
            // 光标停在 Tab 上时这会让 curswant 变成 Tab 的最后一格
            if (window_.GetDesiredColumn() != kWantLineEnd) {
                window_.InvalidateVirtualColumn();
                window_.UpdateDesiredColumn(buffer_);
            }
        } else if (IsAbbreviation(name, "quit", 1)) {
            if (!argument.empty()) {
                message_ = "E488: Trailing characters";
            } else if (buffer_.IsModified() && !force) {
                message_ = "E37: No write since last change (add ! to override)";
            } else {
                running_ = false;
            }
        } else if (IsAbbreviation(name, "write", 1) || name == "wq") {
            // README：:w [file] 已存在的文件直接覆盖，不要求 !（! 也接受）。
            // 当前已有文件名时写到别的文件不改变文件名，也不清除“已修改”；
            // 没有文件名时 [file] 成为新的文件名。
            const std::filesystem::path path(argument);
            const auto& current = buffer_.GetPath();
            bool own_file = path.empty() || current.empty();
            if (!own_file && std::filesystem::exists(path) && std::filesystem::exists(current)) {
                own_file = std::filesystem::equivalent(current, path);
            }
            const bool saved = SaveBuffer(own_file ? path : std::filesystem::path{}, own_file ? std::filesystem::path{} : path);
            if (saved && own_file) { history_.MarkSaved(); } // 当前历史节点成为“已保存”节点
            if (saved && name == "wq") {
                running_ = false; // 保存失败时必须继续运行，给用户更换路径或继续编辑的机会。
            }
        } else if (IsAbbreviation(name, "edit", 1)) {
            if (buffer_.IsModified() && !force) {
                message_ = "E37: No write since last change (add ! to override)";
                return;
            }
            const auto path = argument.empty() ? buffer_.GetPath() : std::filesystem::path(argument);
            if (path.empty()) { throw std::runtime_error("E32: No file name"); }
            // 先完整读取临时对象，再替换旧缓冲区，打开失败不会丢掉当前内容。
            Buffer replacement(path);
            buffer_ = std::move(replacement);
            window_ = Window{};
            window_.SetCursor(buffer_, {0, FirstNonBlankColumn(buffer_.GetLineAt(0))}, false);
            // 重新加载文件：撤销历史从新内容重新开始
            history_.Reset(buffer_);
            committed_version_ = buffer_.GetVersion();
            unit_restore_.reset();
            message_ = "\"" + buffer_.GetDisplayName() + "\" " + std::to_string(buffer_.GetLineCount()) + " lines";
        } else {
            message_ = "E492: Not an editor command: " + command;
        }
    } catch (const std::exception& error) {
        message_ = error.what(); // 文件系统错误作为底部提示显示，而不是终止整个编辑会话。
    }
}

void Editor::EnterPrompt(char prompt) {
    mode_ = Mode::CommandLine;
    prompt_ = prompt;
    command_.clear();
    message_.clear();
    // 不修改 Window 光标：输入期间正文与光标保持静止，Esc 退出时自然回到原位置。
}

void Editor::ExecuteSearch() {
    std::string pattern = command_;
    const char prompt = prompt_;
    const auto pending_operator = pending_search_operator_;
    LeaveCommandLine();
    if (pattern.empty()) {
        // 空串复用上次的模式，但方向用这次输入的方向
        if (!last_search_) {
            message_ = "E35: No previous regular expression";
            failed_ = true;
            return;
        }
        pattern = last_search_->text;
    }
    // 提交非空串后立即保存模式与方向，即使这次找不到
    last_search_ = SearchPattern{pattern, prompt == '/'};
    if (pending_operator) {
        // d/foo<CR>：搜索只确定范围（exclusive）；环绕时也只取原位置与目标之间的单个区间
        const auto action = *pending_operator;
        const auto match = FindMatch(buffer_, window_.GetCursor(), pattern, prompt == '/', search_count_);
        if (!match) {
            message_ = "E486: Pattern not found: " + pattern;
            failed_ = true;
            return;
        }
        ApplyOperator(action.operator_, TextRange{window_.GetCursor(), *match, RangeType::Exclusive}, action.register_);
        return;
    }
    MotionRequest request;
    request.motion = Motion::SearchNext;
    request.count = search_count_;
    request.search = &*last_search_;
    if (window_.ApplyMotion(buffer_, request)) {
        message_ = std::string(1, prompt) + pattern;
    } else {
        message_ = "E486: Pattern not found: " + pattern;
        failed_ = true;
    }
}

MotionRequest Editor::MakeMotionRequest(const EditorAction& action) const {
    MotionRequest request;
    request.motion = *action.motion_;
    request.count = action.count_;
    request.has_count = action.has_count_;
    request.argument = action.argument_;
    request.search = last_search_ ? &*last_search_ : nullptr;
    return request;
}

void Editor::LeaveCommandLine() {
    pending_search_operator_.reset(); // Esc 取消搜索时，等待中的 operator 也一并取消
    mode_ = Mode::Normal;
    command_.clear();
    message_.clear();
    normal_parser_.Reset();
}


bool Editor::SaveBuffer(const std::filesystem::path& path, const std::filesystem::path& copy_to) {
    try {
        if (!copy_to.empty()) { buffer_.WriteCopy(copy_to); } // 另存一份：文件名与修改状态不变
        else if (path.empty()) { buffer_.Save(); }
        else { buffer_.SaveAs(path); }
        message_ = "\"" + buffer_.GetDisplayName() + "\" "
            + std::to_string(buffer_.GetLineCount()) + " lines written";
        return true;
    } catch (const std::exception& error) {
        message_ = error.what();
        return false;
    }
}

} // namespace sjtu
