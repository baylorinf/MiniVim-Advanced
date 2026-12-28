/*
History.hpp
线性撤销历史（README“撤销和重做”）。

    state[0] --edit1--> state[1] --edit2--> state[2]   (current = 2)
                 p1                  p2

- 每个节点保存“修改之后”的完整 Buffer 状态，以及该次修改在编辑前记录的恢复位置 p_i。
- u：回到 state[current-1]，光标为 p_current 在旧文本中钳制后的位置。
- <C-r>：前进到 state[current+1]，光标为 p_{current+1} 在新文本中钳制后的位置。
- 撤销后做新的修改：丢弃 current 之后的所有节点（不保留撤销树）。
- modified 按“节点身份”判断：当前节点就是最近一次保存时的节点 <=> 未修改。

用完整快照而不是差分，代码最简单、也最不容易错；代价是每个节点复制一次全部行。
*/
#ifndef MINIVIM_HISTORY_HPP
#define MINIVIM_HISTORY_HPP

#include <vector>

#include "Buffer.hpp"
#include "Types.hpp"

namespace sjtu {

class History {
public:
    // 打开（或重新加载）文件时调用：历史只剩一个初始节点，并且它就是“已保存”节点
    void Reset(const Buffer& buffer) {
        states_.assign(1, {buffer.TakeSnapshot(), Position{}});
        current_ = 0;
        saved_ = 0;
    }
    // 提交一次修改：丢弃重做分支，追加新节点
    void Push(const Buffer& buffer, Position restore) {
        states_.resize(current_ + 1);
        states_.push_back({buffer.TakeSnapshot(), restore});
        ++current_;
        if (saved_ > current_) { saved_ = kNoNode; } // 已保存的节点被丢弃了
    }
    bool CanUndo() const noexcept { return current_ > 0; }
    bool CanRedo() const noexcept { return current_ + 1 < states_.size(); }
    // 返回应该使用的恢复位置；调用方负责把 Buffer 恢复为 CurrentSnapshot()
    Position Undo() { return states_[current_--].restore; }
    Position Redo() { return states_[++current_].restore; }
    const BufferSnapshot& CurrentSnapshot() const { return states_[current_].snapshot; }

    void MarkSaved() noexcept { saved_ = current_; }
    bool IsAtSaved() const noexcept { return saved_ == current_; }

private:
    struct Node {
        BufferSnapshot snapshot;
        Position restore;
    };
    static constexpr std::size_t kNoNode = static_cast<std::size_t>(-1);
    std::vector<Node> states_{1};
    std::size_t current_{0};
    std::size_t saved_{0};
};

} // namespace sjtu

#endif // MINIVIM_HISTORY_HPP
