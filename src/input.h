// input.h —— 键鼠输入采集与统一输入状态
//
// 设计要点：
//  1. 真实键盘（glfwGetKey）与 Agent 虚拟输入（gctl input）写入**同一个 State**，
//     因此沙箱里没有焦点、SendInput 不可用时，仍可用控制通道完整验证移动逻辑。
//  2. 鼠标视角走 GLFW_CURSOR_DISABLED 的原始增量，Tab 切换捕获状态
//     （不捕获时才能拖动窗口标题栏）。
//  3. 所有回调都在主线程注册与触发，渲染线程不碰输入。
#pragma once

#include <GLFW/glfw3.h>

#include <cmath>
#include <chrono>
#include <cstring>
#include <string>

namespace input {

// 统一输入状态：真实键盘与虚拟按键的并集
struct State {
    bool forward = false;   // W
    bool back = false;      // S
    bool left = false;      // A
    bool right = false;     // D
    bool up = false;        // Space
    bool down = false;      // Shift
    bool fast = false;      // Ctrl：加速

    // 本帧累计鼠标位移（已被视角灵敏度处理前的原始像素增量）
    float mouseDx = 0.0f;
    float mouseDy = 0.0f;
};

// ---------------- 控制器 ----------------
class Controller {
public:
    // 绑定窗口并注册回调
    void attach(GLFWwindow* window) {
        window_ = window;
        glfwSetWindowUserPointer(window, this);

        glfwSetKeyCallback(window, &Controller::onKey);
        glfwSetCharCallback(window, &Controller::onChar);
        glfwSetCursorPosCallback(window, &Controller::onCursor);
        glfwSetMouseButtonCallback(window, &Controller::onMouseButton);
        glfwSetWindowFocusCallback(window, &Controller::onFocus);
        glfwSetScrollCallback(window, &Controller::onScroll);

        // 启动时一律不捕获鼠标、不抢焦点。
        // 之前按「有焦点就捕获」会让程序一启动就把光标锁进窗口、强行把鼠标拽过去，
        // 这对用户是侵入性的。改为必须由用户点击窗口后才进入捕获状态。
        setCapture(false);
    }

    // 每帧调用：取走鼠标增量并清零
    void pump() {
        virtualDx_ += pendingDx_;
        virtualDy_ += pendingDy_;
        pendingDx_ = 0.0f;
        pendingDy_ = 0.0f;
    }

