/*
Register.hpp
寄存器：保存 d/c/y/x 等命令得到的文本，以及它的类型（整行 / 字符）。
文本用“按换行切开的若干段”表示：
    字符型 {"ab"}        表示 ab
    字符型 {"ab", "cd"}  表示 ab\ncd（跨行的字符范围）
    整行型 {"ab", "cd"}  表示两整行 ab 和 cd（粘贴时放在当前行之下/之上）
*/
#ifndef MINIVIM_REGISTER_HPP
#define MINIVIM_REGISTER_HPP

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace sjtu {

struct RegisterContent {
    std::vector<std::string> pieces;
    bool linewise{false};
};

class RegisterFile {
public:
    // name 为 0 表示 unnamed register；写入命名寄存器时 unnamed 也指向同一份内容（与 Vim 一致）
    void Write(char name, RegisterContent content) {
        if (name >= 'a' && name <= 'z') { named_[static_cast<std::size_t>(name - 'a')] = content; }
        unnamed_ = std::move(content);
    }
    // 只写命名寄存器（q 录制用：Vim 录制不改变 unnamed register）
    void WriteNamed(char name, RegisterContent content) {
        if (name >= 'a' && name <= 'z') { named_[static_cast<std::size_t>(name - 'a')] = std::move(content); }
    }
    const std::optional<RegisterContent>& Read(char name) const {
        if (name >= 'a' && name <= 'z') { return named_[static_cast<std::size_t>(name - 'a')]; }
        return unnamed_;
    }

private:
    std::optional<RegisterContent> unnamed_;
    std::array<std::optional<RegisterContent>, 26> named_{};
};

} // namespace sjtu

#endif // MINIVIM_REGISTER_HPP
