#!/usr/bin/env bash
# build.sh — Build the S3 USD Resolver from source.
#
# Prerequisites:
#   - GCC/G++ 13+ with C++17
#   - CMake 3.20+, Ninja
#   - Python 3.11 dev headers
#   - Isaac Sim 5.1.0 (provides OpenUSD 24.08 libs)
#
# Flow:
#   1. Run prepare.sh (checks versions, downloads headers if needed)
#   2. Build AWS SDK from source if needed (ABI mismatch)
#   3. Build s3Resolver.so

set -euo pipefail
cd "$(dirname "$0")"
PROJECT_DIR="$(pwd)"

echo ""
echo "═══════════════════════════════════════"
echo "  IsaacPxrS3Resolver — Build"
echo "═══════════════════════════════════════"

# ── Step 1: Prepare dependencies ──────────────────────────────────────────

echo ""
echo "── [1/3] prepare ──"
bash scripts/prepare.sh

# ── Step 2: Build AWS SDK (if source was prepared) ────────────────────────

echo ""
echo "── [2/3] aws sdk ──"

if [ -d "build/aws-sdk-src" ]; then
    echo "  Building AWS SDK from source (ABI mismatch detected by prepare.sh)..."
    bash scripts/build_aws_sdk.sh --output-dir "$PROJECT_DIR/build"
    AWS_LIB_DIR="$PROJECT_DIR/build/aws-sdk-lib"
    AWS_INC_DIR="$PROJECT_DIR/build/aws-sdk-include"
    echo "  ✅ AWS SDK built from source"
elif [ -d "$PROJECT_DIR/release/lib" ] && [ -f "$PROJECT_DIR/release/lib/libaws-cpp-sdk-core.so" ]; then
    AWS_LIB_DIR="$PROJECT_DIR/release/lib"
    AWS_INC_DIR=""
    lib_count=$(ls "$AWS_LIB_DIR"/lib*.so 2>/dev/null | wc -l)
    echo "  ✅ Using release AWS SDK ($lib_count libs)"
else
    echo "❌ No AWS SDK libs found. Run scripts/build_aws_sdk.sh first."
    exit 1
fi

# ── Step 3: Build s3Resolver.so ───────────────────────────────────────────

echo ""
echo "── [3/3] build ──"

# Determine include path overrides (generated headers in build/)
CMAKE_EXTRA_ARGS=""
if [ -d "build/pxr-include/pxr" ]; then
    CMAKE_EXTRA_ARGS="$CMAKE_EXTRA_ARGS -DPXR_INCLUDE_OVERRIDE=$PROJECT_DIR/build/pxr-include"
fi
if [ -n "${AWS_INC_DIR:-}" ] && [ -d "${AWS_INC_DIR:-}" ]; then
    CMAKE_EXTRA_ARGS="$CMAKE_EXTRA_ARGS -DAWS_INCLUDE_OVERRIDE=$AWS_INC_DIR"
fi

cmake -B build -G Ninja \
    -DCMAKE_BUILD_TYPE="Release" \
    -DAWS_LIB_DIR="$AWS_LIB_DIR" \
    $CMAKE_EXTRA_ARGS \
    2>&1 | grep -E "^--|Configur|Generat|error|FATAL"

cmake --build build -j"$(nproc)"

echo ""
echo "═══════════════════════════════════════"
echo "  ✅ Build complete"
echo "  Output: build/s3Resolver.so"
echo ""
echo "  Run ./install.sh to install."
echo "═══════════════════════════════════════"
