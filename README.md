# IsaacPxrS3Resolver

An OpenUSD ArResolver plugin that resolves `s3://` URIs by downloading assets from Amazon S3 with local disk caching. Built for **NVIDIA Isaac Sim** but works with any OpenUSD application.

## Features

- Native C++ AR 2.0 resolver for `s3://` URIs
- DFS dependency crawl — auto-downloads sublayers, references, payloads, textures, MDL
- Local disk cache with ETag validation (mirrors S3 bucket structure)
- Thread-safe, parallel downloads via AWS Transfer Manager
- Omniverse Kit extension included
- Supports custom S3-compatible endpoints (MinIO, LocalStack)

## Quick Install (Pre-built Release)

Download the latest release tarball and run:

```bash
tar xzf IsaacPxrS3Resolver-v1.0.0-linux-x86_64.tar.gz
cd IsaacPxrS3Resolver
./install.sh
```

The release tarball contains only what's needed to install — `install.sh`, the compiled `.so` binaries, and the Omniverse Kit extension. Source code is in the repo for reference/building but not included in the release.

### What Gets Installed

| Path | Description |
|------|-------------|
| `/usr/local/lib/s3Resolver.so` | The USD ArResolver plugin (510 KB) |
| `/usr/local/lib/libaws-*.so` | AWS SDK shared libraries (19 files, ~13 MB) |
| `/usr/local/.config/s3resolver/plugin/plugInfo.json` | USD plugin registration |
| `/usr/local/.config/s3resolver/config.yaml` | Resolver configuration (template) |

After install, add to your `~/.bashrc`:

```bash
export LD_LIBRARY_PATH="/usr/local/lib:${LD_LIBRARY_PATH}"
export PXR_PLUGINPATH_NAME="/usr/local/.config/s3resolver/plugin"
```

Then edit `/usr/local/.config/s3resolver/config.yaml` to set your AWS region and (optionally) your Isaac Sim MDL path.

## Build from Source

### Prerequisites

- Ubuntu 24.04 or compatible Linux (x86_64)
- GCC/G++ 13+ with C++17 support
- CMake 3.20+
- Ninja build system
- Python 3.11 with development headers
- NVIDIA Isaac Sim 5.1.0 (provides OpenUSD 24.08 libraries)
- AWS SDK for C++ headers (vendored headers not included — see `scripts/build_aws_sdk.sh`)

### Build

```bash
./build.sh
```

The build script will:
1. Run `scripts/prepare.sh` to verify dependency versions
2. Build AWS SDK from source if needed
3. Build `s3Resolver.so`

Output lands in `build/s3Resolver.so`. Run `./install.sh` to install.

## Configuration

Edit `/usr/local/.config/s3resolver/config.yaml`:

```yaml
# Local cache directory (mirrors S3 bucket structure)
cache_dir: ~/.cache/s3resolver

# AWS region for S3 requests
aws_region: us-west-2

# System MDL search path (Isaac Sim's bundled MDL modules)
# Set this to your Isaac Sim MDL path for MDL module resolution:
# mdl_system_path: <venv>/lib/python3.11/site-packages/isaacsim/kit/mdl/core

# --- Optional ---
# endpoint_url: ""          # Custom S3 endpoint (MinIO, LocalStack)
# aws_profile: ""           # AWS credential profile name
# max_cache_mb: 0           # Max cache size in MB (0 = unlimited)
# validation: etag          # Cache validation: etag, last-modified, none
# max_connections: 128      # Max concurrent S3 connections
# connect_timeout_ms: 10000 # S3 connection timeout
# request_timeout_ms: 30000 # S3 request timeout
```

### AWS Credentials

The resolver uses the standard AWS credential chain:
1. Environment variables (`AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY`)
2. AWS credentials file (`~/.aws/credentials`)
3. IAM instance role (EC2/ECS)

## How It Works

When USD opens a layer with an `s3://` URI:

1. **Intercept** — The resolver catches the `s3://bucket/path/scene.usd` URI
2. **Download** — Downloads the file to local cache at `~/.cache/s3resolver/bucket/path/scene.usd`
3. **Parse** — Scans USD composition arcs (sublayers, references, payloads) and asset-path attributes (MDL, textures)
4. **Crawl** — Recursively downloads all dependencies via DFS traversal
5. **Resolve** — Returns the local cache path to USD

Since the cache mirrors S3's directory structure exactly, all relative paths in USD files resolve naturally against the local filesystem. No special handling is needed for MDL materials, textures, or other referenced assets.

### Cache Validation

On subsequent opens, the resolver validates cached files using ETags (configurable). Only changed files are re-downloaded. Set `validation: none` for fully offline operation.

## Build Environment

The pre-built release was compiled with:

| Component | Version |
|-----------|---------|
| OS | Ubuntu 24.04.4 LTS |
| Architecture | x86_64 (amd64) |
| GCC / G++ | 13.3.0 (Ubuntu 13.3.0-6ubuntu2~24.04) |
| C++ Standard | C++17 |
| CMake | 3.28.3 |
| OpenUSD (PXR) | 24.08 (v0.24.8) |
| NVIDIA Isaac Sim | 5.1.0 |
| Python | 3.11 |
| AWS SDK for C++ | 1.11.x |

## License

MIT — see [LICENSE](LICENSE).
