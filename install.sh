#!/usr/bin/env bash
# install.sh — Install pre-built IsaacPxrS3Resolver
#
# Installs:
#   /usr/local/lib/s3Resolver.so          — USD ArResolver plugin
#   /usr/local/lib/libaws-*.so, libs2n.so — AWS SDK shared libraries
#   /usr/local/.config/s3resolver/plugin/plugInfo.json — USD plugin registration
#   /usr/local/.config/s3resolver/config.yaml          — resolver configuration
#
# After install, add to your shell profile:
#   export LD_LIBRARY_PATH="/usr/local/lib:${LD_LIBRARY_PATH}"
#   export PXR_PLUGINPATH_NAME="/usr/local/.config/s3resolver/plugin"

set -euo pipefail
cd "$(dirname "$0")"

LIB_DIR="/usr/local/lib"
CONFIG_DIR="/usr/local/.config/s3resolver"
PLUGIN_DIR="$CONFIG_DIR/plugin"

echo ""
echo "═══════════════════════════════════════"
echo "  IsaacPxrS3Resolver — Install"
echo "═══════════════════════════════════════"
echo ""

# ── Check release artifacts exist ─────────────────────────────────────────

if [ ! -f "release/s3Resolver.so" ]; then
    echo "❌ release/s3Resolver.so not found."
    echo "   Run this script from the project root directory."
    exit 1
fi

# ── Install shared libraries ─────────────────────────────────────────────

echo "Installing shared libraries to $LIB_DIR/ ..."
sudo cp release/s3Resolver.so "$LIB_DIR/"
sudo cp release/lib/*.so "$LIB_DIR/"
sudo ldconfig

so_count=$(ls release/lib/*.so | wc -l)
echo "  ✅ s3Resolver.so + $so_count AWS libs installed"

# ── Create config directory ──────────────────────────────────────────────

echo ""
echo "Setting up config at $CONFIG_DIR/ ..."
sudo mkdir -p "$PLUGIN_DIR"

# plugInfo.json
sudo tee "$PLUGIN_DIR/plugInfo.json" > /dev/null << 'EOF'
{
    "Plugins": [
        {
            "Info": {
                "Types": {
                    "S3Resolver": {
                        "bases": ["ArResolver"],
                        "implementsContexts": true,
                        "uriSchemes": ["s3"]
                    }
                }
            },
            "LibraryPath": "/usr/local/lib/s3Resolver.so",
            "Name": "S3Resolver",
            "ResourcePath": ".",
            "Root": ".",
            "Type": "library"
        }
    ]
}
EOF
echo "  ✅ $PLUGIN_DIR/plugInfo.json"

# config.yaml (only write if not already present — don't overwrite user edits)
if [ ! -f "$CONFIG_DIR/config.yaml" ]; then
    sudo tee "$CONFIG_DIR/config.yaml" > /dev/null << 'EOF'
# S3 Resolver Configuration
# Edit this file to change resolver behavior.

# Local cache directory (mirrors S3 bucket structure)
cache_dir: ~/.cache/s3resolver

# AWS region for S3 requests
aws_region: us-west-2

# System MDL search path (Isaac Sim's bundled MDL modules)
# Uncomment and set to your Isaac Sim MDL path, e.g.:
#   <venv>/lib/python3.11/site-packages/isaacsim/kit/mdl/core
# mdl_system_path:

# --- Optional ---
# endpoint_url: ""          # Custom S3 endpoint (MinIO, LocalStack)
# aws_profile: ""           # AWS credential profile name
# max_cache_mb: 0           # Max cache size in MB (0 = unlimited)
# validation: etag          # Cache validation: etag, last-modified, none
# max_connections: 128      # Max concurrent S3 connections
# connect_timeout_ms: 10000 # S3 connection timeout
# request_timeout_ms: 30000 # S3 request timeout
EOF
    echo "  ✅ $CONFIG_DIR/config.yaml (template)"
else
    echo "  ⏭️  $CONFIG_DIR/config.yaml already exists, not overwriting"
fi

# ── Summary ──────────────────────────────────────────────────────────────

echo ""
echo "═══════════════════════════════════════"
echo "  ✅ Install complete"
echo ""
echo "  Libraries:  $LIB_DIR/s3Resolver.so + $so_count AWS libs"
echo "  Plugin:     $PLUGIN_DIR/plugInfo.json"
echo "  Config:     $CONFIG_DIR/config.yaml"
echo ""
echo "  Add these to your shell profile (~/.bashrc):"
echo ""
echo "    export LD_LIBRARY_PATH=\"/usr/local/lib:\${LD_LIBRARY_PATH}\""
echo "    export PXR_PLUGINPATH_NAME=\"$PLUGIN_DIR\""
echo ""
echo "  Then edit $CONFIG_DIR/config.yaml"
echo "  to set your AWS region and MDL path."
echo "═══════════════════════════════════════"
