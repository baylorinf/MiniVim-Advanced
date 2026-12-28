#ifndef MINIVIM_BUFFER_HPP
#define MINIVIM_BUFFER_HPP

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "Types.hpp"

namespace sjtu {

// 撤销系统保存的一份完整文本状态（行内容 + 标记 + 是否为零字节文件）
struct BufferSnapshot {
    std::vector<std::string> lines;
    std::array<std::optional<Position>, 26> marks{};
    bool empty_file{true};
};

// U 命令的行快照：目标行号、行内容、保存的光标列（README“撤销和重做”）
struct LineSnapshot {
    std::size_t row{0};
    std::string content;
    std::size_t column{0};
};

class Buffer {
/*
Buffer.cpp
Buffer即缓冲区.在我们的MiniVim中,Buffer是用来存储文件的实际内容的
我们保证在Buffer中只含有可打印字符,即[0x20, 0x7E]以及\t
我们约定,当你MiniVim打开一个不含有内容的文件时,不应该让lines_.empty(),而应该让lines含有一个空的string作为占位.即表明文件当前只有一行且是空行
*/
public:
    explicit Buffer(const std::filesystem::path& path = {});
    explicit Buffer(std::vector<std::string> lines, std::filesystem::path path = {});

    std::size_t GetLineCount() const;
    const std::string& GetLineAt(std::size_t row) const;
    std::string GetDisplayName() const;
    bool IsModified() const ;
    // 提供只读路径，供 :edit 无参数重载及保存前的目标检查使用。
    const std::filesystem::path& GetPath() const noexcept;

    void InsertCharacter(std::size_t row, std::size_t column, char value);
    void EraseCharacter(std::size_t row, std::size_t column);
    void SplitLine(std::size_t row, std::size_t column);
    void JoinLine(std::size_t row);
    void Save();
    void SaveAs(const std::filesystem::path& path);
    // 写一份到别的文件：当前文件名与“已修改”状态都不变（已有文件名时的 :w other）
    void WriteCopy(const std::filesystem::path& path) const { WriteTo(path); }

    // 整行插入/删除（o、O、dd、p 等）。删光所有行时仍保留一个空行，并视为“零字节文件”。
    void InsertLines(std::size_t row, const std::vector<std::string>& lines);
    void EraseLines(std::size_t row, std::size_t count);

    // 行内容整体替换（J、缩进、~、r 等）。标记不动：行内修改不移动标记。
    void ReplaceLine(std::size_t row, std::string text);
    // 字符范围操作，区间均为半开 [start, end)，end 可以是某行的行尾（column == size）。
    // 文本用“按换行切开的若干段”表示：{"ab"} 是行内文本，{"ab", "cd"} 是 ab\ncd。
    std::vector<std::string> GetText(Position start, Position end) const;
    void EraseText(Position start, Position end);
    // 在 at 处插入，返回插入内容之后的位置
    Position InsertText(Position at, const std::vector<std::string>& pieces);
    // 每次修改都会让版本号 +1；撤销系统用它区分“发生过修改”和“没有任何修改”
    std::size_t GetVersion() const noexcept { return version_; }
    // 全部行的只读视图：判断一条命令前后文本是否真的变了（. 的记录）
    const std::vector<std::string>& GetLines() const noexcept { return lines_; }
    // 删光所有行后剩下的那个占位空行（保存为零字节）
    bool IsEmptyFile() const noexcept { return empty_file_; }

    // 撤销 / 重做：取出与恢复完整状态。恢复后 modified 由调用方按“节点身份”重新设置。
    BufferSnapshot TakeSnapshot() const;
    void RestoreSnapshot(const BufferSnapshot& snapshot);
    void SetModified(bool modified) noexcept { modified_ = modified; }

    // U 的行快照存放在 Buffer 中：整行插入/删除时它的行号会像标记一样被维护，目标行被删则失效
    const std::optional<LineSnapshot>& GetLineSnapshot() const noexcept { return line_snapshot_; }
    void SetLineSnapshot(std::optional<LineSnapshot> snapshot) { line_snapshot_ = std::move(snapshot); }

    // 小写局部标记 a-z。标记属于 Buffer：行的插入、删除、拆分、合并都会自动维护它们。
    void SetMark(char name, Position position);
    std::optional<Position> GetMark(char name) const;

private:
    void WriteTo(const std::filesystem::path& path) const;
    // 标记维护的三种基本情形（README“标记”）：
    // 在 row 之前插入 n 行 -> 其后的标记后移；删除行 -> 行内标记丢失、其后前移；
    // 行内移动（拆分/合并）-> 只搬动被移走那一段上的标记。
    void Touch() noexcept;
    void ShiftMarks(std::size_t from_row, long delta);
    void DropMarks(std::size_t row, std::size_t count);

    std::vector<std::string> lines_; //文件每行的字符内容,不包含末尾换行符
    std::filesystem::path path_;    //打开文件的路径
    bool modified_{false};          // 只在实际修改成功后置位；移动和切换模式不会改变它。
    // 一个占位空行不等于文件中存在一个换行。未编辑的零字节文件保存后仍应为零字节。
    bool empty_file_{true};
    std::array<std::optional<Position>, 26> marks_{};
    std::size_t version_{0};
    std::optional<LineSnapshot> line_snapshot_;
};

} // namespace sjtu

#endif // MINIVIM_BUFFER_HPP
