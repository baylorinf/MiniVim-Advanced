/*
Renderer.hpp
Renderer把Buffer中的内容、Window中的可见区域和Editor的状态拼成一帧字符串.
字符串中既有可见文字,也有控制清屏和光标位置的ANSI转义序列,最终由Terminal输出.
*/
#ifndef MINIVIM_RENDERER_HPP
#define MINIVIM_RENDERER_HPP

#include "Buffer.hpp"
#include "Types.hpp"
#include "Window.hpp"

#include <string>
#include <string_view>

namespace sjtu {

// 可视模式的选区：start/end 已排序，end 包含在内；end.column_ 等于行长表示包含行尾换行
struct RenderSelection {
    bool active{false};
    bool linewise{false};
    Position start{};
    Position end{};
};

struct RenderState {
    //绘制底部一行所需的状态,command_不包含冒号,message_保存提示或错误信息
    Mode mode_{Mode::Normal};
    std::string command_;
    std::string message_;
    char prompt_{':'}; // 命令行的提示符（: / ?）
    RenderSelection selection_{};
    char recording_{0}; // 正在录制的寄存器：底部显示 "recording @a"
    bool number_{false};          // :set nu
    bool relative_number_{false}; // :set rnu
};

class Renderer {
public:
    //生成完整画面,不直接向终端写入,也不修改Buffer和Window
    std::string Render(const Buffer& buffer, const Window& window, const RenderState& state) const;
    // 行号栏宽度（含与正文之间的一个空格），与 Vim 9.1 相同：最小 4（numberwidth）；
    // 开 nu 时按总行数的位数，只开 rnu 时按窗口高度的位数。两者都关闭时为 0。
    static std::size_t GutterWidth(bool number, bool relative, std::size_t line_count, std::size_t height);

private:
    //将一行内容展开为可显示的字符,主要处理Tab的宽度
    static std::string ExpandForDisplay(std::string_view line); 
};

} // namespace sjtu

#endif // MINIVIM_RENDERER_HPP
