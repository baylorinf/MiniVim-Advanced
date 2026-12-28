/*
Editor.hpp
Editor负责协调各个模块,保存当前模式,并根据输入调用Buffer和Window完成编辑.
你可以沿着Run -> ProcessKey -> 各模式的处理函数阅读程序,再看RefreshScreen如何把结果显示出来.
*/
#ifndef MINIVIM_EDITOR_HPP
#define MINIVIM_EDITOR_HPP

#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "Buffer.hpp"
#include "Command.hpp"
#include "History.hpp"
#include "Register.hpp"
#include "Renderer.hpp"
#include "Terminal.hpp"
#include "Types.hpp"
#include "Window.hpp"


namespace sjtu {

class Editor {

public:
    explicit Editor(const std::filesystem::path& path = {});

    //编辑器的主循环,直到用户要求退出
    void Run();
    bool IsRunning() const noexcept;

private:
    //屏幕刷新,生成新的一帧,在Run循环中第一个调用
    void RefreshScreen();

    // 一个“交互按键”：先处理它，再把它引发的重放按键（. 与宏）全部执行完，
    // 最后在 Normal 空闲时提交撤销单元。视口只在这之后由 RefreshScreen 调整一次。
    void HandleTypedKey(KeyEvent key);
    //总执行逻辑,根据Key和Mode分发给下属函数来处理（重放的按键也走这里）
    void ProcessKey(KeyEvent key);
    // 按模式分发一个按键（ProcessKey 在它前后做撤销与 . 的记录）
    void DispatchKey(KeyEvent key);

    // ---- Visual.cpp：可视模式 ----
    void EnterVisual(bool linewise, const EditorAction& action);
    void LeaveVisual();
    // 把当前模式（Insert / 可视 anchor）告诉 Window，用于 Tab 上光标显示列的计算
    void SyncCursorContext();
    void HandleVisual(KeyEvent key);
    void VisualMove(const EditorAction& action);
    TextRange VisualRange() const; // 把选区换算成 operator 的范围
    void ApplyVisualOperator(Operator op, TextRange range, char reg, std::size_t levels);
    RenderSelection CurrentSelection() const;

    // 视口命令（普通与可视模式共用）；返回 false 表示失败
    bool ExecuteScroll(const EditorAction& action);

    // ---- Macro.cpp：q / @ / Q ----
    static std::string EncodeKey(KeyEvent key);
    static std::vector<KeyEvent> DecodeKeys(const std::string& text);
    void RecordTypedKey(KeyEvent key);
    void StartRecording(char name);
    void StopRecording();
    bool ExecuteRegister(char name, std::size_t count);

    // ---- 撤销 / 重做 / U / . ----
    void CommitUndoUnit();          // 把自上次提交以来的修改作为一个历史节点
    void Undo(std::size_t count);
    void Redo(std::size_t count);
    bool UndoLine();                // U
    void RestoreFromHistory(Position restore);
    void SaveLineForU(std::size_t row); // 单行修改之前调用：为 U 保存目标行
    void Repeat(const EditorAction& action);
    static bool IsRepeatable(const EditorAction& action);

    //ProcessKey的下属函数之一,Editor对NormalMode下的Action的执行,这个action是从parser传进来的
    void Execute(const EditorAction& action);

    //ProcessKey的下属函数之一,Editor在InsertMode下对于KeyEvent的处理逻辑
    //FAQ:为啥InsertMode和CommandMode的处理直接属于Editor.hpp/cpp,而NormalMode则分出去一个单独的文件(Command.hpp/cpp)?
    //NormalMode的命令解析部分比较复杂所以我们单独解析,而这两部分逻辑需要Editor直接统筹全局其他模块且比较简明
    void EnterInsert(Position position, std::size_t count = 1, bool opens_line = false);
    void LeaveInsert();
    void HandleInsert(KeyEvent key);
    void ApplyInsertKey(KeyEvent key); // 执行一个 Insert 按键（不记录），重放时也用它

    //ProcessKey的下属函数之一,Editor在CommandMode下对于KeyEvent的处理逻辑
    void HandleCommandLine(KeyEvent key);
    void ExecuteCommandLine();
    void LeaveCommandLine();
    // / 与 ? 的输入框共用命令行模式，只是提示符不同；回车后在这里执行搜索
    void ExecuteSearch();
    void EnterPrompt(char prompt);
    // 用当前状态（上次搜索等）补全一个 motion 请求
    MotionRequest MakeMotionRequest(const EditorAction& action) const;

    bool SaveBuffer(const std::filesystem::path& path, const std::filesystem::path& copy_to = {});

