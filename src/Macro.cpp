/*
Macro.cpp —— 记录与回放（README“记录与回放命令: q @ Q”）

1. 录制：q{a-z} 开始后，HandleTypedKey 把每个“交互按键”（不含重放产生的按键）编码成文本追加到
   recording_；再按 q 停止时去掉末尾那个 q，把文本存进寄存器（只写命名寄存器，不动 unnamed，Vim 如此）。
2. 回放：@{a-z} 把寄存器里的文本解码成按键，放到 pending_keys_ 的最前面（Vim 的 typeahead），
   [count] 次。寄存器里也可能是 y 复制的普通文本：整行型的每一行后面补一个换行。
3. 中止：任何一条命令失败（Vim 响铃并 flush typeahead）就清空 pending_keys_，
   这正是“递归宏跑到文件尾自动停下”的原理（见 HandleTypedKey）。

按键与文本的对应（和 Vim 寄存器里的形式一致或相近）：
    普通字符 / Tab / Ctrl-x  -> 该字节本身
    <Esc> -> 0x1b      <CR> -> '\r'      <NL> -> '\n'
    <BS> <Del> 方向键等      -> 0x80 加两个字符（模仿 Vim 的 K_SPECIAL 编码）
*/
#include "Editor.hpp"

namespace sjtu {

namespace {

constexpr char kSpecial = '\x80';

struct SpecialCode {
    KeyCode code;
    char a;
    char b;
};
constexpr SpecialCode kSpecialCodes[] = {
    {KeyCode::Backspace, 'k', 'b'}, {KeyCode::Delete, 'k', 'D'},  {KeyCode::ArrowUp, 'k', 'u'},
    {KeyCode::ArrowDown, 'k', 'd'}, {KeyCode::ArrowLeft, 'k', 'l'}, {KeyCode::ArrowRight, 'k', 'r'},
    {KeyCode::Home, 'k', 'h'},      {KeyCode::End, '@', '7'},     {KeyCode::PageUp, 'k', 'P'},
    {KeyCode::PageDown, 'k', 'N'},
};

} // namespace

std::string Editor::EncodeKey(KeyEvent key) {
    switch (key.code_) {
    case KeyCode::Character: return std::string(1, key.value_);
    case KeyCode::Escape: return "\x1b";
    case KeyCode::Enter: return "\r";
    default: break;
    }
    for (const auto& special : kSpecialCodes) {
        if (special.code == key.code_) { return {kSpecial, special.a, special.b}; }
    }
    return {};
}

std::vector<KeyEvent> Editor::DecodeKeys(const std::string& text) {
    std::vector<KeyEvent> keys;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\x1b') {
            keys.push_back({KeyCode::Escape, 0});
        } else if (c == '\r') {
            keys.push_back({KeyCode::Enter, 0});
        } else if (c == '\n') {
            // <NL>（Ctrl-J）：普通模式中等同于 j，Insert 与命令行中等同于回车（见 DispatchKey）。
            // 整行寄存器执行时每行后面补的就是它，所以执行 yy 得到的寄存器会在每行之后下移一行。
            keys.push_back(KeyEvent::Character('\n'));
        } else if (c == kSpecial && i + 2 < text.size()) {
            bool matched = false;
            for (const auto& special : kSpecialCodes) {
                if (text[i + 1] == special.a && text[i + 2] == special.b) {
                    keys.push_back({special.code, 0});
                    matched = true;
                    break;
                }
            }
            if (matched) { i += 2; } else { keys.push_back(KeyEvent::Character(c)); }
        } else {
            keys.push_back(KeyEvent::Character(c));
        }
    }
    return keys;
}

void Editor::RecordTypedKey(KeyEvent key) {
    if (recording_register_ != 0) { recording_ += EncodeKey(key); }
}

void Editor::StartRecording(char name) {
    recording_register_ = name;
    recording_.clear();
    message_.clear();
    normal_parser_.SetRecording(true);
}

void Editor::StopRecording() {
    // 停止录制的那个 q 已经被 RecordTypedKey 记进去了：去掉它
    if (!recording_.empty()) { recording_.pop_back(); }
    registers_.WriteNamed(recording_register_, RegisterContent{{recording_}, false});
    last_recorded_ = recording_register_;
    recording_register_ = 0;
    recording_.clear();
    normal_parser_.SetRecording(false);
}

bool Editor::ExecuteRegister(char name, std::size_t count) {
    if (name == '@') { name = last_executed_; } // @@：重复上一次执行的寄存器
    if (name == 0) { return false; }
    const auto& content = registers_.Read(name);
    if (!content) { return false; }
    std::string text;
    for (std::size_t i = 0; i < content->pieces.size(); ++i) {
        if (i > 0) { text += '\n'; }
        text += content->pieces[i];
    }
    if (content->linewise) { text += '\n'; }
    const auto keys = DecodeKeys(text);
    last_executed_ = name;
    // 放到队列最前面：宏里的按键先于之前排队的按键执行（Vim 的 ins_typebuf）
    for (std::size_t i = 0; i < count; ++i) {
        pending_keys_.insert(pending_keys_.begin(), keys.begin(), keys.end());
        if (pending_keys_.size() > kMaxPendingKeys) { break; } // 防止超大 count 把内存吃光
    }
    return true;
}

} // namespace sjtu
