/* The Agenda as the Palm's Date Book: DatebookDB.pdb built from the
 * Agenda's files on the card, one way only. What goes in is what the
 * Agenda shows: the month files, the series, the iCloud copy minus what
 * the Agenda hides as its own, and the birthdays as yearly untimed
 * events. Installing it replaces the Palm's whole Date Book (the core's
 * installer deletes the database of the same name first).
 *
 * The same rules as ~/github/palm-emulator/tools/agenda2datebook.py, and
 * byte for byte the same file (tools/palm_datebook checks that), but the
 * appointments are read by the Agenda's own parser (lib/agenda). Plain
 * C++, no Arduino, so the host builds it too. */
#pragma once
#include <cstdint>
#include <string>

struct Storage;

struct DatebookCounts {
    int own, series, cloud, hidden, birthdays, skipped;
};

/* The .pdb as bytes; palm_now is the header's time in seconds since 1904. */
std::string palm_datebook_build(Storage *card, uint32_t palm_now, DatebookCounts *counts);

/* A hash of the database without its two header times: what changed. */
uint32_t palm_datebook_hash(const std::string &pdb);

/* The card as the Agenda reads it (agenda_machine.cpp). */
Storage *agenda_card_storage(void);
