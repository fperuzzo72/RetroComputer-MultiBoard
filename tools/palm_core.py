"""The Palm's core, CloudpilotEmu (third_party/cloudpilot-emu, a submodule).

Two ways in:

  as a PlatformIO post: script (an env with HAVE_MACHINE_PALM): applies
  patches/cloudpilot/, then builds the core and src/palm/palm_core.cpp into
  libraries of their own, with the core's flags;

  from the command line, for tools/palmhost/build.sh:
      palm_core.py --patch          apply patches/cloudpilot/ (once)
      palm_core.py --lists OUTDIR   write c.txt, cxx.txt, inc.txt

The source lists and include paths come from the core's own Makefiles, as
palm-emulator's builds take them, so they never drift.

On the ESP32-S3 the core is compiled with int32_t as int (palm_int.h says
why), so only palm_core.cpp, built in the same environment, may call it;
everything else sees palm_core.h, plain C.
"""
import os
import re
import subprocess
import sys

try:
    Import("env")  # noqa: F821  (PlatformIO)
    ROOT = env.subst("$PROJECT_DIR")  # noqa: F821
except NameError:
    env = None
    ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))

SUB = os.path.join(ROOT, "third_party", "cloudpilot-emu")
SRC = os.path.join(SUB, "src")
PATCHES = os.path.join(ROOT, "patches", "cloudpilot")


def apply_patches():
    for patch in sorted(os.listdir(PATCHES)):
        path = os.path.join(PATCHES, patch)
        done = subprocess.run(["git", "-C", SUB, "apply", "--reverse", "--check", path],
                              capture_output=True).returncode == 0
        if not done:
            subprocess.run(["git", "-C", SUB, "apply", path], check=True)
            print("palm: applied", patch)


def block(path, name):
    mk = open(path).read()
    m = re.search(r'^' + name + r'[ \t]*=[ \t]*\\\n((?:\t.*\\\n)*\t.*\n)', mk, re.M)
    return [x.strip().rstrip('\\').strip() for x in m.group(1).splitlines() if x.strip()]


def lists():
    cp = os.path.join(SRC, "cloudpilot", "Makefile")
    cm = os.path.join(SRC, "common", "Makefile")
    c = ["cloudpilot/" + x for x in block(cp, "SOURCE_C")] + ["common/" + x for x in block(cm, "SOURCE_C")]
    cxx = (["cloudpilot/" + x for x in block(cp, "SOURCE_CXX") + ["native/util.cpp", "emulator/assert_native.cpp"]]
           + ["common/" + x for x in block(cm, "SOURCE_CXX")])
    incs = [os.path.normpath(os.path.join(SRC, "cloudpilot", x[2:]))
            for x in " ".join(block(cp, "INCLUDE")).split() if x.startswith("-I")]
    incs += [os.path.join(SRC, "cloudpilot", "native"), os.path.join(SRC, "common"), os.path.join(SRC, "cloudpilot")]
    return c, cxx, incs


if env is None:
    if sys.argv[1:2] == ["--patch"]:
        apply_patches()
    elif sys.argv[1:2] == ["--lists"]:
        out = sys.argv[2]
        c, cxx, incs = lists()
        open(os.path.join(out, "c.txt"), "w").write("\n".join(c) + "\n")
        open(os.path.join(out, "cxx.txt"), "w").write("\n".join(cxx) + "\n")
        open(os.path.join(out, "inc.txt"), "w").write(" ".join("-I" + i for i in incs) + "\n")
    else:
        sys.exit(__doc__)
else:
    c, cxx, incs = lists()

    # The core in an environment of its own: its include paths ahead of the
    # framework's (the Palm SDK's <List.h> must win over FreeRTOS's list.h on
    # a case-insensitive disk), C++17 with exceptions, int32_t as int.
    core = env.Clone()  # noqa: F821
    core.Prepend(CPPPATH=incs)
    core.Replace(CXXFLAGS=[f for f in core.get("CXXFLAGS", [])
                           if not str(f).startswith("-std=") and str(f) != "-fno-exceptions"]
                 + ["-std=gnu++17", "-fexceptions"])
    core.Append(CCFLAGS=["-U__INT32_TYPE__", "-D__INT32_TYPE__=int",
                         "-U__UINT32_TYPE__", "-D__UINT32_TYPE__=unsigned int",
                         "-include", os.path.join(ROOT, "src", "palm", "palm_int.h"), "-w", os.environ.get("PALM_OPT", "-O2")],
                CPPDEFINES=["PALM_HEAP_TABLES", ("PALM_CYCLE_BATCH", 64), ("EMULATION_LEVEL", "EMULATION_UNIX"), "NDEBUG"])
    # C only: the UAE opcode handlers are C (cpuemu.c)
    core.Append(CFLAGS=["-include", os.path.join(env.subst("$BUILD_DIR"), "palmgen", "palm_hot_ops.h")])  # noqa: F821
    lib = core.BuildLibrary(os.path.join("$BUILD_DIR", "cloudpilot"), SRC,
                            src_filter=["-<*>"] + ["+<%s>" % f for f in c + cxx])

    # The core carries its own miniz; M5GFX and others may carry another.
    # Rename the core's inside its own archive, references included.
    def prefix_miniz(target, source, env):
        cc = env.subst("$CC")
        cc = cc if os.path.isabs(cc) else env.WhereIs(cc)
        objcopy, nm = cc[:-3] + "objcopy", cc[:-3] + "nm"
        archive = str(target[0])
        names = set()
        out = subprocess.run([nm, "-g", "--defined-only", archive], capture_output=True, text=True).stdout
        for line in out.splitlines():
            parts = line.split()
            if len(parts) == 3 and parts[2].startswith(("tdefl_", "tinfl_", "mz_")):
                names.add(parts[2])
        mapfile = archive + ".miniz-map"
        with open(mapfile, "w") as f:
            f.writelines("%s palm_%s\n" % (n, n) for n in sorted(names))
        subprocess.run([objcopy, "--redefine-syms=" + mapfile, archive], check=True)

    env.AddPostAction(lib, prefix_miniz)  # noqa: F821

    glue_dir = os.path.join(ROOT, "src", "palm")
    glue = core.BuildLibrary(os.path.join("$BUILD_DIR", "palmcore"), glue_dir,
                             src_filter=["-<*>", "+<palm_core.cpp>"])
    env.Prepend(LIBS=[glue, lib])  # noqa: F821
