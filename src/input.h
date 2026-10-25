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
        glfwSetCursorPosCallback(window, &Controller::onCursor);
        glfwSetMouseButtonCallback(window, &Controller::onMouseButton);
        glfwSetWindowFocusCallback(window, &Controller::onFocus);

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
        glfwSetInputMode(window_, GLFW_CURSOR,
                         on ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
        firstMouse_ = true;   // 切换后重置，避免跳变
    }

    void toggleCapture() { setCapture(!captured_); }

    // 请求退出（ESC 未捕获时触发）
    bool quitRequested() const { return quitRequested_; }
    void clearQuit() { quitRequested_ = false; }

private:
    static void onKey(GLFWwindow* w, int key, int, int action, int) {
        auto* self = static_cast<Controller*>(glfwGetWindowUserPointer(w));
        if (!self) return;

        if (action == GLFW_PRESS) {
            if (key == GLFW_KEY_TAB) {
                self->toggleCapture();
            } else if (key == GLFW_KEY_F) {
                self->flyToggle_ = true;      // 主循环取走并切换飞行模式
            } else if (key == GLFW_KEY_SPACE) {
                self->jumpRequest_ = true;    // 按下沿触发一次跳跃
            } else if (key == GLFW_KEY_MINUS || key == GLFW_KEY_KP_SUBTRACT) {
                self->speedDelta_ = -1;       // 速度 ×0.5
            } else if (key == GLFW_KEY_EQUAL || key == GLFW_KEY_KP_ADD) {
                self->speedDelta_ = +1;       // 速度 ×2
            } else if (key == GLFW_KEY_0 || key == GLFW_KEY_KP_0) {
                self->speedReset_ = true;     // 恢复默认速度
            } else if (key == GLFW_KEY_G) {
                self->hudToggle_ = true;      // 显示 / 隐藏 HUD
            } else if (key == GLFW_KEY_ESCAPE) {
                if (self->captured_) {
                    self->setCapture(false);    // 先释放鼠标
                } else {
                    self->quitRequested_ = true; // 再按一次退出
                }
            }
        }
    }

    static void onCursor(GLFWwindow* w, double x, double y) {
        auto* self = static_cast<Controller*>(glfwGetWindowUserPointer(w));
        if (!self || !self->captured_) return;

        // 只在窗口真正获得焦点时才采纳鼠标增量。
        // 原因：GLFW_CURSOR_DISABLED 下若窗口失焦（或被沙箱置于后台），
        // 光标位置会被反复重置，产生巨大的 dx/dy 跳变，把视角瞬间推到 ±89° 极限。
        if (glfwGetWindowAttrib(w, GLFW_FOCUSED) == 0) return;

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
        if (std::fabs(dx) > 200.0 || std::fabs(dy) > 200.0) return;

        self->pendingDx_ += (float)dx;
        self->pendingDy_ += (float)dy;
    }

    // 失焦时自动释放鼠标捕获，重新聚焦时不自动捕获（由用户点左键或 Tab）
    static void onFocus(GLFWwindow* w, int focused) {
        auto* self = static_cast<Controller*>(glfwGetWindowUserPointer(w));
        if (!self) return;
        if (!focused && self->captured_) {
            glfwSetInputMode(w, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
            self->captured_ = false;
        }
        self->firstMouse_ = true;
    }

    static void onMouseButton(GLFWwindow* w, int button, int action, int) {
        auto* self = static_cast<Controller*>(glfwGetWindowUserPointer(w));
        if (!self) return;

        // 未捕获时左键点击画面 -> 重新捕获（常见 FPS 交互），
        // 这一次点击只用于捕获，不再当作挖掘指令。
        if (!self->captured_) {
            if (button == GLFW_MOUSE_BUTTON_LEFT && action == GLFW_PRESS) {
                self->setCapture(true);
            }
            return;
        }

        if (action != GLFW_PRESS) return;
        if (button == GLFW_MOUSE_BUTTON_LEFT) {
            ++self->digClicks_;      // 左键：挖
        } else if (button == GLFW_MOUSE_BUTTON_RIGHT) {
            ++self->placeClicks_;    // 右键：放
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

    // 速度倍率调整（- / = / 0 的按下沿）。
    // 返回 -1 表示减半、+1 表示加倍、0 表示无操作。
    // 用「按下沿」而不是「按住」，否则按住不放会每帧都乘一次。
    int takeSpeedDelta() {
        const int v = speedDelta_;
        speedDelta_ = 0;
        return v;
    }
    // 恢复默认速度请求（0 键）
    bool takeSpeedReset() {
        const bool v = speedReset_;
        speedReset_ = false;
        return v;
    }
    // 供 Agent 模拟（等价于按一次对应键）
    void requestSpeedDelta(int d) { speedDelta_ = d; }
    void requestSpeedReset() { speedReset_ = true; }

    // HUD 显示开关（G 键的按下沿）
    bool takeHudToggle() {
        const bool v = hudToggle_;
        hudToggle_ = false;
        return v;
    }
    void requestHudToggle() { hudToggle_ = true; }

private:
    GLFWwindow* window_ = nullptr;

    bool captured_ = false;
    bool firstMouse_ = true;
    double lastX_ = 0.0, lastY_ = 0.0;
    bool hudToggle_ = false;

    int digClicks_ = 0;
    int placeClicks_ = 0;
    bool flyToggle_ = false;
    bool jumpRequest_ = false;
    int  speedDelta_ = 0;        // -1 减半 / +1 加倍 / 0 无操作
    bool speedReset_ = false;    // 恢复默认速度

    float pendingDx_ = 0.0f, pendingDy_ = 0.0f;
    float virtualDx_ = 0.0f, virtualDy_ = 0.0f;

    bool vForward_ = false, vBack_ = false, vLeft_ = false, vRight_ = false;
    bool vUp_ = false, vDown_ = false, vFast_ = false;

    bool quitRequested_ = false;
};

} // namespace input
