# The Agenda's screens as the Paper Mono shows them, on the development
# machine. AGENDA is Agenda-PaperS3's checkout (lib/agenda/library.json
# builds the firmware from the same place).
AGENDA ?= ../../../Agenda-PaperS3
ROOT = ../..
EINK ?= PAPERMONO
CXXFLAGS = -DEINK_BOARD_$(EINK)=1 -DHAVE_MACHINE_AGENDA=1 -std=c++17 -O1 -Wall -Wno-unused-parameter -I$(ROOT)/src/boards/eink -I$(AGENDA)/src \
	-I$(ROOT)/freeink-sdk/libs/ui/FreeInkUI/include

shots: shots.cpp $(ROOT)/src/boards/eink/agenda_view.cpp $(AGENDA)/src/kindle/scale.cpp
	$(CXX) $(CXXFLAGS) $^ -o $@
