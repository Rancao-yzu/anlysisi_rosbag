#!/bin/bash
set -e

PROJECT_DIR="$(cd "$(dirname "$0")" && pwd)"
SRC_DIR="$PROJECT_DIR/src"
DIST_DIR="$PROJECT_DIR/dist"
SPEC_FILE="$PROJECT_DIR/bag_parser.spec"

echo "============================================"
echo "  Bag Parser - Build Executable"
echo "============================================"
echo ""

echo "[1/3] 清理缓存和旧构建 ..."
find "$SRC_DIR" -type d -name "__pycache__" -exec rm -rf {} + 2>/dev/null || true
find "$SRC_DIR" -name "*.pyc" -delete 2>/dev/null || true
rm -rf "$DIST_DIR" "$PROJECT_DIR/build" 2>/dev/null || true
echo "      清理完成"

echo "[2/3] 检查环境 ..."
python3 --version

echo "[3/3] 构建可执行文件 ..."
pyinstaller \
    --clean \
    --distpath "$DIST_DIR" \
    --workpath "$PROJECT_DIR/build" \
    "$SPEC_FILE"

echo ""
