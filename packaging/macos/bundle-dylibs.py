#!/usr/bin/env python3
"""Copy every non-system library an app needs into App.app/Contents/Frameworks and point the
references at the copies, so the app runs on Macs without Homebrew. Then ad-hoc sign everything
(Apple Silicon refuses to load modified, unsigned code).

    bundle-dylibs.py "build/Twitch Viewer.app"
"""
import os
import shutil
import subprocess
import sys


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True).stdout


def deps(path):
    """Install names this Mach-O file loads (not counting its own id)."""
    own = run("otool", "-D", path).splitlines()[1:]
    out = []
    for line in run("otool", "-L", path).splitlines()[1:]:
        name = line.strip().split(" (compatibility")[0]
        if name and name not in own:
            out.append(name)
    return out


def rpaths(path):
    lines = run("otool", "-l", path).splitlines()
    out = []
    for i, line in enumerate(lines):
        if line.strip() == "cmd LC_RPATH":
            for l in lines[i + 1:i + 4]:
                l = l.strip()
                if l.startswith("path "):
                    out.append(l[5:].split(" (offset")[0])
    return out


def is_system(name):
    return name.startswith(("/usr/lib/", "/System/"))


def resolve(name, loader, search):
    """Real file behind an install name, as seen from the file `loader`."""
    here = os.path.dirname(loader)
    if name.startswith("@loader_path/"):
        cands = [os.path.join(here, name[len("@loader_path/"):])]
    elif name.startswith("@rpath/"):
        rest = name[len("@rpath/"):]
        cands = [os.path.join(r.replace("@loader_path", here), rest) for r in rpaths(loader)]
        cands += [os.path.join(d, rest) for d in search]
    elif name.startswith("@executable_path/"):
        return None  # already bundled
    else:
        cands = [name]
    for c in cands:
        if os.path.exists(c):
            return os.path.realpath(c)
    sys.exit(f"cannot find {name} (needed by {loader})")


def main():
    app = sys.argv[1].rstrip("/")
    exe_dir = os.path.join(app, "Contents", "MacOS")
    fw = os.path.join(app, "Contents", "Frameworks")
    os.makedirs(fw, exist_ok=True)
    brew = run("brew", "--prefix").strip()
    search = [os.path.join(brew, "lib")]

    exes = [os.path.join(exe_dir, f) for f in os.listdir(exe_dir)]
    copied = {}  # real source path -> bundled file name
    queue = [(e, e) for e in exes]  # (file in the bundle, original path used for @loader_path/@rpath)
    while queue:
        target, origin = queue.pop()
        for name in deps(target):
            if is_system(name):
                continue
            src = resolve(name, origin, search)
            if src is None:
                continue
            base = os.path.basename(src)
            if src not in copied:
                if base in copied.values():
                    sys.exit(f"two different libraries named {base}")
                dst = os.path.join(fw, base)
                shutil.copy2(src, dst)
                os.chmod(dst, 0o755)
                run("install_name_tool", "-id", f"@executable_path/../Frameworks/{base}", dst)
                copied[src] = base
                queue.append((dst, src))
            run("install_name_tool", "-change", name, f"@executable_path/../Frameworks/{base}", target)

    for f in sorted(os.listdir(fw)):
        run("codesign", "--force", "--sign", "-", os.path.join(fw, f))
    run("codesign", "--force", "--sign", "-", app)
    print(f"bundled {len(copied)} libraries into {fw}")


if __name__ == "__main__":
    main()
