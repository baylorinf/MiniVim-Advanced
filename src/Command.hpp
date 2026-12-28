/*
Command.hpp
用来将NormalMode下的用户输入转化成Editor可以看懂的EditorAction

Advanced 中很多命令由多个按键组成（gg、3w、"a2d3w、r{char} ...），所以 NormalModeParser 是一个小状态机：
未完成时 Feed 返回 ActionKind::None，凑齐一条完整命令才返回真正的动作。
解析器只负责“按键 -> 动作”，绝不直接修改文本或光标。

完整的 Normal 命令语法（README“Motion 与 Operator 机制”）：
    ["{reg}] [count1] operator [count2] (motion | operator)
    ["{reg}] [count]  command
两侧 count 相乘；只要任意一侧出现过数字，has_count 就为 true（G 与 1G、% 与 50% 因此能区分）。
*/
#ifndef MINIVIM_COMMAND_HPP
#define MINIVIM_COMMAND_HPP

#include <optional>

#include "Key.hpp"
#include "Types.hpp"


namespace sjtu {

//ActionKind是给NormalMode的用户命令的简单枚举类
enum class ActionKind {
    None,
    Move,
    InsertBefore,
    InsertAfter,
    EnterCommandLine,
    InsertAtStart,
    InsertAtEnd,
    OpenBelow,
    OpenAbove,
    DeleteForward,   // x  == dl
    DeleteBackward,  // X  == dh
    SearchForward,   // / 打开向下搜索输入框
    SearchBackward,  // ? 打开向上搜索输入框
    SetMark,         // m{a-z}
    Operator,        // d/c/y/</> + motion（或 doubled 形式）
    OperatorSearch,  // d/ c? ...：operator 的 motion 是一次搜索，需要先打开输入框
    DeleteToEnd,     // D  == d$
    ChangeToEnd,     // C  == c$
    YankLines,       // Y  == yy
    PutAfter,        // p
    PutBefore,       // P
    Replace,         // r{char}
    ToggleCase,      // ~
    Join,            // J
    Undo,            // u
    Redo,            // <C-r>
    LineUndo,        // U
    Repeat,          // .
    VisualChar,      // v
    VisualLine,      // V
    VisualSwap,      // 可视模式中的 o：交换选区两端
    VisualOperator,  // 可视模式中的 d c y < > ~ x：直接作用于选区
    RecordStart,     // q{a-z}：开始录制
    RecordStop,      // 录制中再按 q：停止
    ExecuteRegister, // [count]@{a-z} 或 @@
    ReplayRecorded,  // [count]Q：回放最近录制的寄存器
    ScrollCursor,    // zt / zz / zb（argument 为 t z b）
    ScrollLineDown,  // <C-e>
    ScrollLineUp,    // <C-y>
    HalfPageDown,    // <C-d>
    HalfPageUp,      // <C-u>
};

// 操作符（README 的“动词”）
enum class Operator {
    None,
    Delete,      // d
    Change,      // c
    Yank,        // y
    ShiftLeft,   // <
    ShiftRight,  // >
    ToggleCase,  // 可视模式中的 ~
};

//EditorAction是在NormalMode下我们的Editor真正收到的指令
struct EditorAction {
    ActionKind kind_{ActionKind::None};
    std::optional<Motion> motion_{}; // Move / Operator 时的 motion；doubled operator 时为空
    std::size_t count_{1};           // 归一化后的次数（两侧相乘），未输入数字时为 1
    bool has_count_{false};          // G 和 1G 语义不同，不能只保存归一化后的 count
    char argument_{0};               // 命令附带的字符：m/`/' 的标记名、r 的替换字符等
    Operator operator_{Operator::None};
    char register_{0};               // "{a-z} 指定的寄存器；0 表示 unnamed
};


class NormalModeParser {
public:
    EditorAction Feed(KeyEvent key);
    // 取消待完成的多键指令，尤其用于 Esc 与模式切换。
    void Reset() noexcept;
    // 可视模式中 operator 不再等待 motion，而是立即作用于选区
    void SetVisual(bool visual) noexcept { visual_ = visual; Reset(); }
    // 是否正在录制：录制中单独的 q 表示停止，而不是等待寄存器名
    void SetRecording(bool recording) noexcept { recording_ = recording; }
    // 没有任何待完成的前缀（数字、g、operator、寄存器...）
    // 最近一次 Feed 的按键是否被当作 count 数字吃掉（. 的记录要去掉 count，重放时再补上）
    bool ConsumedCount() const noexcept { return consumed_count_; }
    bool IsIdle() const noexcept {
        return count_ == 0 && prefix_ == 0 && operator_ == Operator::None && register_ == 0 && !awaiting_register_;
    }

private:
    EditorAction FeedMotionKey(KeyEvent key); // 返回 Move（或 operator 后的范围动作）；不认识时 kind_ 为 None
    EditorAction GenerateMotion(Motion motion, char argument = 0);
    EditorAction GenerateCommand(ActionKind kind, char argument = 0);
    std::size_t TotalCount() const noexcept;
    bool HasCount() const noexcept { return count_ != 0 || operator_count_ != 0; }

    std::size_t count_{0};          // 当前正在输入的 count；0 表示尚未输入（单独的 '0' 是行首命令）
    std::size_t operator_count_{0}; // operator 之前输入的 count1
    char prefix_{0};                // 已收到的前缀键（g m ` ' r q @ f F t T i a），等待下一个键
    Operator operator_{Operator::None}; // 已输入、等待 motion 的 operator（Pending 状态）
    char operator_key_{0};          // operator 的按键，用来识别 dd、>> 这类 doubled 形式
    char register_{0};
    bool awaiting_register_{false}; // 刚按下 "，下一个键是寄存器名
    bool consumed_count_{false};
    bool visual_{false};
    bool recording_{false};
};

} // namespace sjtu

#endif // MINIVIM_COMMAND_HPP
