"""PlatformIO pre: script for the Palm (see tools/palm_core.py, the post:
half, which builds the core): applies patches/cloudpilot/ and generates
the silkscreen header the board's palm_machine.cpp draws, before any
source is compiled. A post: script's include paths come too late for the
firmware's own sources."""
import os
import subprocess
import sys

Import("env")  # noqa: F821

ROOT = env.subst("$PROJECT_DIR")  # noqa: F821
SRC = os.path.join(ROOT, "third_party", "cloudpilot-emu", "src")
subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "palm_core.py"), "--patch"], check=True)
GEN = os.path.join(env.subst("$BUILD_DIR"), "palmgen")  # noqa: F821
os.makedirs(GEN, exist_ok=True)
subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "palm_silkscreen.py"),
                os.path.join(SRC, "cloudpilot", "native", "Silkscreen.cpp"),
                os.path.join(GEN, "silkscreen_gray.h")], check=True, capture_output=True)
env.Append(CPPPATH=[GEN])  # noqa: F821
# The hottest opcode handlers into IRAM (tools/palm_hot_ops.py says why);
# tools/palm_core.py force-includes this into the core's C files.
subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "palm_hot_ops.py"), "--header",
                os.path.join(ROOT, "tools", "palm_hot_ops.txt"), os.path.join(GEN, "palm_hot_ops.h")], check=True)
