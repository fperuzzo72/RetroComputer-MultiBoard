#!/usr/bin/env bash
# tools/palmhost - the Palm V on the development machine, through the same
# src/palm/palm_core.cpp the boards build. Use it first, as machost for the Mac.
#
#   tools/palmhost/build.sh                       (a few minutes the first time)
#   tools/palmhost/palmhost roms/palm/palmv33.rom "run 10; status; shot boot.png"
#
# The core is third_party/cloudpilot-emu (a submodule), with
# patches/cloudpilot/ applied as the board build applies them. Source lists
# come from its own Makefiles, so they never drift. Objects go to
# tools/palmhost/build/ (gitignored).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="$ROOT/third_party/cloudpilot-emu/src"
OUT="$HERE/build"
JOBS="${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc)}"
mkdir -p "$OUT"

python3 -I "$ROOT/tools/palm_core.py" --patch
python3 -I "$ROOT/tools/palm_silkscreen.py" "$SRC/cloudpilot/native/Silkscreen.cpp" "$OUT/silkscreen_gray.h" >/dev/null
python3 -I "$ROOT/tools/palm_core.py" --lists "$OUT"

cat > "$OUT/Makefile" <<'MK'
OBJ := $(CURDIR)/obj
INC := $(shell cat inc.txt) -I$(CURDIR) -I$(ROOT)/src/palm
C_SRC := $(shell cat c.txt)
CXX_SRC := $(shell cat cxx.txt) cloudpilot/emulator/stacktrace.cpp
FLAGS := -O2 -w -DEMULATION_LEVEL=EMULATION_UNIX -DNDEBUG -DPALM_HEAP_TABLES $(PALM_EXTRA)
COBJ := $(patsubst %.c,$(OBJ)/%.o,$(C_SRC))
CXXOBJ := $(patsubst %.cpp,$(OBJ)/%.o,$(CXX_SRC))
all: $(HERE)/palmhost
$(OBJ)/%.o: $(SRC)/%.c
	@mkdir -p $(dir $@) && cd $(dir $(SRC)/$*) && $(CC) -std=gnu99 $(FLAGS) $(INC) -c -o $@ $<
$(OBJ)/%.o: $(SRC)/%.cpp
	@mkdir -p $(dir $@) && cd $(dir $(SRC)/$*) && $(CXX) -std=c++17 $(FLAGS) $(INC) -c -o $@ $<
$(OBJ)/palm_core.o: $(ROOT)/src/palm/palm_core.cpp $(ROOT)/src/palm/palm_core.h
	@mkdir -p $(dir $@) && $(CXX) -std=c++17 $(FLAGS) $(INC) -c -o $@ $<
$(OBJ)/palmhost.o: $(HERE)/palmhost.c $(ROOT)/src/palm/palm_core.h silkscreen_gray.h
	@mkdir -p $(dir $@) && $(CC) -O2 $(PALM_EXTRA) -I$(CURDIR) -I$(ROOT)/src/palm -c -o $@ $<
$(OBJ)/heap_tables.o: $(HERE)/heap_tables.c
	@mkdir -p $(dir $@) && $(CC) -O2 -c -o $@ $<
$(HERE)/palmhost: $(COBJ) $(CXXOBJ) $(OBJ)/palm_core.o $(OBJ)/palmhost.o $(OBJ)/heap_tables.o
	@$(CXX) -o $@ $^ -lpthread -lz
MK
make -C "$OUT" -j"$JOBS" PALM_EXTRA="${PALM_EXTRA--DPALM_CYCLE_BATCH=64}" SRC="$SRC" ROOT="$ROOT" HERE="$HERE" CC="${CC:-cc}" CXX="${CXX:-c++}"
echo "built: $HERE/palmhost"
