/*
Window.hpp
Window保存光标位置和正文的可见区域,根据Buffer的行数和行长限制移动范围.
移动只改变光标和视口,文件内容的修改由Buffer完成.

Advanced 的两个约定：
1. curswant（desired_column_）单独管理：SetCursor 会把它更新为实际列，PlaceCursor 不碰它。
   这样 j/k 经过短行时不丢失目标列，$ 之后能一直贴着行尾。
3. 光标显示列（Vim 的 w_virtcol）有缓存：光标停在 Tab 上时，Normal 模式画在 Tab 最后一格，
   Insert 模式或可视模式中光标在 anchor 之前时画在第一格。Vim 只在光标移动、文本修改、
   进出 Insert 时重新计算，进出可视模式不重新计算；curswant 也取自这个缓存。这里如实模拟。
2. 视口只在 EnsureCursorVisible 中调整。Editor 在“一个交互按键处理完”后统一调用一次，
   所以宏回放、count 插入等中间过程不会让视口来回滚动（README“视口自动滚动”）。
*/
#ifndef MINIVIM_WINDOW_HPP
#define MINIVIM_WINDOW_HPP

#include <optional>

#include "Buffer.hpp"
#include "Motion.hpp"
#include "Types.hpp"


namespace sjtu {

class Window {

public:
    // gutter：行号栏宽度，正文宽度相应减少（水平滚动按正文宽度计算）
    void Resize(ScreenSize terminal_size, size_t gutter = 0);

    void ApplyMotion(const Buffer& buffer, Motion motion);
    // 带计数的版本；has_count 区分 G 与 1G。返回 false 表示 motion 失败或响铃（宏应中止）。
    bool ApplyMotion(const Buffer& buffer, Motion motion, size_t count, bool has_count);
    // 通用版本：调用方准备好 MotionRequest（搜索串、标记名等），curswant 由 Window 填入
    bool ApplyMotion(const Buffer& buffer, MotionRequest request);

    void EnsureCursorVisible(const Buffer& buffer);

    // ---- 视口命令（README“zt / zz / zb”“<C-e> <C-y> <C-d> <C-u>”）----
    // where: 't' 当前行到顶部，'z' 到中间（偶数高度取靠上的中间行），'b' 到底部。光标与 curswant 不变
    void ScrollCursorTo(const Buffer& buffer, char where);
    // <C-e>（lines > 0，文本上移）/ <C-y>（lines < 0）：top 变化 count 行，光标被挤出时移到最近的可见行
    void ScrollLines(const Buffer& buffer, long lines);
    // <C-d> / <C-u>：视口和光标一起移动 step 行；光标已在末行/首行时失败
    bool ScrollHalfPage(const Buffer& buffer, bool down, size_t step);

    //allow_line_end为true时允许停在最后一个字符之后,供插入模式使用
    void SetCursor(const Buffer& buffer, Position position, bool allow_line_end);
    // 只移动光标，保留 curswant（j/k、滚屏命令、撤销后的钳制等使用）
    void PlaceCursor(const Buffer& buffer, Position position, bool allow_line_end);
    // 编辑后行变短时把光标拉回合法范围
    void ClampCursor(const Buffer& buffer, bool allow_line_end);

    void UpdateDesiredColumn(const Buffer& buffer); // curswant = 当前实际显示列
    void SetDesiredColumn(size_t column) noexcept { desired_column_ = column; }
    size_t GetDesiredColumn() const noexcept { return desired_column_; }

    // 告诉 Window 当前模式：是否在 Insert 中、可视模式的 anchor（不在可视模式时为空）
    void SetCursorContext(bool insert, std::optional<Position> visual_anchor);
    // 进出 Insert 时 Vim 会让缓存失效（光标在 Tab 上时位置会变）
    void InvalidateVirtualColumn() noexcept { vcol_valid_ = false; }
    // 光标的显示列：Renderer 画光标、curswant 都用它
    size_t CursorVirtualColumn(const Buffer& buffer) const;

    const Position& GetCursor() const ;
    const Viewport& GetViewport() const ;

private:
    Position cursor_{}; //Buffer中的光标位置
    Viewport viewport_{}; //正文可见区域及其滚动偏移
    size_t desired_column_{0}; //上下移动时希望保持的显示列,经过短行时也保留这个目标
    bool insert_context_{false};
    std::optional<Position> anchor_context_;
    // 显示列缓存：光标位置和 Buffer 版本都没变时沿用
    mutable bool vcol_valid_{false};
    mutable Position vcol_position_{};
    mutable size_t vcol_version_{0};
    mutable size_t vcol_{0};
};

} // namespace sjtu

#endif // MINIVIM_WINDOW_HPP
