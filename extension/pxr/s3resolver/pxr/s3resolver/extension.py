"""
S3 USD Resolver — Omniverse Kit Extension (v1.0).

Minimal Kit extension that:
  1. Registers the native s3Resolver.so plugin with USD's Plug system
  2. Provides cache management API (stats, clear) for UI/scripting

Configuration is handled by ~/.config/s3resolver/config.yaml (read by the
C++ resolver directly).  Environment variables override config.yaml values.
No settings bridging is needed — the C++ side reads config on its own.
"""
from __future__ import annotations

import logging
import os
import shutil
from pathlib import Path

logger = logging.getLogger(__name__)

# ---------------------------------------------------------------------------
# Omniverse imports (optional — allows standalone import for testing)
# ---------------------------------------------------------------------------
try:
    import carb
    import carb.settings
    import omni.ext
    _OMNI = True
except ImportError:
    _OMNI = False

# ---------------------------------------------------------------------------
# Paths
# ---------------------------------------------------------------------------
# extension/pxr/s3resolver/pxr/s3resolver/extension.py → 4 levels up = extension/
_EXT_DIR = Path(__file__).resolve().parent.parent.parent.parent


def _get_cache_dir() -> Path:
    """Return the resolver's cache directory (for cache management API)."""
    # Check env var first (matches C++ priority)
    d = os.environ.get("S3_RESOLVER_CACHE_DIR", "")
    if d:
        return Path(os.path.expanduser(d)).resolve()

    # Try reading config.yaml (same file the C++ reads)
    config_file = Path.home() / ".config" / "s3resolver" / "config.yaml"
    if config_file.exists():
        for line in config_file.read_text().splitlines():
            line = line.strip()
            if line.startswith("cache_dir:"):
                val = line.split(":", 1)[1].strip().strip('"')
                if val:
                    return Path(os.path.expanduser(val)).resolve()

    return Path.home() / ".cache" / "s3resolver"


# ---------------------------------------------------------------------------
# Cache management API
# ---------------------------------------------------------------------------

def get_cache_stats() -> dict:
    """Return statistics about the local S3 cache."""
    cache = _get_cache_dir()
    if not cache.exists():
        return {"cache_dir": str(cache), "asset_count": 0, "meta_count": 0,
                "total_size_bytes": 0, "total_size_mb": 0.0}

    assets, metas, size = 0, 0, 0
    for f in cache.rglob("*"):
        if not f.is_file():
            continue
        if f.name.endswith(".s3meta"):
            metas += 1
        else:
            assets += 1
            size += f.stat().st_size

    return {"cache_dir": str(cache), "asset_count": assets, "meta_count": metas,
            "total_size_bytes": size, "total_size_mb": round(size / 1048576, 2)}


def clear_cache() -> int:
    """Delete all cached files.  Returns count of files removed."""
    cache = _get_cache_dir()
    if not cache.exists():
        return 0
    count = sum(1 for f in cache.rglob("*") if f.is_file())
    shutil.rmtree(cache)
    cache.mkdir(parents=True, exist_ok=True)
    return count


# ---------------------------------------------------------------------------
# Kit Extension
# ---------------------------------------------------------------------------

if _OMNI:

    class S3ResolverExtension(omni.ext.IExt):
        """Registers the S3 ArResolver plugin with USD on Kit startup."""

        def on_startup(self, ext_id: str):
            # Plugin dir: ~/.config/s3resolver/plugin/ (installed by build.sh)
            plugin_dir = Path.home() / ".config" / "s3resolver" / "plugin"

            # Fallback: extension/plugin/ in project tree (dev mode)
            if not (plugin_dir / "plugInfo.json").exists():
                plugin_dir = _EXT_DIR / "plugin"

            if (plugin_dir / "plugInfo.json").exists():
                existing = os.environ.get("PXR_PLUGINPATH_NAME", "")
                pdir = str(plugin_dir)
                if pdir not in existing:
                    os.environ["PXR_PLUGINPATH_NAME"] = (
                        pdir + (":" + existing if existing else ""))

                from pxr import Plug, Ar
                Plug.Registry().RegisterPlugins(str(plugin_dir))

                schemes = Ar.GetRegisteredURISchemes()
                carb.log_info(f"[S3Resolver] v1.0 registered. URI schemes: {schemes}")
            else:
                carb.log_warn(f"[S3Resolver] plugInfo.json not found at {plugin_dir}")

            stats = get_cache_stats()
            carb.log_info(
                f"[S3Resolver] Cache: {stats['asset_count']} assets, "
                f"{stats['total_size_mb']} MB at {stats['cache_dir']}")

        def on_shutdown(self):
            carb.log_info("[S3Resolver] Extension shutdown")

else:
    class S3ResolverExtension:
        """Stub for testing outside Kit."""
        def on_startup(self, ext_id: str = ""):
            pass
        def on_shutdown(self):
            pass
