cmake_minimum_required(VERSION 3.16)
project(bag_gui LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# main_window.h 里有 Q_OBJECT，需要 Qt 的 moc 工具自动生成元对象代码
set(CMAKE_AUTOMOC ON)
# 生成 compile_commands.json，供 VS Code 的 C/C++ 插件找到 Qt 头文件路径
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 没指定构建类型时默认 Release（-O3）；调试时显式传 -DCMAKE_BUILD_TYPE=Debug
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# 三方依赖：Qt5（只用 Widgets / Core）、bzip2（解压 bz2 chunk）、lz4（解压 lz4 chunk）
find_package(Qt5 REQUIRED COMPONENTS Widgets)
find_package(BZip2 REQUIRED)
# lz4 是纯 C 库，没有官方 CMake 配置包，直接用 find_library 找
find_library(LZ4_LIBRARY NAMES lz4 REQUIRED)

# 核心逻辑独立成静态库，不依赖界面，方便单独复用/测试
add_library(bagcore STATIC
  src/core/bag_reader.cpp
  src/core/bag2csv.cpp
  src/core/message.cpp
)
# PUBLIC：链接 bagcore 的程序自动继承头文件路径 src/ 和它的依赖库
target_include_directories(bagcore PUBLIC src)
target_link_libraries(bagcore PUBLIC BZip2::BZip2 ${LZ4_LIBRARY} Qt5::Core)

# 界面程序；main_window.h 一起列出，方便 IDE 索引
add_executable(bag_gui
  src/gui/main.cpp
  src/gui/main_window.cpp
  src/gui/main_window.h
)
target_link_libraries(bag_gui PRIVATE bagcore Qt5::Widgets)
