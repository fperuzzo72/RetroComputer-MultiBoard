// The Palm's Date Book from a copy of the card, on the Mac: the same
// palm_datebook.cpp the boards run, against the Agenda's own parser.
//
//   make -C tools/palm_datebook
//   ./tools/palm_datebook/datebook <card root> <out.pdb>
//
// Compare with ~/github/palm-emulator/tools/agenda2datebook.py: `cmp -i`
// past the header's two times (bytes 36-43), or PALM_NOW for both.
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <dirent.h>
#include <fstream>
#include <sstream>

#include "palm_datebook.h"
#include "store/storage.h"

struct FolderStorage : Storage {
    std::string root;
    bool read(const std::string &path, std::string *out) override {
        std::ifstream f(root + path, std::ios::binary);
        if (!f) return false;
        std::stringstream s;
        s << f.rdbuf();
        *out = s.str();
        return true;
    }
    bool write_atomic(const std::string &, const std::string &) override { return false; }
    bool list(const std::string &dir, std::vector<std::string> *names) override {
        DIR *d = opendir((root + dir).c_str());
        if (!d) return false;
        while (dirent *e = readdir(d))
            if (e->d_name[0] != '.') names->push_back(e->d_name);
        closedir(d);
        return true;
    }
};

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "datebook <card root> <out.pdb>\n"); return 2; }
    FolderStorage card;
    card.root = argv[1];
    const char *now = getenv("PALM_NOW");
    const uint32_t palm_now = now ? (uint32_t)strtoul(now, nullptr, 10) : (uint32_t)(time(nullptr) + 2082844800u);
    DatebookCounts c;
    const std::string pdb = palm_datebook_build(&card, palm_now, &c);
    FILE *f = fopen(argv[2], "wb");
    if (!f) { perror(argv[2]); return 1; }
    fwrite(pdb.data(), 1, pdb.size(), f);
    fclose(f);
    printf("%s: %d agenda, %d series, %d iCloud, %d iCloud hidden as own, %d birthdays, %d skipped; %zu bytes, hash %08x\n",
           argv[2], c.own, c.series, c.cloud, c.hidden, c.birthdays, c.skipped, pdb.size(), palm_datebook_hash(pdb));
    return 0;
}
