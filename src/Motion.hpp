/*
Motion.hpp
纯函数：根据 Buffer 内容和光标计算一个 motion 的目标位置与范围类型。
它不修改任何状态，所以既能给“单独移动光标”用，也能给 operator（d/c/y...）算范围用。
*/
#ifndef MINIVIM_MOTION_HPP
#define MINIVIM_MOTION_HPP

#include <optional>
#include <string>

#include "Buffer.hpp"
#include "Types.hpp"

namespace sjtu {

// 一次搜索的模式：纯字面串、区分大小写、不跨行；forward 为 true 表示向下（/）
struct SearchPattern {
    std::string text;
    bool forward{true};
};

struct MotionRequest {
    Motion motion{Motion::Left};
    size_t count{1};          // 已归一化的次数，至少为 1
    bool has_count{false};    // G 与 1G、% 与 50% 的语义不同，必须区分“是否输入过数字”
    bool for_operator{false}; // 是否在 operator 之后：w、l 在这里的边界规则不同
    bool change_word{false};  // cw/cW 的特例：在非空白上时等价于 ce/cE
    size_t desired_column{0}; // 当前 curswant，j/k 用它决定落在哪一列
    char argument{0};         // 需要额外字符的 motion：`a、'a 的标记名
    const SearchPattern* search{nullptr}; // n/N 使用的上次搜索；为空表示没有搜索过
    bool visual{false};       // 可视模式：w/e 等可以停在行尾的换行处（Vim 不做 adjust_cursor）
};

struct MotionResult {
    Position target{};               // 光标应到达的位置（单独移动时使用）
    RangeType type{RangeType::Exclusive};
    bool failed{false};  // motion 失败：取消整条 operator 命令；单独移动时视为“响铃”
    bool beep{false};    // 没失败但响铃（例如行首按 h）：operator 照常执行，宏要被中止
};

MotionResult ComputeMotion(const Buffer& buffer, Position cursor, const MotionRequest& request);

// 从 from 出发按方向找第 count 个匹配（环绕文件）。原位置上的匹配排在一周的最后。
// 先收集全部匹配再用取模定位，所以 count 再大也只做一次全文扫描。
std::optional<Position> FindMatch(const Buffer& buffer, Position from, const std::string& pattern,
                                  bool forward, size_t count, bool* wrapped = nullptr);

// 文本对象（iw aw is ap i( a" ...）。visual_anchor 为空表示在 operator 之后使用。
// 返回：operator 用 start/end/type 作为范围；可视模式中 start 是新的 anchor、end 是新的光标，
// linewise 为 true 时（段落）切换为整行可视模式。
struct TextObjectResult {
    bool ok{false};
    Position start{};
    Position end{};
    RangeType type{RangeType::Exclusive};
    bool linewise{false};
    bool keep_mode{false}; // 可视模式中只是扩展了已有的多行选区：保持原来的 v/V
};
TextObjectResult SelectTextObject(const Buffer& buffer, Position cursor, const Position* visual_anchor,
                                  bool visual_linewise, char object, bool include, size_t count);

// 一行第一个非空白字符的下标；整行都是空白时停在最后一个字符（Vim 的 BL_WHITE|BL_FIX）。
size_t FirstNonBlankColumn(const std::string& line);

// 用 curswant（显示列）在某一行上选列，并钳制到 Normal 模式的合法范围。
size_t ColumnForDesired(const std::string& line, size_t desired_column);

} // namespace sjtu

#endif // MINIVIM_MOTION_HPP
