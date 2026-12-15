"""SmoothCamGameLoad: load a save with the SmoothCam test build from SmoothCamGameLoad.md (its first HUD read repeated
for half a second), then read the crosshair and the sneak meter back from the HUD movie.

The crash happens while the save loads, before this step runs: a crash or a hang during the load is the result of the
run. After a clean load, the HUD values read back as they do without the test build, and CrashFixCompendium.log (in
the SKSE log folder) has the fix's milestone lines.

I ran it after loading a save made right after the start of a new game, with no parameters.
"""
import re

HUD = "_root.HUDMovieBaseInstance."


def smoothcamload(p):
    values = {}
    for clip in ("CrosshairInstance", "StealthMeterInstance"):
        for field in ("_x", "_y", "_xscale", "_yscale", "_visible"):
            values[f"{clip}.{field}"] = g.tool("gfx", op="get", menu="HUD Menu", path=f"{HUD}{clip}.{field}").get("value")
    check("crosshair readable", isinstance(values["CrosshairInstance._x"], (int, float)), values)
    log = (g.SKSE_LOGS / "CrashFixCompendium.log").read_text("utf-8", "replace")
    reads = re.findall(r"\[SmoothCamGameLoad\] SmoothCam read the HUD during a loading screen.*\((\d+) so far\)", log)
    check("reads locked", bool(reads), reads[-1] if reads else "no line")