    // 合成当前输入状态（真实键盘 OR 虚拟按键）
    State state() const {
        State s;
        if (window_) {
            s.forward = glfwGetKey(window_, GLFW_KEY_W) == GLFW_PRESS;
            s.back    = glfwGetKey(window_, GLFW_KEY_S) == GLFW_PRESS;
            s.left    = glfwGetKey(window_, GLFW_KEY_A) == GLFW_PRESS;
            s.right   = glfwGetKey(window_, GLFW_KEY_D) == GLFW_PRESS;
            s.up      = glfwGetKey(window_, GLFW_KEY_SPACE) == GLFW_PRESS;
            s.down    = (glfwGetKey(window_, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
                         glfwGetKey(window_, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS);
            s.fast    = (glfwGetKey(window_, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
                         glfwGetKey(window_, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS);
        }
        // 虚拟按键叠加
        s.forward = s.forward || vForward_;
        s.back    = s.back    || vBack_;
        s.left    = s.left    || vLeft_;
        s.right   = s.right   || vRight_;
        s.up      = s.up      || vUp_;
        s.down    = s.down    || vDown_;
        s.fast    = s.fast    || vFast_;

        s.mouseDx = virtualDx_;
        s.mouseDy = virtualDy_;
        return s;
    }

    // 消费掉鼠标增量（调用后归零）
    void consumeMouse() { virtualDx_ = 0.0f; virtualDy_ = 0.0f; }

    // 取走本帧的鼠标事件统计并清零（--record 每帧调一次）
    struct MouseStats { long long events; float pixels; float maxDx; double cbMs; };
    MouseStats takeMouseStats() {
        MouseStats s{ mouseEvents_, mousePixels_, mouseMaxDx_, mouseCbMs_ };
        mouseEvents_ = 0;
        mousePixels_ = 0.0f;
        mouseMaxDx_ = 0.0f;
        mouseCbMs_ = 0.0;
        return s;
    }

    // ---------------- Agent 虚拟输入 ----------------
    // 支持 W/A/S/D/SPACE/SHIFT/CTRL，也接受 UP/DOWN/LEFT/RIGHT 别名
    bool setVirtualKey(const std::string& nameIn, bool down) {
        std::string k = nameIn;
        for (char& c : k) c = (char)std::toupper((unsigned char)c);

        if (k == "W" || k == "FORWARD")       { vForward_ = down; return true; }
        if (k == "S" || k == "BACK")          { vBack_    = down; return true; }
        if (k == "A" || k == "LEFT")          { vLeft_    = down; return true; }
        if (k == "D" || k == "RIGHT")         { vRight_   = down; return true; }
        if (k == "SPACE" || k == "UP")        { vUp_      = down; return true; }
        if (k == "SHIFT" || k == "DOWN")      { vDown_    = down; return true; }
        if (k == "CTRL" || k == "CONTROL" || k == "FAST") { vFast_ = down; return true; }
        return false;
    }

    void clearVirtualKeys() {
        vForward_ = vBack_ = vLeft_ = vRight_ = vUp_ = vDown_ = vFast_ = false;
    }

    // 虚拟鼠标增量（等价于移动鼠标）
    void addVirtualMouse(float dx, float dy) {
        pendingDx_ += dx;
        pendingDy_ += dy;
    }

    // 鼠标捕获状态
    bool captured() const { return captured_; }

    void setCapture(bool on) {
        if (!window_) return;
        captured_ = on;
        if (!on) digHeld_ = false;   // 释放捕获时松手：不再继续挖
        glfwSetInputMode(window_, GLFW_CURSOR,
                         on ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);

        // --rawmouse：试试原始输入。
        //
        // 非 raw 模式下，GLFW 每收到一次 WM_MOUSEMOVE 都要 SetCursorPos
        // 把光标拽回窗口中心（否则光标会跑出窗口），那是同步系统调用。
        // 高轮询率鼠标每 1ms 报一次事件，就等于每次付一次系统调用——
        // 实测每个事件固定 2.1ms，积压只增不减。
        //
        // raw 模式走 WM_INPUT，不经桌面光标，也就没有重定心这一步。
        //
        // 默认关闭：先用 --rawmouse 做 A/B，拿到数据再决定是否设为默认。
        if (on && rawSupported_) {
            glfwSetInputMode(window_, GLFW_RAW_MOUSE_MOTION,
                             rawEnabled_ ? GLFW_TRUE : GLFW_FALSE);
        }
        firstMouse_ = true;   // 切换后重置，避免跳变
    }

    // --rawmouse：查询并启用原始鼠标输入（须在 setCapture 之前调）
    // 返回 false 表示驱动/平台不支持，调用方应打日志说明。
    bool enableRawMouseMotion() {
        if (!window_) return false;
        rawSupported_ = glfwRawMouseMotionSupported() == GLFW_TRUE;
        rawEnabled_ = rawSupported_;
        return rawSupported_;
    }

    void toggleCapture() { setCapture(!captured_); }

    // 请求退出（ESC 未捕获时触发）
    bool quitRequested() const { return quitRequested_; }
    void clearQuit() { quitRequested_ = false; }

private:
    // 把 GLFW 键码映射到按键名（大写）。gctl 注入与真机按键共用这套映射。
    static const char* keyName(int key) {
        switch (key) {
        case GLFW_KEY_SPACE:    return "SPACE";
        case GLFW_KEY_TAB:      return "TAB";
        case GLFW_KEY_ENTER:    case GLFW_KEY_KP_ENTER: return "ENTER";
        case GLFW_KEY_ESCAPE:   return "ESC";
        case GLFW_KEY_BACKSPACE:return "BACKSPACE";
        case GLFW_KEY_UP:       return "UP";
        case GLFW_KEY_DOWN:     return "DOWN";
        case GLFW_KEY_LEFT:     return "LEFT";
        case GLFW_KEY_RIGHT:    return "RIGHT";
        case GLFW_KEY_MINUS:    case GLFW_KEY_KP_SUBTRACT: return "MINUS";
        case GLFW_KEY_EQUAL:    case GLFW_KEY_KP_ADD:      return "EQUAL";
        case GLFW_KEY_0:        case GLFW_KEY_KP_0:        return "0";
        case GLFW_KEY_F:        return "F";
        case GLFW_KEY_G:        return "G";
        case GLFW_KEY_E:        return "E";
        case GLFW_KEY_M:        return "M";
        case GLFW_KEY_N:        return "N";
        case GLFW_KEY_C:        return "C";
        case GLFW_KEY_R:        return "R";
        case GLFW_KEY_D:        return "D";
        case GLFW_KEY_W:        return "W";
        case GLFW_KEY_A:        return "A";
        case GLFW_KEY_S:        return "S";
        default:
            if (key >= GLFW_KEY_1 && key <= GLFW_KEY_9) {
                // 数字键连续，用静态缓冲拼出 "1".."9"
                static thread_local char buf[2];
                buf[0] = (char)('1' + (key - GLFW_KEY_1));
                buf[1] = 0;
                return buf;
            }
            return nullptr;
        }
    }

    // 按键按下时的动作。真机 onKey 与 gctl 注入都调它，
    // 保证「按键绑定」这件事只有一份实现——模拟按键能真正验证绑定。
    void applyKeyPress(const char* name) {
        if (!name) return;
        const std::string k = [&]{
            std::string s = name;
            for (char& c : s) c = (char)std::toupper((unsigned char)c);
            return s;
        }();

        if (k == "TAB") {
            toggleCapture();
        } else if (k == "F") {
            flyToggle_ = true;
        } else if (k == "SPACE") {
            jumpRequest_ = true;
        } else if (k == "MINUS") {
            speedDelta_ = -1;
        } else if (k == "EQUAL") {
            speedDelta_ = +1;
        } else if (k == "0") {
            speedReset_ = true;
        } else if (k == "E" && !textInput_) {
            // 背包开关（E）。输入名字时 E 是名字字符，不收。
            inventoryToggle_ = true;
        } else if (k == "G") {
            hudToggle_ = true;
        } else if (k == "M") {
            muteToggle_ = true;
        } else if (k == "N") {
            ambientToggle_ = true;
        } else if (k.size() == 1 && k[0] >= '1' && k[0] <= '9') {
            hotbarSelect_ = k[0] - '1';
        } else if (k == "ESC") {
            ++menuToggle_;
            setCapture(false);
        } else if (k == "UP") {
            ++menuUp_;
        } else if (k == "DOWN") {
            ++menuDown_;
        } else if (k == "LEFT") {
            ++menuLeft_;
        } else if (k == "RIGHT") {
            ++menuRight_;
        } else if (k == "ENTER") {
            ++menuConfirm_;
        } else if (k == "BACKSPACE" && textInput_) {
            backspaceText();
        } else if ((k == "N" || k == "C" || k == "R" || k == "D") && !textInput_) {
            // 世界管理快捷键（新建/复制/重命名/删除）。
            // 输入名字时不收：那时 N/C/R/D 是名字的字符。
            menuChars_.push_back(k[0]);
            // R 同时作为「死亡后重生」的按键。只在死亡时由主循环消费；
            // 平时主循环也会每帧取走并丢弃，不会积压到下次死亡。
            if (k == "R") respawnRequest_ = true;
        }
        // W/A/S/D/SHIFT/CTRL 走虚拟键状态，不是按下沿：
        // 真机由 onKey 之外的轮询处理，gctl 用 setVirtualKey 驱动。
    }

    // 供 gctl 注入按键：走与真机完全相同的应用路径
    bool injectKeyImpl(const std::string& name) {
        // 先查是不是虚拟键（W/A/S/D/SPACE/SHIFT/CTRL）
        // 这些没有「按下沿」，注入 press/release 才是有意义的
        const std::string up = [&]{
            std::string s = name;
            for (char& c : s) c = (char)std::toupper((unsigned char)c);
            return s;
        }();
        if (up == "SHIFT" || up == "CTRL" || up == "CONTROL" || up == "FAST") {
            setVirtualKey(up, true);
            return true;
        }
        const char* known = keyNameFromString(up);
        if (!known) return false;
        applyKeyPress(known);
        return true;
    }

    // 把字符串键名转成规范名（复用 keyName 的映射表，
    // 用一个假 GLFW 键码反查太绕，这里直接列字符串）
    static const char* keyNameFromString(const std::string& s) {
        static const char* kNames[] = {
            "SPACE","TAB","ENTER","ESC","BACKSPACE","UP","DOWN","LEFT","RIGHT",
            "MINUS","EQUAL","0","F","G","M","N","C","R","D","E","W","A","S",
            "1","2","3","4","5","6","7","8","9",
        };
        for (const char* n : kNames) if (s == n) return n;
        return nullptr;
    }

    static void onKey(GLFWwindow* w, int key, int, int action, int) {
        auto* self = static_cast<Controller*>(glfwGetWindowUserPointer(w));
        if (!self) return;
        if (action == GLFW_PRESS) {
            self->applyKeyPress(keyName(key));
        }
    }

    // GLFW 字符回调：只在文本输入态收字符。
    // 必须单独注册 char 回调——key 回调给的是键码，
    // 无法正确处理 Shift、大小写与中文输入法。
    static void onChar(GLFWwindow* w, unsigned int codepoint) {
        auto* self = static_cast<Controller*>(glfwGetWindowUserPointer(w));
        if (!self) return;
        self->appendTextChar(codepoint);
    }

    static void onCursor(GLFWwindow* w, double x, double y) {
        auto* self = static_cast<Controller*>(glfwGetWindowUserPointer(w));
        if (!self || !self->captured_) return;

        // 只在窗口真正获得焦点时才采纳鼠标增量。
        // 原因：GLFW_CURSOR_DISABLED 下若窗口失焦（或被沙箱置于后台），
        // 光标位置会被反复重置，产生巨大的 dx/dy 跳变，把视角瞬间推到 ±89° 极限。
        if (glfwGetWindowAttrib(w, GLFW_FOCUSED) == 0) return;

        // 计时：这一段是「我们自己的回调」的成本。
        // 帧时里 pollMs 占了大头，但 pollMs 包含 GLFW/Win32 的内部处理，
        // 不拆开就分不清该改我们的代码还是该换输入模式。
        const auto tCbStart = std::chrono::steady_clock::now();

        if (self->firstMouse_) {
            self->lastX_ = x;
            self->lastY_ = y;
            self->firstMouse_ = false;
            return;
        }
        const double dx = x - self->lastX_;
        const double dy = y - self->lastY_;
        self->lastX_ = x;
        self->lastY_ = y;

        // 单帧增量过大视为异常跳变（如光标被系统重置），丢弃这一帧
        if (std::fabs(dx) > 200.0 || std::fabs(dy) > 200.0) {
            self->mouseCbMs_ += std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - tCbStart).count();
            return;
        }

        self->pendingDx_ += (float)dx;
        self->pendingDy_ += (float)dy;
        // 归因用的计数器：甩鼠标快不快，差别就在「每帧进来多少次回调、
        // 每次的 dx 有多大」。只记数不改行为。
        ++self->mouseEvents_;
        self->mousePixels_ += (float)(std::fabs(dx) + std::fabs(dy));
        if (std::fabs(dx) > self->mouseMaxDx_) self->mouseMaxDx_ = (float)std::fabs(dx);

        self->mouseCbMs_ += std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - tCbStart).count();
    }

    // 失焦时自动释放鼠标捕获，重新聚焦时不自动捕获（由用户点左键或 Tab）
    static void onFocus(GLFWwindow* w, int focused) {
        auto* self = static_cast<Controller*>(glfwGetWindowUserPointer(w));
        if (!self) return;
        if (!focused && self->captured_) {
            glfwSetInputMode(w, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
            self->captured_ = false;
            self->digHeld_ = false;   // 失焦同样视为松手
        }
        self->firstMouse_ = true;
    }

    // 滚轮 -> 物品栏滚动。只在鼠标被捕获时生效，
    // 否则用户想用滚轮滚窗口/别的界面时会被物品栏吃掉。
    static void onScroll(GLFWwindow* w, double, double yoffset) {
        auto* self = static_cast<Controller*>(glfwGetWindowUserPointer(w));
        if (!self || !self->captured_) return;
        if (yoffset == 0.0) return;
        // 向上滚（yoffset > 0）选中前一格，向下滚选中后一格
        self->scrollDelta_ += (yoffset > 0.0) ? -1 : +1;
    }

    static void onMouseButton(GLFWwindow* w, int button, int action, int) {
        auto* self = static_cast<Controller*>(glfwGetWindowUserPointer(w));
        if (!self) return;

        // 菜单打开时，光标是可见的（GLFW_CURSOR_NORMAL），点击应该选中菜单项，
        // 不是挖方块。所以菜单态下单独计数，不进 digClicks_。
        //
        // 注意位置判断在上一段的 !captured_ 分支之后：菜单打开时
        // 鼠标必然未捕获，会先走上面那个 return。所以这里要放在
        // captured_ 检查**之前**，否则菜单点击永远走不到。
        if (self->menuOpen_) {
            if (button == GLFW_MOUSE_BUTTON_LEFT && action == GLFW_PRESS) {
                ++self->menuClicks_;
            } else if (button == GLFW_MOUSE_BUTTON_RIGHT && action == GLFW_PRESS) {
                ++self->menuRightClicks_;
            }
            return;
        }

        // 未捕获时左键点击画面 -> 重新捕获（常见 FPS 交互），
        // 这一次点击只用于捕获，不再当作挖掘指令。
        //
        // 菜单打开时不这么做：菜单里点左键是想选中菜单项，
        // 如果这里把鼠标重新捕获住，光标就消失、菜单也没法点了。
        if (!self->captured_) {
            if (!self->menuOpen_ && button == GLFW_MOUSE_BUTTON_LEFT
                && action == GLFW_PRESS) {
                self->setCapture(true);
            }
            return;
        }

        if (action != GLFW_PRESS && action != GLFW_RELEASE) return;
        if (button == GLFW_MOUSE_BUTTON_LEFT) {
            self->digHeld_ = (action == GLFW_PRESS);
            if (action == GLFW_PRESS) ++self->digClicks_;      // 左键：挖
        } else if (button == GLFW_MOUSE_BUTTON_RIGHT) {
            if (action == GLFW_PRESS) ++self->placeClicks_;    // 右键：放
        }
    }

public:
    // 取走本帧累计的点击次数（取完归零）
    int takeDigClicks() {
        const int n = digClicks_;
        digClicks_ = 0;
        return n;
    }
    int takePlaceClicks() {
        const int n = placeClicks_;
        placeClicks_ = 0;
        return n;
    }

    // 供 Agent 模拟点击（等价于按一次左/右键）
    void queueDigClick()   { ++digClicks_; }
    void queuePlaceClick() { ++placeClicks_; }

    // 左键是否按住（挖掘进度用）。按下/松开由真实鼠标事件驱动，
    // 菜单打开、释放捕获、失焦时一律复位，避免松手后还继续挖。
    bool digHeld() const { return digHeld_; }
    void setDigHeld(bool v) { digHeld_ = v; }

    // 飞行模式切换（F 键或 Agent 命令触发，取走即清零）
    bool takeFlyToggle() {
        const bool v = flyToggle_;
        flyToggle_ = false;
        return v;
    }
    void requestFlyToggle() { flyToggle_ = true; }

    // 跳跃请求（Space 按下沿，取走即清零）
    bool takeJumpRequest() {
        const bool v = jumpRequest_;
        jumpRequest_ = false;
        return v;
    }
    void requestJump() { jumpRequest_ = true; }

    // 重生请求（R 键的按下沿，取走即清零）
    bool takeRespawnRequest() {
        const bool v = respawnRequest_;
        respawnRequest_ = false;
        return v;
    }
    void requestRespawn() { respawnRequest_ = true; }

    // 速度倍率调整（- / = / 0 的按下沿）。
    // 返回 -1 表示减半、+1 表示加倍、0 表示无操作。
    // 用「按下沿」而不是「按住」，否则按住不放会每帧都乘一次。
    int takeSpeedDelta() {
        const int v = speedDelta_;
        speedDelta_ = 0;
        return v;
    }

    // ---------------- 菜单输入 ----------------
    // 菜单的按键与游戏分开取用：菜单打开时主循环只读这几个，
    // 不读上面的移动/跳跃/挖放，两边不会互相干扰。
    struct MenuInput {
        // 上下左右用「次数」而不是 bool：同一帧内连按两次（键盘重复、
        // 或 gctl 一次注入多次）如果折叠成 bool，两次就只算一次。
        // 实测 menu key=down count=2 只移动一格，就是这里折叠掉的。
        int  toggle = 0;     // ESC：开/关菜单
        int  up = 0;
        int  down = 0;
        int  left = 0;
        int  right = 0;
        int  confirm = 0;    // 回车
        bool any() const {
            return toggle || up || down || left || right || confirm;
        }
    };

    // ---------------- 文本输入（新建 / 重命名世界） ----------------
    // 用 GLFW 的 char 回调而不是 key 回调：char 给出的就是最终字符，
    // 自动处理了大小写、Shift、输入法与键盘布局。key 回调只能给键码，
    // 要自己拼 ASCII、中文输入法下完全没辙。
    //
    // 只有 setTextInput(true) 期间字符才进缓冲；平时玩家正常游玩时
    // 打字不会污染这个缓冲。
    void setTextInput(bool on) {
        textInput_ = on;
        if (on) textBuf_.clear();
    }
    bool textInputActive() const { return textInput_; }

    // 取走本帧输入的字符串，并清空缓冲
    std::string takeText() {
        std::string s = textBuf_;
        textBuf_.clear();
        return s;
    }
    // 只看当前输入，不清空（菜单每帧要把输入框画出来）
    const std::string& text() const { return textBuf_; }

    // 由主循环在「正在输入」时调用：把字符追加进缓冲。
    // 长度上限 64，与 game::validWorldName 一致。
    void appendTextChar(unsigned int codepoint) {
        if (!textInput_) return;
        // 只要可打印 ASCII 与 UTF-8 多字节（游戏世界名允许中文）。
        // 控制字符（< 0x20）与 DEL 不收。
        if (codepoint < 0x20 || codepoint == 0x7f) return;
        if (textBuf_.size() >= 64) return;

        if (codepoint < 0x80) {
            textBuf_.push_back((char)codepoint);
        } else if (codepoint < 0x800) {
            textBuf_.push_back((char)(0xC0 | (codepoint >> 6)));
            textBuf_.push_back((char)(0x80 | (codepoint & 0x3F)));
        } else if (codepoint < 0x10000) {
            textBuf_.push_back((char)(0xE0 | (codepoint >> 12)));
            textBuf_.push_back((char)(0x80 | ((codepoint >> 6) & 0x3F)));
            textBuf_.push_back((char)(0x80 | (codepoint & 0x3F)));
        } else {
            textBuf_.push_back((char)(0xF0 | (codepoint >> 18)));
            textBuf_.push_back((char)(0x80 | ((codepoint >> 12) & 0x3F)));
            textBuf_.push_back((char)(0x80 | ((codepoint >> 6) & 0x3F)));
            textBuf_.push_back((char)(0x80 | (codepoint & 0x3F)));
        }
    }
    void backspaceText() {
        if (!textInput_ || textBuf_.empty()) return;
        // 按 UTF-8 字符退格，而不是按字节：中文一个字占 3 字节，
        // 退一格要退掉全部 3 字节，否则会留下残缺字节。
        size_t n = textBuf_.size() - 1;
        while (n > 0 && ((unsigned char)textBuf_[n] & 0xC0) == 0x80) --n;
        textBuf_.resize(n);
    }

    // gctl 注入按键的公开入口（内部走 applyKeyPress，与真机同一路径）
    bool injectKey(const std::string& name) { return injectKeyImpl(name); }

    // 取走一个世界管理快捷键；没有时返回 0。
    // 供选档循环消费 N/C/R/D。
    char takeMenuChar() {
        if (menuChars_.empty()) return 0;
        const char c = menuChars_.front();
        menuChars_.erase(menuChars_.begin());
        return c;
    }
    void requestMenuChar(char c) {
        // 文本输入态下不收快捷键（那时 N/C/R/D 是名字的字符）
        if (textInput_) return;
        menuChars_.push_back(c);
    }
    // 直接设置输入框内容（gctl menu key=text value=... 用）
    void setText(const std::string& s) {
        if (!textInput_) return;
        textBuf_ = s;
        if (textBuf_.size() > 64) textBuf_.resize(64);
    }

    /// 由主循环设置：菜单是否打开。
    /// 唯一作用是拦住「未捕获时点左键自动重新捕获」，
    /// 否则菜单里一点鼠标光标就被抓走了。
    // 菜单打开时，左键点击**不**计入挖/放，而是单独记一次「菜单点击」。
    // 位置在这里现取：主循环处理菜单时读一次就够，不必每帧轮询。
    //
    // 为什么不在回调里存坐标：菜单的命中矩形由渲染线程发布，
    // 主线程处理输入时才知道点到了哪一行；回调里存坐标等于把
    // 「取位置」和「用位置」拆到两个时刻，中间还隔着一次队列消费，
    // 一旦同一帧有多次点击就对不上号了。这里只记次数，位置用当时的。
    void setMenuOpen(bool v) { menuOpen_ = v; if (v) digHeld_ = false; }

    // 菜单中的左键按下次数（取走即清零）
    int takeMenuClicks() {
        const int n = menuClicks_;
        menuClicks_ = 0;
        return n;
    }
    // 菜单中的右键按下次数（取走即清零）。背包里右键 = 拿一半 / 放一个。
    int takeMenuRightClicks() {
        const int n = menuRightClicks_;
        menuRightClicks_ = 0;
        return n;
    }
    // 当前光标位置（窗口坐标，左上原点，y 向下）。
    // 用 glfwGetCursorPos 现取而不是缓存：菜单打开时光标是可见的
    // （GLFW_CURSOR_NORMAL），位置由系统维护，直接问系统最准。
    //
    // 虚拟光标优先：自动化时窗口往往没有焦点，glfwSetCursorPos 会被
    // 系统忽略（实测注入到 (1023,471) 后读到的是真实鼠标的 (2320,528)，
    // 三个不同的注入点读到同一个值——这就是"写没生效"的典型特征）。
    // 有虚拟光标时用它，等价于"我们已经把光标放在了这里"。
    void cursorPos(double& x, double& y) const {
        if (virtualCursor_) {
            x = virtualCursorX_;
            y = virtualCursorY_;
            return;
        }
        glfwGetCursorPos(window_, &x, &y);
    }

    // ---- 自动化测试用：模拟「把鼠标移到某处再点一下」 ----
    //
    // 走真实路径而不是绕过它：位置进 cursorPos()，点击进 takeMenuClicks()，
    // 命中测试与分发逻辑一个都不跳过。测的是「命中测试 + 光标读取 +
    // 点击分发」整条链。
    //
    // 为什么用虚拟光标而不是 glfwSetCursorPos：
    //   窗口无焦点时 setCursorPos 会被系统丢弃，读回来还是真实鼠标位置。
    //   那样测出来的 hoverRow 永远是 -1，等于什么都没测到。
    //   真实 OS 光标这条路只能在有人真的看着窗口时才能验，
    //   在自动化里换成"直接设定光标位置"，覆盖面少一层但链路完整。
    void injectMenuClickAt(double x, double y) {
        virtualCursor_ = true;
        virtualCursorX_ = x;
        virtualCursorY_ = y;
        ++menuClicks_;
    }
    // 同上，但注入右键（背包里拿一半/放一个）
    void injectMenuRightClickAt(double x, double y) {
        virtualCursor_ = true;
        virtualCursorX_ = x;
        virtualCursorY_ = y;
        ++menuRightClicks_;
    }

    MenuInput takeMenuInput() {
        MenuInput m;
        m.toggle  = menuToggle_;  menuToggle_ = false;
        m.up      = menuUp_;      menuUp_ = false;
        m.down    = menuDown_;    menuDown_ = false;
        m.left    = menuLeft_;    menuLeft_ = false;
        m.right   = menuRight_;   menuRight_ = false;
        m.confirm = menuConfirm_; menuConfirm_ = false;
        return m;
    }

    // 供 gctl 模拟菜单按键（自动化测试用）。累加而不是置位：
    // 一次注入 count=N 会在同一帧内加 N 次，主循环逐个消费。
    void requestMenuToggle()  { ++menuToggle_; }
    void requestMenuUp()      { ++menuUp_; }
    void requestMenuDown()    { ++menuDown_; }
    void requestMenuLeft()    { ++menuLeft_; }
    void requestMenuRight()   { ++menuRight_; }
    void requestMenuConfirm() { ++menuConfirm_; }
    // 恢复默认速度请求（0 键）
    bool takeSpeedReset() {
        const bool v = speedReset_;
        speedReset_ = false;
        return v;
    }
    // 供 Agent 模拟（等价于按一次对应键）
    void requestSpeedDelta(int d) { speedDelta_ = d; }
    void requestSpeedReset() { speedReset_ = true; }

    // 背包开关（E 键的按下沿，取走即清零）
    bool takeInventoryToggle() {
        const bool v = inventoryToggle_;
        inventoryToggle_ = false;
        return v;
    }
    void requestInventoryToggle() { inventoryToggle_ = true; }

    // HUD 显示开关（G 键的按下沿）
    bool takeHudToggle() {        const bool v = hudToggle_;
        hudToggle_ = false;
        return v;
    }
    void requestHudToggle() { hudToggle_ = true; }

    // 静音开关（M 键的按下沿）
    bool takeMuteToggle() {
        const bool v = muteToggle_;
        muteToggle_ = false;
        return v;
    }
    void requestMuteToggle() { muteToggle_ = true; }

    bool takeAmbientToggle() {
        const bool v = ambientToggle_;
        ambientToggle_ = false;
        return v;
    }
    void requestAmbientToggle() { ambientToggle_ = true; }

    // 物品栏选中变化（数字键 1-9 / 滚轮）。
    //
    // 两种语义必须分开表达，不能挤进一个 int：
    //   - 数字键 = 「选中第 N 格」（绝对定位）
    //   - 滚轮   = 「相对滚动 d 格」（增量）
    // 如果混用一个返回值，调用方无法区分「选中第 3 格」和「滚动 3 格」。
    struct HotbarInput {
        int  select = -1;   // >=0 表示数字键选中该槽位；-1 表示无
        int  scroll = 0;    // 非 0 表示滚轮累计增量（可能 >1 或 <0）
        bool any() const { return select >= 0 || scroll != 0; }
    };

    // 取走本帧的物品栏输入。数字键优先于滚轮（同一帧两者都有时丢弃滚轮，
    // 因为「明确指定」比「相对滚动」更符合意图）。
    HotbarInput takeHotbarInput() {
        HotbarInput out;
        if (hotbarSelect_ >= 0) {
            out.select = hotbarSelect_;
            hotbarSelect_ = -1;
            scrollDelta_ = 0;          // 数字键已覆盖，丢弃滚轮累积
        } else if (scrollDelta_ != 0) {
            out.scroll = scrollDelta_;
            scrollDelta_ = 0;
        }
        return out;
    }
    // 供 Agent 模拟
    void requestHotbarSelect(int i) { hotbarSelect_ = i; }
    void requestHotbarScroll(int d) { scrollDelta_ += d; }

private:
    GLFWwindow* window_ = nullptr;

    bool captured_ = false;
    bool firstMouse_ = true;
    double lastX_ = 0.0, lastY_ = 0.0;
    bool hudToggle_ = false;
    bool muteToggle_ = false;
    bool ambientToggle_ = false;
    bool inventoryToggle_ = false;

    int digClicks_ = 0;
    int placeClicks_ = 0;
    bool digHeld_ = false;       // 左键按住（挖掘进度）
    bool flyToggle_ = false;
    bool jumpRequest_ = false;
    bool respawnRequest_ = false;
    int  speedDelta_ = 0;        // -1 减半 / +1 加倍 / 0 无操作
    bool speedReset_ = false;    // 恢复默认速度

    int hotbarSelect_ = -1;      // 数字键选中的槽位；-1 = 无
    int scrollDelta_ = 0;        // 滚轮累计增量

    // 菜单按键（按下沿）。用计数而非 bool：同一帧内连按两次不能折叠成一次。
    int menuToggle_  = 0;
    int menuUp_      = 0;
    int menuDown_    = 0;
    int menuLeft_    = 0;
    int menuRight_   = 0;
    int menuConfirm_ = 0;

    // 文本输入态：新建 / 重命名世界时为 true
    bool textInput_ = false;
    std::string textBuf_;
    // 世界管理快捷键队列（N/C/R/D）。用队列而不是 bool：
    // 同一帧按多个键不该被折叠。
    std::vector<char> menuChars_;

    // 菜单是否打开。只影响「点击画面自动重新捕获」这一条：
    // 菜单开着时点左键不应该把鼠标捕获走。
    bool menuOpen_ = false;
    int  menuClicks_ = 0;      // 菜单态左键按下次数（与 digClicks_ 分开）
    int  menuRightClicks_ = 0; // 菜单态右键按下次数（背包拿一半/放一个）

    // 虚拟光标：仅自动化用。为 true 时 cursorPos() 返回它而不是问系统。
    // 为什么需要：窗口无焦点时 glfwSetCursorPos 被系统丢弃，
    // 注入的坐标读不回来，命中测试永远拿到真实鼠标位置（→ hoverRow=-1）。
    bool   virtualCursor_ = false;
    double virtualCursorX_ = 0.0;
    double virtualCursorY_ = 0.0;

    float pendingDx_ = 0.0f, pendingDy_ = 0.0f;
    float virtualDx_ = 0.0f, virtualDy_ = 0.0f;

    // 鼠标事件统计（--record 归因用，不影响输入行为）
    long long mouseEvents_ = 0;
    float mousePixels_ = 0.0f;
    float mouseMaxDx_ = 0.0f;
    // 我们自己 onCursor 回调内耗费的总毫秒。与 pollMs 一比就能知道
    // 那 2.1ms/事件是花在我们代码里，还是花在 GLFW/Win32 内部。
    double mouseCbMs_ = 0.0;

    bool vForward_ = false, vBack_ = false, vLeft_ = false, vRight_ = false;
    bool vUp_ = false, vDown_ = false, vFast_ = false;

    bool quitRequested_ = false;

    // 原始鼠标输入（--rawmouse）
    bool rawSupported_ = false;
    bool rawEnabled_ = false;
};

} // namespace input
