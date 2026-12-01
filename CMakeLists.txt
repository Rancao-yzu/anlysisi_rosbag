cmake_minimum_required(VERSION 3.16)
project(bag_gui LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

find_package(Qt5 REQUIRED COMPONENTS Widgets)
find_package(BZip2 REQUIRED)
find_library(LZ4_LIBRARY NAMES lz4 REQUIRED)

add_library(bagcore STATIC
  src/core/bag_reader.cpp
  src/core/bag2csv.cpp
  src/core/message.cpp
)
target_include_directories(bagcore PUBLIC src)
target_link_libraries(bagcore PUBLIC BZip2::BZip2 ${LZ4_LIBRARY} Qt5::Core)

add_executable(bag_gui
  src/gui/main.cpp
  src/gui/main_window.cpp
  src/gui/main_window.h
)
target_link_libraries(bag_gui PRIVATE bagcore Qt5::Widgets)