    // ---- Operator.cpp：范围操作、寄存器与各种编辑命令 ----
    // 把 motion（operator 之后）解析成范围；motion 失败返回 false，整条命令取消
    bool ResolveMotionRange(const EditorAction& action, TextRange& range);
    // doubled 形式（dd、3>>）：从当前行向下 count 行；在末行且 count > 1 时失败
    bool ResolveLineRange(std::size_t count, TextRange& range);
    // 范围计算核心：排序、exclusive 跨行调整、d 的整行特例，然后执行 operator
    // adjust 为 false 时跳过两条 Vim 范围调整（可视模式的范围就是选区本身）
    void ApplyOperator(Operator op, TextRange range, char reg, std::size_t shift_levels = 1, bool adjust = true);
    void ToggleCaseRange(Position from, Position to, bool linewise);
    void ShiftLines(std::size_t first, std::size_t last, bool right, std::size_t levels);
    bool Put(const EditorAction& action);
    bool ReplaceCharacters(std::size_t count, char value);
    bool ToggleCase(std::size_t count);
    bool JoinLines(std::size_t count);
    void ExecuteOperatorAction(const EditorAction& action);

    Buffer buffer_; //文件的实际内容
    Terminal terminal_; //读取按键,向终端输出,管理终端设置
    Window window_; //光标和当前可见区域
    Renderer renderer_; //根据内容和状态生成要输出的画面
    NormalModeParser normal_parser_; //把Normal模式的按键转换成EditorAction

    Mode mode_{Mode::Normal}; //当前编辑模式
    std::string command_; //命令行模式下已经输入的内容,不含开头的提示符
    char prompt_{':'};    // 命令行的提示符：':' 命令，'/' 向下搜索，'?' 向上搜索
    std::optional<SearchPattern> last_search_; // 上次搜索的串与方向，n/N 使用
    std::size_t search_count_{1};              // 输入 3/foo 时记下的 count
    std::optional<EditorAction> pending_search_operator_; // d/foo<CR>：输入框关闭后要执行的 operator
    RegisterFile registers_;
    // 当前 Insert session：带 count 的插入在 <Esc> 时把记录的按键再重放 count-1 次
    std::size_t insert_count_{1};
    bool insert_opens_line_{false};     // o/O 的重放每次先插入一个换行
    std::vector<KeyEvent> insert_keys_; // 本 session 输入的有效按键（不含 <Esc>）
    Position insert_restore_{};         // 本次插入的恢复位置（进入定位后的插入点）

    // 撤销：每个交互按键开始时记下“候选恢复位置”，第一次真正修改时它成为本单元的恢复位置
    History history_;
    std::size_t committed_version_{0};   // 上次提交时 Buffer 的版本号
    std::optional<Position> unit_restore_; // 当前未提交单元的恢复位置
    Position restore_candidate_{};

    // . 的记录：一条修改命令（含其 Insert session）的按键，去掉了 count
    // 可视模式修改的 . 记录：在光标处重新选出同样大小的区域（Vim 的 redo_VIsual）
    struct VisualRepeat {
        bool linewise{false};
        std::size_t lines{1};
        std::size_t vcol{0};      // 单行：选区显示宽度；多行：终点显示列；kWantLineEnd 表示到行尾
        Operator op{Operator::None};
        char reg{0};
        std::size_t levels{1};
    };
    struct RepeatRecord {
        std::vector<KeyEvent> keys;
        std::size_t count{1};
        bool has_count{false};
        std::optional<VisualRepeat> visual;
    };
    // 可视模式状态
    Position visual_anchor_{};
    bool visual_linewise_{false};
    std::optional<VisualRepeat> last_visual_;     // 上次可视操作的模式与大小（[count]v 重用它）
    std::optional<VisualRepeat> command_visual_;  // 当前命令是可视操作时记下它，供 . 使用
    bool skip_command_key_{false};
    bool pending_visual_replay_{false}; // 正在执行 . 重放的可视操作（不重新记录）
    std::optional<RepeatRecord> repeat_;
    std::vector<KeyEvent> command_keys_;  // 正在进行的命令已经输入的按键
    std::size_t command_version_{0};     // 命令开始时 Buffer 的版本号
    std::vector<std::string> command_lines_; // 可重复命令执行前的文本：净变化为零时不更新 . 记录
    bool command_repeatable_{false};
    std::size_t command_count_{1};
    bool command_has_count_{false};
    std::deque<KeyEvent> pending_keys_;  // 待执行的重放按键（. 与宏），先进先出
    std::string message_; //底部的提示或错误信息
    bool running_{true}; //设为false后结束主循环
    bool failed_{false}; // 最近一条命令失败（Vim 会响铃）；宏回放遇到失败要中止
    // 宏
    static constexpr std::size_t kMaxPendingKeys = 10'000'000;
    char recording_register_{0}; // 正在录制的寄存器；0 表示没有录制
    std::string recording_;      // 已录制的按键（编码后的文本）
    char last_recorded_{0};      // Q 回放的寄存器
    char last_executed_{0};      // @@ 回放的寄存器
    // 行号选项（:set nu / rnu），默认都关闭
    bool number_{false};
    bool relative_number_{false};
};

} // namespace sjtu

#endif // MINIVIM_EDITOR_HPP
