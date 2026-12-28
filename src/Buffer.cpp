#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <utility>

#include "Buffer.hpp"

namespace sjtu {

Buffer::Buffer(const std::filesystem::path& path) : path_(path) {
    // 无名文件和不存在的路径均表示新缓冲区，此时不能提前在磁盘上创建文件。
    // filesystem 的检查失败会抛出异常，避免把“没有权限读取”误认为“文件不存在”。
    if (!path.empty() && std::filesystem::exists(path)) {
        if (!std::filesystem::is_regular_file(path)) {
            throw std::runtime_error("Not a regular file: " + path.string());
        }
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            throw std::runtime_error("Cannot open file: " + path.string());
        }
        std::string line;
        while (std::getline(input, line)) {
            // 接受常见的 CRLF 文本，但 Buffer 内只存正文，不存行分隔符。
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            lines_.push_back(line);
        }
        if (input.bad() || (input.fail() && !input.eof())) {
            throw std::runtime_error("Cannot read file: " + path.string());
        }
    }
    // getline 不会为文件末尾的一个换行额外产生空行，这正是保存时避免多写换行的关键。
    empty_file_ = lines_.empty();
    if (lines_.empty()) {
        lines_.emplace_back();
    }
}

Buffer::Buffer(std::vector<std::string> lines, std::filesystem::path path)
    : lines_(std::move(lines)), path_(std::move(path)), empty_file_(lines_.empty()) {
    // 空 vector 表示零字节文件；显式传入 {""} 则表示一个真实空行。
    if (lines_.empty()) {
        lines_.emplace_back();
    }
}

std::size_t Buffer::GetLineCount() const {
    return lines_.size();
}

const std::string& Buffer::GetLineAt(std::size_t row) const {
    // 使用 at 使非法行号变成可诊断的异常，而不是越界访问导致的未定义行为。
    return lines_.at(row);
}


std::string Buffer::GetDisplayName() const {
    return path_.empty() ? "[No Name]" : path_.string();
}

bool Buffer::IsModified() const {
    return modified_;
}

const std::filesystem::path& Buffer::GetPath() const noexcept { return path_; }

void Buffer::InsertCharacter(std::size_t row, std::size_t column, char value) {
    auto& line = lines_.at(row);
    if (column > line.size()) {
        throw std::out_of_range("Insert column is outside the line");
    }
    const auto byte = static_cast<unsigned char>(value);
    if (value != '\t' && (byte < 0x20 || byte > 0x7e)) {
        throw std::invalid_argument("Only printable ASCII and Tab may be inserted");
    }
    line.insert(column, 1, value);
    // 先修改，后更新状态；若分配内存失败，不应谎报编辑已经成功。
    Touch();
    empty_file_ = false;
}

void Buffer::EraseCharacter(std::size_t row, std::size_t column) {
    auto& line = lines_.at(row);
    if (column >= line.size()) {
        throw std::out_of_range("Erase column is outside the line");
    }
    line.erase(column, 1);
    Touch();
    empty_file_ = false;
}

void Buffer::SplitLine(std::size_t row, std::size_t column) {
    // substr 同时检查 column <= size。先准备新行并插入 vector，再截短旧行。
    // vector::insert 可能使引用失效，所以插入后必须重新用行号访问原行。
    const std::string suffix = lines_.at(row).substr(column);
    lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(row + 1), suffix);
    lines_[row].erase(column);
    Touch();
    empty_file_ = false;
    // 标记：只有下面的行整体后移。本行上的标记留在原行（与 Vim 插入模式回车一致：
    // 行内插入字符不移动标记，拆行也不把标记带到新行）。
    ShiftMarks(row + 1, 1);
}

void Buffer::JoinLine(std::size_t row) {
    static_cast<void>(lines_.at(row)); // 仅借助 at 检查行号，显式忽略引用返回值。
    if (row + 1 >= lines_.size()) {
        return; // 最后一行没有后继，保持 modified_ 不变。
    }
    const auto offset = lines_[row].size();
    lines_[row] += lines_[row + 1];
    lines_.erase(lines_.begin() + static_cast<std::ptrdiff_t>(row + 1));
    Touch();
    empty_file_ = false;
    // 标记：被接上来那一行的标记移到本行对应位置，再下面的行整体前移
    for (auto& mark : marks_) {
        if (mark && mark->row_ == row + 1) { *mark = {row, mark->column_ + offset}; }
    }
    ShiftMarks(row + 2, -1);
}

void Buffer::InsertLines(std::size_t row, const std::vector<std::string>& lines) {
    if (row > lines_.size()) { throw std::out_of_range("Insert row is outside the buffer"); }
    if (lines.empty()) { return; }
    lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(row), lines.begin(), lines.end());
    Touch();
    empty_file_ = false;
    ShiftMarks(row, static_cast<long>(lines.size())); // 在标记行及之前插入整行，标记随原文本后移
}

void Buffer::EraseLines(std::size_t row, std::size_t count) {
    if (row >= lines_.size()) { throw std::out_of_range("Erase row is outside the buffer"); }
    count = std::min(count, lines_.size() - row);
    if (count == 0) { return; }
    DropMarks(row, count); // 标记所在行被删除，标记丢失
    lines_.erase(lines_.begin() + static_cast<std::ptrdiff_t>(row),
                 lines_.begin() + static_cast<std::ptrdiff_t>(row + count));
    ShiftMarks(row + count, -static_cast<long>(count));
    Touch();
    if (lines_.empty()) {
        // 整行删除全部内容后保存应得到零字节文件（README:w 的末尾换行规则）
        lines_.emplace_back();
        empty_file_ = true;
    }
}

