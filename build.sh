#!/bin/bash
set -e

PROJECT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="$PROJECT_DIR/build"

echo "[1/2] CMake 配置 ..."
cmake -S "$PROJECT_DIR" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release

echo "[2/2] 编译 ..."
cmake --build "$BUILD_DIR" -j"$(nproc)"

echo ""
echo "完成: $BUILD_DIR/bag_gui"
