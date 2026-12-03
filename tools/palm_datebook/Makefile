AGENDA ?= $(HOME)/github/Agenda-PaperS3/src
SRC = main.cpp ../../src/boards/eink/palm_datebook.cpp $(AGENDA)/model/appt.cpp $(AGENDA)/store/birthdays.cpp

datebook: $(SRC) ../../src/boards/eink/palm_datebook.h
	c++ -std=gnu++2a -O1 -Wall -DPALM_DATEBOOK_HOST -I../../src/boards/eink -I$(AGENDA) -o $@ $(SRC)
