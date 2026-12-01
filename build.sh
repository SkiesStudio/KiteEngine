#!/usr/bin/env bash

# Exit immediately if a command exits with a non-zero status
set -e

# Configuration defaults
BUILD_TYPE="Debug"
RUN_APP=false
RUN_RUNTIME=false
CLEAN_BUILD=false
BUILD_DIR="build"

# Parse CLI arguments
for arg in "$@"; do
    case $arg in
        --release|-r)
            BUILD_TYPE="Release"
            shift
            ;;
        --run)
            RUN_APP=true
            shift
            ;;
        --runtime|--game)
            RUN_RUNTIME=true
            shift
            ;;
        --clean|-c)
            CLEAN_BUILD=true
            shift
            ;;
        --help|-h)
            echo "Usage: ./build.sh [options]"
            echo "Options:"
            echo "  --release, -r    Build in Release mode (default: Debug)"
            echo "  --clean, -c      Wipe build directory before compiling"
            echo "  --run            Execute KiteEditor after successful compilation"
            echo "  --runtime, --game Execute KiteRuntime (Standalone Player) after compilation"
            echo "  --help, -h       Display this help message"
            exit 0
            ;;
        *)
            ;;
    esac
done

echo "=========================================="
echo " Building Kite Engine [${BUILD_TYPE}]"
echo "=========================================="

# Clean build directory if requested
if [ "$CLEAN_BUILD" = true ] && [ -d "$BUILD_DIR" ]; then
    echo "--> Cleaning existing build directory..."
    rm -rf "$BUILD_DIR"
fi

# Detect core count for parallel builds
NUM_CORES=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)

# 1. Configure step
echo "--> Configuring CMake project..."
cmake -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE="$BUILD_TYPE"

# 2. Build step
echo "--> Compiling targets using ${NUM_CORES} jobs..."
cmake --build "$BUILD_DIR" --config "$BUILD_TYPE" --parallel "$NUM_CORES"

echo "--> Build completed successfully!"

# 3. Optional: Run executable
if [ "$RUN_RUNTIME" = true ]; then
    echo "=========================================="
    echo " Running KiteRuntime (Standalone Player)..."
    echo "=========================================="
    if [ -f "$BUILD_DIR/Runtime/$BUILD_TYPE/KiteRuntime.exe" ]; then
        ./"$BUILD_DIR/Runtime/$BUILD_TYPE/KiteRuntime.exe"
    elif [ -f "$BUILD_DIR/Runtime/KiteRuntime.exe" ]; then
        ./"$BUILD_DIR/Runtime/KiteRuntime.exe"
    elif [ -f "$BUILD_DIR/Runtime/KiteRuntime" ]; then
        ./"$BUILD_DIR/Runtime/KiteRuntime"
    else
        echo "Error: KiteRuntime executable not found in $BUILD_DIR/Runtime!"
        exit 1
    fi
elif [ "$RUN_APP" = true ]; then
    echo "=========================================="
    echo " Running KiteEditor..."
    echo "=========================================="
    
    # Check for executable binary path (Handles both Windows and Linux layouts)
    if [ -f "$BUILD_DIR/Editor/$BUILD_TYPE/KiteEditor.exe" ]; then
        ./"$BUILD_DIR/Editor/$BUILD_TYPE/KiteEditor.exe"
    elif [ -f "$BUILD_DIR/Editor/KiteEditor.exe" ]; then
        ./"$BUILD_DIR/Editor/KiteEditor.exe"
    elif [ -f "$BUILD_DIR/Editor/KiteEditor" ]; then
        ./"$BUILD_DIR/Editor/KiteEditor"
    else
        echo "Error: KiteEditor executable not found in $BUILD_DIR/Editor!"
        exit 1
    fi
fi