"""settings.py KIT: the launcher starts our game, and a new settings.json begins with what suits the headset"""
import json, os, sys


def edit(path, change):
    try:
        with open(path, encoding="utf-8-sig") as f: old = json.load(f)
    except FileNotFoundError: old = None
    except ValueError: return                                               # not ours to repair: the launcher does that
    new = change(dict(old or {}), old is None)
    if new == old: return
    with open(path + ".part", "w") as f: json.dump(new, f, indent=2)
    os.replace(path + ".part", path)


def config(j, fresh): return {**j, "GameExeRelativePath": "sm64ds-vr"}
def settings(j, fresh):                                                     # the width: more than any screen has, the launcher then takes 95 % of the panel
    return {**j, **({"FrameRate": 120, "SmoothMotion": 1, "RenderScale": 4, "MinigameHiRes": 1, "MouseCapture": False, **({"MovingBackground": False} if "ANDROID_ROOT" in os.environ else {})} if fresh else {}), "LauncherWidth": 4000}


if __name__ == "__main__":
    edit(os.path.join(sys.argv[1], "launcher_config.json"), config)
    edit(os.path.join(sys.argv[1], "settings.json"), settings)
