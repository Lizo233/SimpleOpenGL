// menu.h —— 菜单状态机与设置项（纯数据 + 逻辑，不碰 GL / 窗口）
//
// 为什么单独抽一个头：
//   菜单的核心是「现在显示什么、光标在哪、按上下左右选中了什么」，
//   这些都是纯状态转换，跟怎么画完全无关。抽出来之后可以写自检，
//   不用开窗口就能验证「按 5 次下会停在哪」「设置项的取值范围对不对」。
//
// 三层结构：
//   Screen     当前在哪个界面（无 / 主菜单 / 选存档 / 设置）
//   Item       当前界面的第几项
//   MenuState  以上两者 + 需要传给游戏层的改动请求
//
// 设置项改完之后不直接生效，而是记在 pending 里，由主线程取走应用。
// 这样 menu.h 不需要知道 Renderer / WorldLoader / audio 的任何细节。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace game {

// ---------------- 界面 ----------------
enum class MenuScreen : uint8_t {
    None = 0,       // 菜单关闭，游戏正常运行
    Pause,          // ESC 打开的暂停菜单
    WorldSelect,    // 启动时的存档选择
    Settings,       // 设置面板
};

// ---------------- 设置项 ----------------
// 每一项是一个「可以用左右键改」的数值。
// 上下键换项，左右键改值，回车执行动作。
enum class SettingKind : uint8_t {
    Int,        // 整数（渲染距离、帧率上限）
    Float,      // 浮点（鼠标灵敏度、音量）
    Toggle,     // 开/关（静音、HUD、垂直同步）
    Action,     // 按下执行（返回上一级）
};

struct SettingDef {
    const char*   name = "";
    SettingKind   kind = SettingKind::Int;
    float         minV = 0.0f;
    float         maxV = 0.0f;
    float         step = 1.0f;
};

// 设置表的顺序就是界面上的显示顺序。
// 分组用 Action 项当小标题会打乱「回车执行」的语义，所以用 kind==Label 不合适；
// 这里改成在绘制时按 index 分段加标题，表本身保持纯数值项。
inline constexpr int kSettingCount = 9;

inline const SettingDef& settingAt(int i) {
    static const SettingDef kDefs[kSettingCount] = {
        { "渲染距离",   SettingKind::Int,     2.0f,  32.0f,  1.0f  },
        { "帧率上限",   SettingKind::Int,    30.0f, 360.0f, 30.0f  },
        { "鼠标灵敏度", SettingKind::Float,  0.01f,  1.00f, 0.01f },
        { "总音量",     SettingKind::Float,   0.0f,   1.0f,  0.05f },
        { "静音",       SettingKind::Toggle,  0.0f,   1.0f,  1.0f  },
        { "显示 HUD",   SettingKind::Toggle,  0.0f,   1.0f,  1.0f  },
        { "垂直同步",   SettingKind::Toggle,  0.0f,   1.0f,  1.0f  },
        { "回到主菜单", SettingKind::Action,  0.0f,   0.0f,  0.0f  },
        { "关闭菜单",   SettingKind::Action,  0.0f,   0.0f,  0.0f  },
    };
    if (i < 0 || i >= kSettingCount) return kDefs[kSettingCount - 1];
    return kDefs[i];
}

// 把值钳到该定义的范围内，并对齐到 step 的整数倍。
// 为什么要对齐：灵敏度 0.01 步进浮点累加会漂移成 0.0700001，
// 显示和存值都不好看，对齐之后是精确的 0.07。
inline float clampSetting(int i, float v) {
    const SettingDef& d = settingAt(i);
    if (d.kind == SettingKind::Toggle) return (v >= 0.5f) ? 1.0f : 0.0f;
    if (v < d.minV) v = d.minV;
    if (v > d.maxV) v = d.maxV;
    if (d.step > 0.0f) {
        const float steps = (v - d.minV) / d.step;
        v = d.minV + (float)((int)(steps + 0.5f)) * d.step;
        if (v < d.minV) v = d.minV;
        if (v > d.maxV) v = d.maxV;
    }
    return v;
}

// ---------------- 菜单状态 ----------------
// 改动请求：菜单里改了值不直接动游戏，而是记在这里，主线程取走应用。
struct SettingChange {
    int   index = -1;    // settingAt 的下标
    float value = 0.0f;  // 新值
    bool  valid() const { return index >= 0; }
};

class MenuState {
public:
    // ---- 打开 / 关闭 ----
    void open(MenuScreen s) {
        screen_ = s;
        cursor_ = 0;
        scroll_ = 0;
        if (s == MenuScreen::Settings) syncFromValues();
    }
    void close() { screen_ = MenuScreen::None; cursor_ = 0; scroll_ = 0; }
    bool isOpen() const { return screen_ != MenuScreen::None; }
    MenuScreen screen() const { return screen_; }

    // 菜单打开时游戏输入必须被拦住，否则角色会边看菜单边走
    bool blocksGameplay() const { return isOpen(); }

    // ---- 光标移动 ----
    void moveUp() {
        // 先取到局部变量再判零：直接用 itemCount() 两次调用时，
        // 编译器无法证明「判过零之后除数仍非零」，会报 C4724 潜在以 0 求模。
        const int n = itemCount();
        if (n <= 0) return;
        cursor_ = (cursor_ - 1 + n) % n;   // 首尾循环
        ensureVisible();
    }
    void moveDown() {
        const int n = itemCount();
        if (n <= 0) return;
        cursor_ = (cursor_ + 1) % n;
        ensureVisible();
    }
    int cursor() const { return cursor_; }

