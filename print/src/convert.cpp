#include "convert.h"
#include "pict.h"

#include <stdlib.h>

bool convert_picts(int out_fd, const uint8_t* data, const size_t* offs, size_t npages,
                   int page_w, int page_h, const char* title, const char* creator, long now,
                   char* note, size_t notesz)
{
    if (note && notesz) note[0] = 0;
    PdfWriter* w = (PdfWriter*)malloc(sizeof(PdfWriter));
    if (!w) return false;
    if (!pdf_begin(w, out_fd, title, creator, now)) {
        pdf_abort(w);
        free(w);
        return false;
    }
    char pn[256];
    for (size_t i = 0; i < npages; i++) {
        size_t a = offs[i], b = offs[i + 1];
        if (b < a) b = a;
        pict_render(w, data + a, b - a, page_w, page_h, pn, sizeof pn);
        if (pn[0] && note && notesz) {
            // "page N: ..." for the first pages with notes
            Buf m;
            buf_init(&m, 512);
            size_t used = strlen(note);
            if (used) buf_puts(&m, "; ");
            buf_puts(&m, "page ");
            buf_int(&m, (long)(i + 1));
            buf_puts(&m, ": ");
            buf_puts(&m, pn);
            if (!m.err && used + m.n < notesz) {
                memcpy(note + used, m.p, m.n);
                note[used + m.n] = 0;
            }
            buf_free(&m);
        }
    }
    bool ok = pdf_end(w);
    free(w);
    return ok;
}
