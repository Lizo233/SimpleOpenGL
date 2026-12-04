// 统计主循环每轮在栈上创建的对象有多大，以及哪些会触发堆分配。
//
// 直接包含真实头文件用 sizeof 量，不靠人肉估算。
// 注意：不 include renderer.h / command_handler.h —— 它们会拉进 glad.h，
// 与 GL 头文件冲突。CaptureResult 的尺寸单独在文档里说明来源。
#include <cstdio>
#include <string>
#include <vector>
#include <chrono>
#include <glm/glm.hpp>
#include "input.h"
#include "player.h"
#include "gctl.h"

int main() {
    std::printf("=== 主循环里栈上对象的 sizeof ===\n");
    std::printf("%-38s %6s  %s\n", "对象", "字节", "堆分配");
    std::printf("%-38s %6s  %s\n", "-------------------------------------", "-----", "-------");

    std::printf("%-38s %6zu  %s\n", "input::State", sizeof(input::State), "无");
    std::printf("%-38s %6zu  %s\n", "input::Controller::MouseStats",
                sizeof(input::Controller::MouseStats), "无");
    std::printf("%-38s %6zu  %s\n", "game::PlayerInput", sizeof(game::PlayerInput), "无");
    std::printf("%-38s %6zu  %s\n", "glm::vec3", sizeof(glm::vec3), "无");
    std::printf("%-38s %6zu  %s\n", "gctl::Command", sizeof(gctl::Command), "std::string 成员");
    std::printf("%-38s %6zu  %s\n", "gctl::FrameBatch", sizeof(gctl::FrameBatch), "vector");
    std::printf("%-38s %6zu  %s\n", "std::string (空)", sizeof(std::string), "<=15 字节走 SSO");
    std::printf("%-38s %6zu  %s\n", "steady_clock::time_point",
                sizeof(std::chrono::steady_clock::time_point), "无");

    const size_t fixed = sizeof(input::State)
                       + sizeof(input::Controller::MouseStats)
                       + sizeof(game::PlayerInput)
                       + sizeof(glm::vec3) * 2
                       + sizeof(gctl::FrameBatch)
                       + sizeof(std::chrono::steady_clock::time_point)
                       + sizeof(double) * 6
                       + sizeof(float) * 6
                       + sizeof(bool) * 3;

    std::printf("\n=== 每轮固定栈占用合计 ===\n");
    std::printf("  约 %zu 字节 (%.1f KB)\n", fixed, fixed / 1024.0);
    std::printf("  120fps 下每秒 120 轮，但栈是复用同一块，不构成分配开销\n");
    std::printf("  单次 memset/构造的成本在纳秒级，可忽略\n");

    std::printf("\n=== 真正每轮碰堆的地方 ===\n");
    std::printf("  1. handler.doDig()     返回 std::string（按值）\n");
    std::printf("  2. handler.doPlace()   返回 std::string（按值）\n");
    std::printf("  3. handler.handle()    返回 std::string（按值，每轮都调）\n");
    std::printf("  4. FrameBatch.commands 每轮 clear + push_back\n");
    std::printf("  5. CaptureResult       内部有 vector<string>/string\n");
    std::printf("\n  其中 3 是每轮必然发生的：即使没有命令，也返回一个空 string。\n");
    std::printf("  空 string 走 SSO 不分配，但函数返回路径仍有拷贝开销。\n");
    return 0;
}
