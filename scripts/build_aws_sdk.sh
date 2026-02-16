#!/bin/bash
# scripts/build_aws_sdk.sh — Build AWS SDK C++ from source.
#
# Use this ONLY if the pre-built libs in release/lib/ are incompatible
# with your system (different glibc, architecture, etc.)
#
# Builds aws-sdk-cpp with s3, sts, kms, transfer components.
# Build time: ~15 min on a 16-core machine.
#
# Usage:
#   ./scripts/build_aws_sdk.sh                     # Install to /usr/local
#   ./scripts/build_aws_sdk.sh --output-dir build   # Output to build/ (for build.sh)

set -euo pipefail

AWS_SDK_VERSION="1.11.749"
JOBS=$(nproc)
OUTPUT_DIR=""
INSTALL_PREFIX="/usr/local"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --output-dir) OUTPUT_DIR="$2"; shift 2 ;;
        --version)    AWS_SDK_VERSION="$2"; shift 2 ;;
        -h|--help)
            echo "Usage: $0 [--output-dir DIR] [--version VER]"
            echo "  --output-dir DIR  Output libs/headers to DIR/aws-sdk-lib and DIR/aws-sdk-include"
            echo "                    (used by build.sh for local builds)"
            echo "  Without --output-dir: installs to /usr/local (requires sudo)"
            exit 0
            ;;
        *)  echo "Unknown arg: $1"; exit 1 ;;
    esac
done

BUILD_DIR="/tmp/aws-sdk-build"

echo "=== Building AWS SDK C++ v${AWS_SDK_VERSION} ==="
echo "  Build jobs: ${JOBS}"
if [ -n "$OUTPUT_DIR" ]; then
    INSTALL_PREFIX="$BUILD_DIR/install"
    echo "  Output: $OUTPUT_DIR/aws-sdk-{lib,include}"
else
    echo "  Install prefix: ${INSTALL_PREFIX}"
fi
echo ""

# Check dependencies
for cmd in cmake git ninja; do
    if ! command -v $cmd &>/dev/null; then
        echo "ERROR: $cmd not found. Install with:"
        echo "  sudo apt-get install cmake git ninja-build"
        exit 1
    fi
done

# Clone
if [ -d "$BUILD_DIR/aws-sdk-cpp" ]; then
    echo "Using existing source at $BUILD_DIR/aws-sdk-cpp"
else
    echo "Cloning aws-sdk-cpp..."
    mkdir -p "$BUILD_DIR"
    git clone --depth 1 --branch "$AWS_SDK_VERSION" \
        --recurse-submodules \
        https://github.com/aws/aws-sdk-cpp.git \
        "$BUILD_DIR/aws-sdk-cpp"
fi

# Build
echo "Configuring..."
cmake -S "$BUILD_DIR/aws-sdk-cpp" \
      -B "$BUILD_DIR/build" \
      -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX="$INSTALL_PREFIX" \
      -DBUILD_ONLY="s3;sts;kms;transfer" \
      -DBUILD_SHARED_LIBS=ON \
      -DENABLE_TESTING=OFF \
      -DAUTORUN_UNIT_TESTS=OFF \
      -DCPP_STANDARD=17

echo "Building (this takes ~15 minutes)..."
cmake --build "$BUILD_DIR/build" -j"$JOBS"

if [ -n "$OUTPUT_DIR" ]; then
    # Local build mode — copy libs and headers to output dir
    echo "Installing to staging prefix..."
    cmake --install "$BUILD_DIR/build"

    mkdir -p "$OUTPUT_DIR/aws-sdk-lib" "$OUTPUT_DIR/aws-sdk-include"
    cp "$INSTALL_PREFIX"/lib/libaws-*.so "$INSTALL_PREFIX"/lib/libs2n.so \
       "$OUTPUT_DIR/aws-sdk-lib/" 2>/dev/null || true
    cp -r "$INSTALL_PREFIX"/include/aws "$OUTPUT_DIR/aws-sdk-include/" 2>/dev/null || true

    lib_count=$(ls "$OUTPUT_DIR/aws-sdk-lib"/lib*.so 2>/dev/null | wc -l)
    echo ""
    echo "=== Done ==="
    echo "  Libs:    $OUTPUT_DIR/aws-sdk-lib/ ($lib_count files)"
    echo "  Headers: $OUTPUT_DIR/aws-sdk-include/aws/"
else
    # System install mode
    echo "Installing to $INSTALL_PREFIX (requires sudo)..."
    sudo cmake --install "$BUILD_DIR/build"
    sudo ldconfig

    echo ""
    echo "=== Done ==="
    echo "Installed to: $INSTALL_PREFIX"
    echo ""
    echo "Verify:"
    ls -lh ${INSTALL_PREFIX}/lib/libaws-cpp-sdk-{core,s3,sts,kms,transfer}.so
fi

echo ""
echo "Optional: remove build dir to free ~3GB:"
echo "  rm -rf $BUILD_DIR"
