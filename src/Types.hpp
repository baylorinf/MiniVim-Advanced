/*
Types.hpp
这里放各模块共用的简单类型
注意字符下标和显示列不是一回事,一个Tab在Buffer中只有一个字符,在屏幕上可能占多列.
*/
#ifndef MINIVIM_TYPES_HPP
#define MINIVIM_TYPES_HPP

#include <cstddef>
#include <limits>

namespace sjtu {

struct Position {
    //Buffer中的行号和字符下标;插入模式的column_可以等于该行长度
    size_t row_{0};
    size_t column_{0};
};

// 按文本顺序比较两个位置：先比行，再比列。范围计算处处要用。
constexpr bool operator<(const Position& a, const Position& b) noexcept {
    return a.row_ != b.row_ ? a.row_ < b.row_ : a.column_ < b.column_;
}
constexpr bool operator==(const Position& a, const Position& b) noexcept {
    return a.row_ == b.row_ && a.column_ == b.column_;
}
constexpr bool operator!=(const Position& a, const Position& b) noexcept { return !(a == b); }
constexpr bool operator<=(const Position& a, const Position& b) noexcept { return !(b < a); }

struct ScreenSize {
    //终端的总行数和总列数,包括底部用于显示命令或提示的那一行
    size_t rows_{0};
    size_t columns_{0};
};

struct Viewport {
    //top_是顶部可见的Buffer行号,left_是左侧可见的显示列
    //rows_和columns_是正文区域的高度和宽度,不包含底部提示行
    size_t top_{0};
    size_t left_{0};
    size_t rows_{1};
    size_t columns_{1};  // 正文宽度（不含行号栏）
    size_t gutter_{0};   // 行号栏宽度（:set nu / rnu），0 表示不显示
};

//分别表示普通模式、插入模式和冒号命令行模式
enum class Mode {
    Normal,
    Insert,
    CommandLine,
    Visual,      // 可视模式（字符或整行由 Editor 记录）
};

// Motion：所有“把光标移到哪里”的命令。它们既能单独执行，也能放在 operator 后面
// 只用来计算范围（例如 dw 中的 w）。
enum class Motion {
    Left,
    Down,
    Up,
    Right,
    LineStart,      // 0
    LineEnd,        // $
    FirstNonBlank,  // ^
    FirstLine,      // gg
    LastLine,       // G
    WordForward,        // w
    WordEnd,            // e
    WordBackward,       // b
    WordEndBackward,    // ge
    BigWordForward,     // W
    BigWordEnd,         // E
    BigWordBackward,    // B
    BigWordEndBackward, // gE
    MatchPair,          // %（带 count 时是百分比跳行）
    SearchNext,         // n：按上次搜索方向找下一个匹配（/ 与 ? 输入完成后也走这里）
    SearchPrevious,     // N：反方向
    MarkExact,          // `{a-z}：跳到标记的精确位置
    MarkLine,           // '{a-z}：跳到标记所在行的第一个非空白字符
    NextLineStart,      // + 或 <CR>：下移 count 行到第一个非空白字符（linewise）
    PrevLineStart,      // -：上移 count 行到第一个非空白字符
    FindForward,        // f{char}（额外实现，便于定位；spec 只在“motion 失败”里提到它）
    FindBackward,       // F{char}
    TillForward,        // t{char}
    TillBackward,       // T{char}
    TextObjectInner,    // i{对象}：只能在 operator 之后或可视模式中使用（argument 为对象字符）
    TextObjectAround,   // a{对象}
};

// 范围的三种类型，决定 operator 怎样解释 motion 的起点和终点（README“范围计算核心机制”）。
enum class RangeType {
    Exclusive,  // 字符范围，不含终点字符
    Inclusive,  // 字符范围，含终点字符
    Linewise,   // 整行范围
};

// 一个 operator 作用的范围。start 是 operator 执行前的光标，end 是 motion 的目标（未排序）。
// Exclusive 不含 end，Inclusive 含 end 处的字符，Linewise 只看行号。
struct TextRange {
    Position start{};
    Position end{};
    RangeType type{RangeType::Exclusive};
};

// 课程规定的计数上限：超过就钳在这里，防止溢出，也防止对超大 count 空转。
constexpr size_t kCountMax = 1000000;

// 追加一位数字；先检查再乘，不会溢出。
constexpr size_t AppendDigit(size_t count, size_t digit) noexcept {
    return count > (kCountMax - digit) / 10 ? kCountMax : count * 10 + digit;
}

// operator 两侧 count 相乘（2d3w = d6w），同样饱和在上限。
constexpr size_t MultiplyCount(size_t a, size_t b) noexcept {
    if (a == 0 || b == 0) { return 0; }
    return a > kCountMax / b ? kCountMax : a * b;
}

// curswant 的“想去行尾”哨兵：$ 之后上下移动始终停在行尾。
constexpr size_t kWantLineEnd = std::numeric_limits<size_t>::max();

} // namespace sjtu

#endif // MINIVIM_TYPES_HPP
