cmake_minimum_required(VERSION 3.14)
project(ShowDepthNpy CXX)
set(CMAKE_CXX_STANDARD 17)

# 用你的 OpenCV（从环境变量 OPENCV412 找）
find_package(OpenCV REQUIRED PATHS $ENV{OPENCV412} NO_DEFAULT_PATH)

add_executable(show_depth main.cpp)
target_link_libraries(show_depth PRIVATE ${OpenCV_LIBS})
