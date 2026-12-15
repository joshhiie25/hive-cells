"""Generates the headers FBNeo builds before compiling (what makefile.headless does with perl and three small host programs).

  python tools/gen_headers.py --out <dir>            # host compiler found as cc/gcc/clang (CI)
  python tools/gen_headers.py --out <dir> --ndk <ndk> # no host compiler: build the tools for arm64 and run them on a phone over adb
                                                       # (shortcut: needs one device attached; fine for a dev PC, CI has a compiler)

<dir> becomes an include directory of the cell: driverlist.h, ctv.h, *_func.h, pgm_sprite.h, m68kops.h/.c.
Needs perl (Git for Windows has one) and writes nothing inside upstream/.
"""
import argparse, os, shutil, subprocess, sys, tempfile

ap = argparse.ArgumentParser()
ap.add_argument("--out", required=True)
ap.add_argument("--upstream", default=os.path.join(os.path.dirname(__file__), "..", "upstream"))
ap.add_argument("--ndk")
ap.add_argument("--perl", default="perl")
ap.add_argument("--adb", default="adb")
a = ap.parse_args()
up = os.path.abspath(a.upstream)
src = os.path.join(up, "src")
out = os.path.abspath(a.out)
os.makedirs(out, exist_ok=True)
script = lambda n: os.path.join(src, "dep", "scripts", n)

def sh(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        sys.exit("failed: %s\n%s%s" % (" ".join(cmd), r.stdout, r.stderr))
    return r.stdout

# 1. the perl scripts
for name, header in (("toa_gp9001_func.pl", "toa_gp9001_func.h"), ("neo_sprite_func.pl", "neo_sprite_func.h"),
                     ("cave_tile_func.pl", "cave_tile_func.h"), ("cave_sprite_func.pl", "cave_sprite_func.h"),
                     ("psikyo_tile_func.pl", "psikyo_tile_func.h")):
    sh([a.perl, script(name), "-o", os.path.join(out, header)])

# driverlist.h is built from the driver sources named in sources.cmake
drv = []
with open(os.path.join(os.path.dirname(__file__), "..", "sources.cmake")) as f:
    drv = [l.strip().strip('"') for l in f if l.strip().startswith('"src/burn/drv/') and "/d_" in l]
# relative to upstream/: ~1000 paths would overflow the 32 KB command line of Windows if they were absolute
sh([a.perl, script("gamelist.pl"), "-o", os.path.join(out, "driverlist.h"), "-l", os.path.join(out, "gamelist.txt")] + drv, cwd=up)

# 2. the host programs: m68kmake (-> m68kops.h/.c), ctv_make and pgm_sprite_create (-> stdout)
tools = [("m68kmake", os.path.join(src, "cpu", "m68k", "m68kmake.c")),
         ("ctv_make", os.path.join(src, "burn", "drv", "capcom", "ctv_make.cpp")),
         ("pgm_sprite_create", os.path.join(src, "burn", "drv", "pgm", "pgm_sprite_create.cpp"))]
work = tempfile.mkdtemp()
cc = None if a.ndk else next((c for c in ("cc", "gcc", "clang") if shutil.which(c)), None)
if not a.ndk and not cc:
    sys.exit("no host C compiler: pass --ndk <ndk> to build the tools for arm64 and run them on a device")
inc = ["-I" + os.path.join(src, d) for d in ("burn", "burn/drv/capcom", "burn/drv/pgm", "burner", "cpu")]
m68k_in = os.path.join(src, "cpu", "m68k", "m68k_in.c")

def build(name, source):
    exe = os.path.join(work, name)
    cxx = source.endswith(".cpp")
    if a.ndk:
        tc = os.path.join(a.ndk, "toolchains", "llvm", "prebuilt", "windows-x86_64" if os.name == "nt" else "linux-x86_64", "bin")
        compiler = os.path.join(tc, "aarch64-linux-android26-clang" + ("++" if cxx else "") + (".cmd" if os.name == "nt" else ""))
    else:
        compiler = cc + ("++" if cxx and cc != "clang" else "") if cc == "gcc" else cc
    sh([compiler, "-O1", "-w", "-Dmain=main", "-DBUILD_HEADLESS"] + inc + [source, "-o", exe] + (["-static"] if a.ndk else []))
    return exe

def run(exe, args, capture):
    if not a.ndk:
        r = subprocess.run([exe] + args, capture_output=True, text=True)
        if r.returncode:
            sys.exit("%s failed: %s" % (exe, r.stderr))
        return r.stdout
    dev = "/data/local/tmp/fbgen"
    sh([a.adb, "shell", "rm -rf %s; mkdir -p %s/out" % (dev, dev)])
    sh([a.adb, "push", exe, dev + "/tool"])
    sh([a.adb, "push", m68k_in, dev + "/m68k_in.c"])
    sh([a.adb, "shell", "chmod +x %s/tool" % dev])
    args = [x.replace(m68k_in, dev + "/m68k_in.c").replace(work + os.sep, dev + "/out/") for x in args]
    stdout = sh([a.adb, "shell", "cd %s && ./tool %s" % (dev, " ".join(args))])
    if not capture:
        sh([a.adb, "pull", dev + "/out/m68kops.h", os.path.join(work, "m68kops.h")])
        sh([a.adb, "pull", dev + "/out/m68kops.c", os.path.join(work, "m68kops.c")])
    sh([a.adb, "shell", "rm -rf %s" % dev])
    return stdout

exe = build(*tools[0])
run(exe, [work + os.sep, m68k_in], False)
for n in ("m68kops.h", "m68kops.c"):
    shutil.copy(os.path.join(work, n), os.path.join(out, n))
for (name, source), header in zip(tools[1:], ("ctv.h", "pgm_sprite.h")):
    data = run(build(name, source), [], True)
    with open(os.path.join(out, header), "w", newline="\n") as f:
        f.write(data.replace("\r\n", "\n"))
shutil.rmtree(work, ignore_errors=True)
print("generated:", " ".join(sorted(os.listdir(out))))