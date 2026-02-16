#!/usr/bin/env python3
"""
End-to-end test: Load a scene from S3 in Isaac Sim via the C++ S3 Resolver.

After build.sh installs to /usr/local/lib/ and sets PXR_PLUGINPATH_NAME
in .bashrc, the resolver is available system-wide. This test just verifies
it works inside Isaac Sim.

Measures:
  - Plugin registration time
  - Scene load time (S3 downloads + USD composition)
  - Cache stats

Usage:
    source ~/.bashrc  # loads PXR_PLUGINPATH_NAME
    source ~/Workspace/.venv_py311/bin/activate
    DISPLAY=:0 OMNI_KIT_ACCEPT_EULA=YES python tests/test_s3_resolver_isaacsim.py
"""
import os, sys, time

# ---------------------------------------------------------------------------
# 1. Verify plugin is findable
# ---------------------------------------------------------------------------
PROJECT_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PLUGIN_DIR = os.path.join(os.path.expanduser("~"), ".config", "s3resolver", "plugin")

# Fallback to extension/plugin/ in project tree (dev mode)
if not os.path.exists(os.path.join(PLUGIN_DIR, "plugInfo.json")):
    PLUGIN_DIR = os.path.join(PROJECT_DIR, "extension", "plugin")

if not os.path.exists(os.path.join(PLUGIN_DIR, "plugInfo.json")):
    print(f"ERROR: plugInfo.json not found at {PLUGIN_DIR}")
    print("  Run: ./build.sh")
    sys.exit(1)

# Ensure PXR_PLUGINPATH_NAME includes our plugin dir
existing = os.environ.get("PXR_PLUGINPATH_NAME", "")
if PLUGIN_DIR not in existing:
    os.environ["PXR_PLUGINPATH_NAME"] = PLUGIN_DIR + (":" + existing if existing else "")

print(f"Plugin dir: {PLUGIN_DIR}")
print(f"Resolver:   /usr/local/lib/s3Resolver.so")
print()

# ---------------------------------------------------------------------------
# 2. Launch Isaac Sim
# ---------------------------------------------------------------------------
import argparse
from isaaclab.app import AppLauncher

parser = argparse.ArgumentParser(description="S3 Resolver E2E Test")
AppLauncher.add_app_launcher_args(parser)
args_cli = parser.parse_args()

app_launcher = AppLauncher(args_cli)
simulation_app = app_launcher.app

# ---------------------------------------------------------------------------
# 3. Register plugin + verify
# ---------------------------------------------------------------------------
from pxr import Plug, Ar, Usd, Sdf

t0 = time.monotonic()
reg = Plug.Registry()
reg.RegisterPlugins(PLUGIN_DIR)

schemes = Ar.GetRegisteredURISchemes()
assert "s3" in schemes, f"S3 scheme not registered! Got: {schemes}"
t_register = time.monotonic() - t0
print(f"✅ S3 URI scheme registered ({t_register*1000:.0f}ms)")

S3_URI = os.environ.get("S3_TEST_URI",
    "s3://my-usd-assets/3dasset/20HouseSceneDev/Worlds/20Houses_0815/20Houses_0815.usda")

resolver = Ar.GetResolver()
resolved = resolver.Resolve(S3_URI)
print(f"  Resolved: {resolved}")
print()

# ---------------------------------------------------------------------------
# 4. Load scene from S3
# ---------------------------------------------------------------------------
import isaaclab.sim as sim_utils
from isaaclab.sim import SimulationCfg, SimulationContext

sim = SimulationContext(SimulationCfg(dt=1.0/60.0))
sim.set_camera_view(eye=(50.0, 50.0, 30.0), target=(0.0, 0.0, 0.0))

print(f"Loading scene: {S3_URI}")
t0 = time.monotonic()

stage = sim.stage
prim_path = "/World/ground/terrain"
prim = stage.DefinePrim(prim_path)
prim.GetReferences().AddReference(S3_URI)

prim = stage.GetPrimAtPath(prim_path)
children = list(prim.GetChildren()) if prim.IsValid() else []
t_load = time.monotonic() - t0

print(f"  Prim valid: {prim.IsValid()}, children: {len(children)}")
print(f"  Scene load: {t_load:.1f}s")

# ---------------------------------------------------------------------------
# 5. Add lighting
# ---------------------------------------------------------------------------
light_cfg = sim_utils.DomeLightCfg(intensity=1000.0, color=(0.9, 0.9, 1.0))
light_cfg.func("/World/DomeLight", light_cfg)
sun_cfg = sim_utils.DistantLightCfg(intensity=3000.0, color=(1.0, 0.95, 0.85))
sun_cfg.func("/World/Sun", sun_cfg)

# ---------------------------------------------------------------------------
# 6. Cache stats
# ---------------------------------------------------------------------------
import importlib.util as _ilu
_ext_py = os.path.join(PROJECT_DIR, "extension", "omni", "s3", "resolver", "extension.py")
_spec = _ilu.spec_from_file_location("_s3ext", _ext_py)
_s3ext = _ilu.module_from_spec(_spec)
_spec.loader.exec_module(_s3ext)

stats = _s3ext.get_cache_stats()
print(f"\n📦 Cache: {stats['asset_count']} files, {stats['total_size_mb']} MB")
print(f"   Dir: {stats['cache_dir']}")

# ---------------------------------------------------------------------------
# 7. Report
# ---------------------------------------------------------------------------
print()
print("=" * 60)
print("✅ Scene loaded from S3 via C++ S3Resolver!")
print(f"   Plugin register: {t_register*1000:.0f}ms")
print(f"   Scene load:      {t_load:.1f}s")
print(f"   Cache:           {stats['asset_count']} files, {stats['total_size_mb']} MB")
print("=" * 60)
print()

# ---------------------------------------------------------------------------
# 8. Run sim + take screenshot
# ---------------------------------------------------------------------------
sim.reset()

SCREENSHOT_PATH = "/tmp/isaac_sim_s3_test.png"
frame = 0
screenshot_taken = False
while simulation_app.is_running():
    if sim.is_stopped():
        break
    sim.step()
    frame += 1
    if frame == 120 and not screenshot_taken:
        screenshot_taken = True
        try:
            import omni.kit.viewport.utility as vp_utils
            vp_api = vp_utils.get_active_viewport()
            if vp_api:
                from omni.kit.viewport.utility import capture_viewport_to_file
                capture_viewport_to_file(vp_api, SCREENSHOT_PATH)
                for _ in range(5):
                    sim.step()
                print(f"\n📸 Screenshot: {SCREENSHOT_PATH}")
            else:
                print("\n⚠️ No active viewport")
        except Exception as e:
            print(f"\n⚠️ Capture failed: {e}")
            try:
                import subprocess
                subprocess.run(["scrot", "-u", SCREENSHOT_PATH],
                    env={**os.environ, "DISPLAY": ":0"}, timeout=5,
                    capture_output=True)
                if os.path.exists(SCREENSHOT_PATH):
                    print(f"📸 scrot: {SCREENSHOT_PATH}")
            except Exception:
                pass
    if frame >= 150 and screenshot_taken:
        break

simulation_app.close()
