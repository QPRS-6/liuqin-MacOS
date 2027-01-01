"""Python 3.9+. Read stock Android firmware via adb, a directory or 7-Zip."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("source", nargs="?", default="adb", help="adb, directory, vendor.img or super.img")
parser.add_argument("-o", "--output", type=Path, default=Path(__file__).resolve().parent / "vpu-mac001")
args = parser.parse_args()
pattern = re.compile(r"vpu20_4v\.(?:mbn|mdt|b\d+|elf)", re.I)
found = {}


def collect(path):
    name = path.name.lower()
    if not pattern.fullmatch(name) or path.is_symlink() or not path.is_file():
        return
    data = path.read_bytes()
    if not data or (".b" not in name and not data.startswith(b"\x7fELF")):
        raise SystemExit(f"Empty or invalid firmware: {path}")
    if name in found and found[name] != data:
        raise SystemExit(f"Conflicting copies: {name}")
    found[name] = data


def run(*cmd):
    return subprocess.check_output(cmd, encoding="utf-8", errors="replace").splitlines()


def from_image(image, tmp):
    seven = shutil.which("7z") or shutil.which("7zz")
    if not seven:
        for exe in (r"C:\Program Files\7-Zip\7z.exe", r"C:\Program Files (x86)\7-Zip\7z.exe"):
            if Path(exe).exists():
                seven = exe
                break
    if not seven:
        raise SystemExit("Install current 7-Zip or use adb mode.")
    for level in range(5):
        print("Inspecting", image)
        names = [s[7:] for s in run(seven, "l", "-slt", "-ba", "-sccUTF-8", str(image)) if s.startswith("Path = ")]
        dest = tmp / str(level)
        dest.mkdir()
        def extract(member):
            subprocess.run([seven, "e", "-y", "-spd", "-o"+str(dest), str(image), "--", member], check=True)
        matches = [n for n in names if pattern.fullmatch(re.split(r"[/\\]", n)[-1])]
        if matches:
            for n in matches:
                extract(n)
            for p in dest.iterdir():
                collect(p)
            return
        vendors = [n for n in names if re.fullmatch(r"vendor(?:_[ab])?(?:\.img)?", n, re.I)]
        wrappers = [n for n in names if re.fullmatch(r"(?:super(?:\.img)?|vendor(?:_[ab])?\.img|0|[^/\\]+\.(?:raw|ext4|erofs))", n, re.I)]
        if vendors:
            member = sorted(vendors, key=lambda n: "_b" in n.lower())[0]
        elif len(names) == len(wrappers) == 1:
            member = wrappers[0]
        else:
            break
        extract(member)
        image = dest / member
        if not image.is_file() or image.is_symlink():
            break


with tempfile.TemporaryDirectory() as scratch:
    tmp = Path(scratch)
    if args.source == "adb":
        adb = shutil.which("adb") or str(Path(__file__).resolve().with_name("adb.exe"))
        if not Path(adb).is_file():
            raise SystemExit("Put this script beside adb.exe or add platform-tools to PATH.")
        for root in ("/vendor/firmware", "/vendor/firmware_mnt/image", "/odm/firmware"):
            for remote in run(adb, "shell", f"if [ -d {root} ]; then find {root}/ -iname 'vpu20_4v.*' 2>/dev/null || :; fi"):
                if not remote.startswith(root+"/") or not pattern.fullmatch(Path(remote).name):
                    continue
                local = tmp / Path(remote).name
                subprocess.run([adb, "pull", remote, str(local)], check=True)
                collect(local)
    else:
        source = Path(args.source).resolve(strict=True)
        if source.is_dir():
            for p in source.rglob("*"):
                collect(p)
        else:
            from_image(source, tmp)

if not found:
    raise SystemExit("No vpu20_4v files found. Try adb or an unpacked vendor directory.")
args.output.mkdir(parents=True, exist_ok=True)
for name, data in sorted(found.items()):
    target = args.output / name
    if target.exists():
        if target.read_bytes() != data:
            raise SystemExit(f"Refusing to overwrite {target}")
    else:
        with target.open("xb") as f:
            f.write(data)
    print(target, len(data))
if not ({"vpu20_4v.mbn", "vpu20_4v.elf"} & found.keys() or
        ("vpu20_4v.mdt" in found and any(".b" in n for n in found))):
    raise SystemExit("Partial firmware only; also provide the MDT and all bXX segments.")