    // 直接跳到某一行（鼠标悬停/点击用）。
    //
    // 为什么需要它：moveUp/moveDown 是**相对**移动，循环调用会把中间
    // 经过的每一行都当成一次「光标经过」。现在没有副作用所以无害，
    // 但一旦将来给 moveDown 加上音效或预览，鼠标划过 5 行就会连响 5 次。
    // 绝对定位一次到位，语义也更直白。
    //
    // 越界直接忽略而不是夹紧：调用方传进来的下标来自渲染层发布的
    // 可见行区间，越界说明两侧对不上（渲染刚滚动、逻辑还没同步），
    // 这时保持原状比夹到一个可能错误的行更安全。
    void moveTo(int index) {
        const int n = itemCount();
        if (n <= 0) return;
        if (index < 0 || index >= n) return;
        cursor_ = index;
        ensureVisible();
    }

    // 可见行数（界面高度有限，设置项超过就得滚动）
    static constexpr int kVisibleRows = 8;
    // 首行始终可见的最大下标：滚动的判据
    int scroll() const { return scroll_; }

    // ---- 存档选择 ----
    void setWorlds(std::vector<std::string> names) {
        worlds_ = std::move(names);
        if (cursor_ >= (int)worlds_.size()) cursor_ = 0;
    }
    const std::vector<std::string>& worlds() const { return worlds_; }

    // ---- 设置值 ----
    void setValues(const float* v, int n) {
        for (int i = 0; i < kSettingCount && i < n; ++i) values_[i] = clampSetting(i, v[i]);
    }
    float value(int i) const {
        if (i < 0 || i >= kSettingCount) return 0.0f;
        return values_[i];
    }

    // 左右键改当前项的值。Action 类型不改。
    // 返回是否真的改了（用于决定要不要发 SettingChange）。
    bool adjust(int dir) {
        if (dir == 0) return false;
        if (screen_ != MenuScreen::Settings) return false;
        const SettingDef& d = settingAt(cursor_);
        if (d.kind == SettingKind::Action) return false;

        const float before = values_[cursor_];
        float v = before + (float)dir * d.step;
        // 到边界时循环回另一端：音量 1.0 再按右回到 0.0，
        // 比「卡住不动」更好用——不用反向按很多次。
        if (v < d.minV) v = d.maxV;
        if (v > d.maxV) v = d.minV;
        values_[cursor_] = clampSetting(cursor_, v);
        return values_[cursor_] != before;
    }

    // 取走一个待应用的改动（同一帧可能改了多项，逐个取）
    bool takeChange(SettingChange& out) {
        if (changes_.empty()) return false;
        out = changes_.front();
        changes_.erase(changes_.begin());
        return true;
    }

    // 把当前光标项记为一个改动
    void pushCurrentAsChange() {
        if (screen_ != MenuScreen::Settings) return;
        if (settingAt(cursor_).kind == SettingKind::Action) return;
        changes_.push_back({ cursor_, values_[cursor_] });
    }

    // 执行当前项（回车）。返回动作编号，-1 表示不是动作项。
    //   0 = 回到主菜单   1 = 关闭菜单
    int activate() {
        if (screen_ != MenuScreen::Settings) return -1;
        if (settingAt(cursor_).kind != SettingKind::Action) return -1;
        if (cursor_ == kSettingCount - 2) return 0;   // 回到主菜单
        return 1;                                     // 关闭菜单
    }

    // 当前界面的项数
    int itemCount() const {
        switch (screen_) {
        case MenuScreen::Pause:       return kPauseItemCount;
        case MenuScreen::WorldSelect: return (int)worlds_.size();
        case MenuScreen::Settings:    return kSettingCount;
        default:                      return 0;
        }
    }

    // 暂停菜单的项：继续 / 设置 / 保存并退出
    static constexpr int kPauseItemCount = 3;
    static const char* pauseItemName(int i) {
        static const char* kNames[kPauseItemCount] = { "继续游戏", "设置", "保存并退出" };
        if (i < 0 || i >= kPauseItemCount) return "";
        return kNames[i];
    }

    // 暂停菜单执行结果
    //   -1 无动作   0 继续（关闭菜单）  1 进设置  2 保存并退出
    int activatePause() {
        if (screen_ != MenuScreen::Pause) return -1;
        if (cursor_ == 0) return 0;
        if (cursor_ == 1) return 1;
        return 2;
    }

private:
    void syncFromValues() { /* 值本来就存在 values_ 里，这里无需同步 */ }

    // 保证光标在可见窗口内
    void ensureVisible() {
        const int n = itemCount();
        if (n <= kVisibleRows) { scroll_ = 0; return; }
        if (cursor_ < scroll_) scroll_ = cursor_;
        if (cursor_ >= scroll_ + kVisibleRows) scroll_ = cursor_ - kVisibleRows + 1;
        if (scroll_ > n - kVisibleRows) scroll_ = n - kVisibleRows;
        if (scroll_ < 0) scroll_ = 0;
    }

    MenuScreen screen_ = MenuScreen::None;
    int cursor_ = 0;
    int scroll_ = 0;
    float values_[kSettingCount] = {
        16.0f,   // 渲染距离
        120.0f,  // 帧率上限
        0.12f,   // 鼠标灵敏度（与 game::kLookSensitivity 一致）
        0.8f,    // 总音量
        0.0f,    // 静音
        1.0f,    // 显示 HUD
        1.0f,    // 垂直同步
        0.0f, 0.0f,   // 两个动作项，值无意义
    };
    std::vector<std::string> worlds_;
    std::vector<SettingChange> changes_;
};

} // namespace game