void Buffer::Touch() noexcept {
    // 所有修改原语都经过这里：标记已修改，并让版本号前进（撤销用它判断“是否真的发生过修改”）
    modified_ = true;
    ++version_;
}

void Buffer::ReplaceLine(std::size_t row, std::string text) {
    lines_.at(row) = std::move(text);
    Touch();
    empty_file_ = false;
}

std::vector<std::string> Buffer::GetText(Position start, Position end) const {
    // 半开区间 [start, end)；跨行时每个换行把结果切成新的一段
    std::vector<std::string> pieces;
    if (end <= start) { return {""}; }
    if (start.row_ == end.row_) {
        pieces.push_back(lines_.at(start.row_).substr(start.column_, end.column_ - start.column_));
        return pieces;
    }
    pieces.push_back(lines_.at(start.row_).substr(start.column_));
    for (std::size_t row = start.row_ + 1; row < end.row_; ++row) { pieces.push_back(lines_.at(row)); }
    pieces.push_back(lines_.at(end.row_).substr(0, end.column_));
    return pieces;
}

void Buffer::EraseText(Position start, Position end) {
    if (end <= start) { return; }
    if (start.row_ == end.row_) {
        lines_.at(start.row_).erase(start.column_, end.column_ - start.column_);
        Touch();
        empty_file_ = false;
        return;
    }
    // 首行保留 start 之前的部分，接上末行 end 之后的部分；中间（含末行）整行删除
    std::string joined = lines_.at(start.row_).substr(0, start.column_) + lines_.at(end.row_).substr(end.column_);
    EraseLines(start.row_ + 1, end.row_ - start.row_);
    ReplaceLine(start.row_, std::move(joined));
}

Position Buffer::InsertText(Position at, const std::vector<std::string>& pieces) {
    // pieces 之间是换行：一段就是行内插入，多段则把当前行在 at 处拆开
    if (pieces.empty()) { return at; }
    auto& line = lines_.at(at.row_);
    if (pieces.size() == 1) {
        line.insert(at.column_, pieces[0]);
        Touch();
        empty_file_ = false;
        return {at.row_, at.column_ + pieces[0].size()};
    }
    const std::string suffix = line.substr(at.column_);
    std::vector<std::string> added(pieces.begin() + 1, pieces.end());
    const std::size_t last_length = added.back().size();
    added.back() += suffix;
    ReplaceLine(at.row_, line.substr(0, at.column_) + pieces[0]);
    InsertLines(at.row_ + 1, added);
    return {at.row_ + pieces.size() - 1, last_length};
}

void Buffer::SetMark(char name, Position position) {
    if (name < 'a' || name > 'z') { throw std::invalid_argument("Only marks a-z are supported"); }
    marks_[static_cast<std::size_t>(name - 'a')] = position;
}

std::optional<Position> Buffer::GetMark(char name) const {
    if (name < 'a' || name > 'z') { return std::nullopt; }
    return marks_[static_cast<std::size_t>(name - 'a')];
}

void Buffer::ShiftMarks(std::size_t from_row, long delta) {
    for (auto& mark : marks_) {
        if (mark && mark->row_ >= from_row) {
            mark->row_ = static_cast<std::size_t>(static_cast<long>(mark->row_) + delta);
        }
    }
    if (line_snapshot_ && line_snapshot_->row >= from_row) {
        line_snapshot_->row = static_cast<std::size_t>(static_cast<long>(line_snapshot_->row) + delta);
    }
}

void Buffer::DropMarks(std::size_t row, std::size_t count) {
    for (auto& mark : marks_) {
        if (mark && mark->row_ >= row && mark->row_ < row + count) { mark.reset(); }
    }
    if (line_snapshot_ && line_snapshot_->row >= row && line_snapshot_->row < row + count) {
        line_snapshot_.reset(); // U 的目标行被删除，快照失效
    }
}

BufferSnapshot Buffer::TakeSnapshot() const {
    return BufferSnapshot{lines_, marks_, empty_file_};
}

void Buffer::RestoreSnapshot(const BufferSnapshot& snapshot) {
    lines_ = snapshot.lines;
    marks_ = snapshot.marks;
    empty_file_ = snapshot.empty_file;
    ++version_; // 文本变了，但不调用 Touch：modified 由撤销系统按节点身份决定
}

void Buffer::Save() {
    WriteTo(path_);
    // 只有写入和关闭均成功，才能认为内存内容已经与磁盘同步。
    modified_ = false;
}

void Buffer::SaveAs(const std::filesystem::path& path) {
    // 预先复制路径，保证分配失败不会发生在文件已写入之后。
    auto new_path = path;
    WriteTo(new_path);
    path_.swap(new_path);
    modified_ = false;
}


void Buffer::WriteTo(const std::filesystem::path& path) const {
    if (path.empty()) {
        throw std::runtime_error("E32: No file name");
    }
    if (std::filesystem::exists(path) && !std::filesystem::is_regular_file(path)) {
        throw std::runtime_error("Not a regular file: " + path.string());
    }
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        throw std::runtime_error("Cannot write file: " + path.string());
    }
    if (!empty_file_) {
        // 每个真实文本行都写一个 LF；没有末尾 LF 的输入文件也在这里补齐。
        // 保留空行但不额外追加“占位行”，避免文件每保存一次就多一个换行。
        for (const auto& line : lines_) {
            output << line << '\n';
        }
    }
    output.flush();
    if (!output) {
        throw std::runtime_error("Failed to flush file: " + path.string());
    }
    output.close();
    if (!output) {
        throw std::runtime_error("Failed to close file: " + path.string());
    }
}

} // namespace sjtu
