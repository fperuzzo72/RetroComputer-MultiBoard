// The Agenda's preview captures as the Paper Mono shows them, through the
// firmware's own src/boards/eink/agenda_view.cpp (and Agenda-PaperS3's
// kindle/scale.cpp under it). Each 540x960 PGM (or 960x540, the week view,
// turned back upright) becomes name-pm.pgm, 480x800, the panel as held for
// the Agenda, read back out of the panel canvas so the turn is checked too.
//   make -C tools/agenda_eink && tools/agenda_eink/shots [-t threshold] <file.pgm>...
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "agenda_view.h"
#include "canvas.h"
#include "ui/canvas.h"

int main(int argc, char** argv) {
    int threshold = AGENDA_THRESHOLD;
    int i = 1;
    if (argc > 2 && !strcmp(argv[1], "-t")) { threshold = atoi(argv[2]); i = 3; }
    if (!agenda_view_begin()) return 1;
    std::vector<uint8_t> panel(CANVAS_BYTES);
    for (; i < argc; i++) {
        FILE* f = fopen(argv[i], "rb");
        if (!f) continue;
        int w, h, mx;
        if (fscanf(f, "P5 %d %d %d", &w, &h, &mx) != 3 || w * h != gfx::W * gfx::H) { fclose(f); continue; }
        fgetc(f);
        std::vector<uint8_t> grey(w * h), canvas(gfx::STRIDE * gfx::H, 0);
        if (fread(grey.data(), 1, grey.size(), f) != grey.size()) { fclose(f); continue; }
        fclose(f);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                if (grey[y * w + x] <= 127) continue;
                const int ux = w == gfx::W ? x : gfx::W - 1 - y, uy = w == gfx::W ? y : x;
                canvas[uy * gfx::STRIDE + (ux >> 3)] |= 0x80 >> (ux & 7);
            }
        agenda_view_draw(canvas.data(), panel.data(), threshold);
        // as held: (x, y) is upright (799 - y, x), which canvas_px's frame holds
        std::vector<uint8_t> out(AGENDA_VIEW_W * AGENDA_VIEW_H);
        for (int y = 0; y < AGENDA_VIEW_H; y++)
            for (int x = 0; x < AGENDA_VIEW_W; x++) {
                int px = CANVAS_W - 1 - y, py = x;
#if EINK_UPSIDE_DOWN
                px = CANVAS_W - 1 - px;
                py = CANVAS_H - 1 - py;
#endif
                const bool white = panel[py * (CANVAS_W / 8) + (px >> 3)] & (0x80 >> (px & 7));
                out[y * AGENDA_VIEW_W + x] = white ? 255 : 0;
            }
        std::string name = argv[i];
        name = name.substr(0, name.size() - 4) + "-pm.pgm";
        FILE* o = fopen(name.c_str(), "wb");
        fprintf(o, "P5\n%d %d\n255\n", AGENDA_VIEW_W, AGENDA_VIEW_H);
        fwrite(out.data(), 1, out.size(), o);
        fclose(o);
    }
    return 0;
}
