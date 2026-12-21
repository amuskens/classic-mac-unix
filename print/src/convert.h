// PICT pages to one PDF file
#ifndef MP_CONVERT_H
#define MP_CONVERT_H

#include <stddef.h>
#include <stdint.h>

// data holds the pages back to back; page i is [offs[i], offs[i+1]).
// Writes the PDF to out_fd. Returns false if the PDF could not be written;
// pages that are not pictures become empty pages with a note.
bool convert_picts(int out_fd, const uint8_t* data, const size_t* offs, size_t npages,
                   int page_w, int page_h, const char* title, const char* creator, long now,
                   char* note, size_t notesz);

#endif
