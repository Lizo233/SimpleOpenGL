cmake_minimum_required(VERSION 3.20)
project(SimpleOpenGL LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 本工程只支持 MSVC（第三方库为 MSVC 格式 .lib）
if(NOT MSVC)
    message(FATAL_ERROR "此工程仅支持 MSVC 工具链")
endif()

add_executable(simplegl
    src/main.cpp
    src/third_party/glad/glad.c
)

target_include_directories(simplegl PRIVATE
    ${CMAKE_SOURCE_DIR}/src/third_party
    ${CMAKE_SOURCE_DIR}/src/third_party/glad
    ${CMAKE_SOURCE_DIR}/src/third_party/GLFW
    ${CMAKE_SOURCE_DIR}/src/third_party/glm
)

target_compile_options(simplegl PRIVATE /utf-8 /W4)

target_link_directories(simplegl PRIVATE ${CMAKE_SOURCE_DIR}/libs)
# glfw3dll.lib = DLL 的导入库，配合 glfw3.dll 使用（/MD 运行时）
target_link_libraries(simplegl PRIVATE glfw3dll opengl32 user32 gdi32 shell32)

# 把运行时 DLL 拷到输出目录
add_custom_command(TARGET simplegl POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/libs/glfw3.dll"
        "$<TARGET_FILE_DIR:simplegl>/glfw3.dll"
)
