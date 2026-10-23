// textures.h —— 贴图数据的 CPU 侧表示
//
// 只存原始像素，不碰 GL。加载由 main.cpp 用 stb_image 完成，
// 再交给 Renderer 在渲染线程上传到 GL_TEXTURE_2D_ARRAY。
// 这样 renderer.h 不必包含 stb 头，避免实现宏重复展开的问题。
#pragma once

#include <string>
#include <vector>

namespace render {

// 一张贴图的原始数据（RGBA8）
struct TextureData {
    std::string name;
    int width = 0;
    int height = 0;
    std::vector<unsigned char> pixels;   // RGBA，行序自上而下
};

} // namespace render
