/*
 * test_vt.c - host unit test for the terminal core (vt.c).
 *   cc -Wall -O1 -o test_vt tools/terminal/test_vt.c tools/terminal/vt.c && ./test_vt
 *
 * Besides checking individual sequences it checks the damage tracking the
 * Mac front end depends on: a simulated screen that only applies the
 * reported scroll (scroll_n) and redraws the dirty rows must always equal
 * the cell buffer, for random mixes of output and control sequences.
 */
#include "vt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
static char replies[256];

static void on_reply(void *ctx, const char *s, int n)
{
    (void)ctx;
    strncat(replies, s, n);
}

static void feed(VT *vt, const char *s) { vt_feed(vt, (const unsigned char *)s, (long)strlen(s)); }

static void row_text(VT *vt, int y, char *out)
{
    int x, n = vt->cols;
    for (x = 0; x < vt->cols; x++) out[x] = (char)VT_CELL(vt, x, y).ch;
    while (n > 0 && out[n - 1] == ' ') n--;
    out[n] = 0;
}

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void expect_row(VT *vt, int y, const char *want, int line)
{
    char got[VT_MAX_COLS + 1];
    row_text(vt, y, got);
    checks++;
    if (strcmp(got, want)) {
        failures++;
        printf("FAIL line %d: row %d = \"%s\", want \"%s\"\n", line, y, got, want);
    }
}
#define ROW(vt, y, s) expect_row(vt, y, s, __LINE__)
#define CUR(vt, x, y) CHECK((vt)->cx == (x) && (vt)->cy == (y), "cursor %d,%d want %d,%d", (vt)->cx, (vt)->cy, x, y)

static void fresh(VT *vt, int cols, int rows)
{
    memset(vt, 0, sizeof *vt);
    vt->reply = on_reply;
    vt_init(vt, cols, rows);
    replies[0] = 0;
}

static void test_basic(void)
{
    VT vt;
    fresh(&vt, 10, 4);
    feed(&vt, "hello\r\nworld");
    ROW(&vt, 0, "hello"); ROW(&vt, 1, "world"); CUR(&vt, 5, 1);
    feed(&vt, "\b\bXY");
    ROW(&vt, 1, "worXY");
    feed(&vt, "\tT");
    CUR(&vt, 9, 1);
    ROW(&vt, 1, "worXY   T");   /* tab stop at column 8 */
    /* autowrap: the 10th column sets wrapnext, the 11th char wraps */
    feed(&vt, "\r\n0123456789");
    CUR(&vt, 9, 2);
    feed(&vt, "A");
    ROW(&vt, 2, "0123456789"); ROW(&vt, 3, "A");
    /* scrolling at the bottom */
    feed(&vt, "\r\nlast");
    ROW(&vt, 0, "worXY   T"); ROW(&vt, 3, "last");
    vt_free(&vt);
}

static void test_cursor_and_erase(void)
{
    VT vt;
    fresh(&vt, 20, 5);
    feed(&vt, "\033[2J\033[3;5HX");
    ROW(&vt, 2, "    X"); CUR(&vt, 5, 2);
    feed(&vt, "\033[A\033[2DY");           /* up 1, left 2 */
    ROW(&vt, 1, "   Y");
    feed(&vt, "\033[10CZ");                 /* right 10 */
    ROW(&vt, 1, "   Y          Z");
    feed(&vt, "\033[H\033[5B");             /* home, down 5: clamps at the bottom */
    CUR(&vt, 0, 4);
    feed(&vt, "\033[1;1Habcdefghij\033[1;4H\033[K");
    ROW(&vt, 0, "abc");
    feed(&vt, "\033[1;1Habcdefghij\033[1;4H\033[1K");
    ROW(&vt, 0, "    efghij");
    feed(&vt, "\033[1;1Habcdefghij\033[1;3H\033[3X");
    ROW(&vt, 0, "ab   fghij");
    feed(&vt, "\033[1;3H\033[2P");
    ROW(&vt, 0, "ab fghij");
    feed(&vt, "\033[1;3H\033[2@");
    ROW(&vt, 0, "ab   fghij");
    feed(&vt, "\033[1;1H\033[4h12\033[4l");   /* insert mode */
    ROW(&vt, 0, "12ab   fghij");
    feed(&vt, "\033[3;1H\033[J");
    ROW(&vt, 2, ""); ROW(&vt, 1, "   Y          Z");
    feed(&vt, "\033[2;20H\033[1J");
    ROW(&vt, 0, ""); ROW(&vt, 1, "");
    feed(&vt, "\033[5;7H\033[G");
    CUR(&vt, 0, 4);
    feed(&vt, "\033[3d\033[4`");
    CUR(&vt, 3, 2);
    vt_free(&vt);
}

static void test_scroll_region(void)
{
    VT vt;
    int i;
    char b[16];
    fresh(&vt, 10, 6);
    for (i = 0; i < 6; i++) {
        snprintf(b, sizeof b, "%sline%d", i ? "\r\n" : "", i);
        feed(&vt, b);
    }
    feed(&vt, "\033[2;4r");                 /* rows 2..4 */
    CUR(&vt, 0, 0);
    feed(&vt, "\033[4;1H\nX");              /* LF at the region bottom scrolls the region */
    ROW(&vt, 0, "line0"); ROW(&vt, 1, "line2"); ROW(&vt, 2, "line3"); ROW(&vt, 3, "X"); ROW(&vt, 5, "line5");
    feed(&vt, "\033[2;1H\033M");             /* RI at the region top */
    ROW(&vt, 1, ""); ROW(&vt, 2, "line2"); ROW(&vt, 3, "line3"); ROW(&vt, 4, "line4");
    feed(&vt, "\033[3;1H\033[L");            /* IL */
    ROW(&vt, 2, ""); ROW(&vt, 3, "line2"); ROW(&vt, 4, "line4");
    feed(&vt, "\033[2;1H\033[2M");           /* DL 2 */
    ROW(&vt, 1, "line2"); ROW(&vt, 2, ""); ROW(&vt, 3, ""); ROW(&vt, 4, "line4"); ROW(&vt, 5, "line5");
    feed(&vt, "\033[r");
    CHECK(vt.top == 0 && vt.bot == 5, "region reset");
    feed(&vt, "\033[6;1H\033[2S");         /* SU 2 */
    ROW(&vt, 0, ""); ROW(&vt, 2, "line4"); ROW(&vt, 3, "line5"); ROW(&vt, 5, "");
    feed(&vt, "\033[T");                    /* SD 1 */
    ROW(&vt, 0, ""); ROW(&vt, 3, "line4"); ROW(&vt, 4, "line5");
    /* origin mode: CUP is relative to the region */
    feed(&vt, "\033[3;5r\033[?6h\033[1;1HO\033[?6l");
    ROW(&vt, 2, "O");
    vt_free(&vt);
}

static void test_sgr_and_modes(void)
{
    VT vt;
    fresh(&vt, 20, 4);
    feed(&vt, "\033[1;7;31;42mA\033[0mB\033[94mC\033[38;5;3mD\033[38;2;255;0;255mE\033[39;49m");
    CHECK(VT_CELL(&vt, 0, 0).attr == (VT_BOLD | VT_REVERSE), "attr A %x", VT_CELL(&vt, 0, 0).attr);
    CHECK(VT_CELL(&vt, 0, 0).fg == 1 && VT_CELL(&vt, 0, 0).bg == 2, "colour A");
    CHECK(VT_CELL(&vt, 1, 0).attr == 0 && VT_CELL(&vt, 1, 0).fg == VT_DEFAULT_COLOR, "B plain");
    CHECK(VT_CELL(&vt, 2, 0).fg == 12, "bright blue %d", VT_CELL(&vt, 2, 0).fg);
    CHECK(VT_CELL(&vt, 3, 0).fg == 3, "256 colour");
    CHECK(VT_CELL(&vt, 4, 0).fg == 5, "rgb colour %d", VT_CELL(&vt, 4, 0).fg);
    feed(&vt, "\033[?1h");
    CHECK(vt.appcursor == 1, "DECCKM");
    feed(&vt, "\033[?25l");
    CHECK(vt.cursor_visible == 0, "DECTCEM");
    feed(&vt, "\033[?7l\r0123456789012345678901234");
    ROW(&vt, 1, "");
    CHECK(VT_CELL(&vt, 19, 0).ch == '4', "no-wrap overwrites the last column");
    feed(&vt, "\033[?7h");
    /* alternate screen keeps the main screen */
    feed(&vt, "\033[2;1Hmain\033[?1049h");
    ROW(&vt, 1, "");
    feed(&vt, "alt\033[?1049l");
    ROW(&vt, 1, "main");
    CUR(&vt, 4, 1);
    /* save/restore cursor */
    feed(&vt, "\0337\033[4;4H\0338");
    CUR(&vt, 4, 1);
    feed(&vt, "\033[s\033[1;1H\033[u");
    CUR(&vt, 4, 1);
    vt_free(&vt);
}

static void test_reports(void)
{
    VT vt;
    fresh(&vt, 80, 24);
    feed(&vt, "\033[5;10H\033[6n");
    CHECK(strcmp(replies, "\033[5;10R") == 0, "CPR \"%s\"", replies + 1);
    replies[0] = 0;
    feed(&vt, "\033[c");
    CHECK(strcmp(replies, "\033[?1;2c") == 0, "DA");
    replies[0] = 0;
    feed(&vt, "\033[5n");
    CHECK(strcmp(replies, "\033[0n") == 0, "DSR 5");
    replies[0] = 0;
    /* busybox vi asks for the size like this */
    feed(&vt, "\0337\033[r\033[999;999H\033[6n\0338");
    CHECK(strcmp(replies, "\033[24;80R") == 0, "size query \"%s\"", replies + 1);
    vt_free(&vt);
}

static void test_charsets_utf8(void)
{
    VT vt;
    fresh(&vt, 20, 3);
    feed(&vt, "\033(0lqk\033(Bx\xc3\xa9\xe2\x80\xa2\xe2\x94\x80\xe2\x82\xac\xf0\x9f\x98\x80!");
    CHECK(VT_CELL(&vt, 0, 0).ch == '+' && VT_CELL(&vt, 1, 0).ch == '-' && VT_CELL(&vt, 2, 0).ch == '+', "DEC graphics");
    CHECK(VT_CELL(&vt, 3, 0).ch == 'x', "back to ASCII");
    CHECK(VT_CELL(&vt, 4, 0).ch == 0x8E, "e acute -> Mac Roman 0x8E, got %02x", VT_CELL(&vt, 4, 0).ch);
    CHECK(VT_CELL(&vt, 5, 0).ch == 0xA5, "bullet");
    CHECK(VT_CELL(&vt, 6, 0).ch == '-', "box drawing");
    CHECK(VT_CELL(&vt, 7, 0).ch == 0xDB, "euro");
    CHECK(VT_CELL(&vt, 8, 0).ch == '?' && VT_CELL(&vt, 9, 0).ch == '!', "4-byte UTF-8 -> ?");
    /* OSC title and DCS strings are swallowed */
    feed(&vt, "\r\n\033]0;title\007ok\033P1$r\033\\!");
    ROW(&vt, 1, "ok!");
    /* SO/SI with G1 = graphics */
    feed(&vt, "\r\n\033)0\016q\017q");
    ROW(&vt, 2, "-q");
    CHECK(vt_macroman_to_unicode(0x8E) == 0xE9, "macroman -> unicode");
    {
        char o[4];
        CHECK(vt_utf8_encode(0xE9, o) == 2 && (unsigned char)o[0] == 0xC3 && (unsigned char)o[1] == 0xA9, "utf8 encode");
    }
    vt_free(&vt);
}

static void test_resize(void)
{
    VT vt;
    fresh(&vt, 10, 4);
    feed(&vt, "a\r\nb\r\nc\r\nd");
    vt_resize(&vt, 20, 2);
    ROW(&vt, 0, "c"); ROW(&vt, 1, "d"); CUR(&vt, 1, 1);
    vt_resize(&vt, 5, 6);
    ROW(&vt, 0, "c"); ROW(&vt, 1, "d"); ROW(&vt, 5, "");
    CHECK(vt.bot == 5, "region follows the size");
    vt_free(&vt);
}

/* Simulated front end: keeps its own copy of the screen and applies the
   damage report exactly as main.c does (scroll, then redraw dirty rows). */
static void apply_damage(VT *vt, VTCell *screen)
{
    int y;
    if (!vt->full_redraw && vt->scroll_n) {
        int t = vt->scroll_top, b = vt->scroll_bot, n = vt->scroll_n, h = b - t + 1;
        if (n > 0) {
            memmove(&screen[t * vt->cols], &screen[(t + n) * vt->cols], (h - n) * vt->cols * sizeof(VTCell));
            memset(&screen[(b - n + 1) * vt->cols], 0x55, n * vt->cols * sizeof(VTCell));   /* garbage */
        } else {
            n = -n;
            memmove(&screen[(t + n) * vt->cols], &screen[t * vt->cols], (h - n) * vt->cols * sizeof(VTCell));
            memset(&screen[t * vt->cols], 0x55, n * vt->cols * sizeof(VTCell));
        }
    }
    for (y = 0; y < vt->rows; y++)
        if (vt->full_redraw || vt->dirty[y])
            memcpy(&screen[y * vt->cols], &VT_CELL(vt, 0, y), vt->cols * sizeof(VTCell));
    vt_clear_damage(vt);
}

static void test_damage_random(void)
{
    static const char *pieces[] = {
        "x", "hello world ", "\r\n", "\n", "\r", "\b", "\t", "\033M", "\033D", "\033E",
        "\033[L", "\033[2L", "\033[M", "\033[3M", "\033[S", "\033[2T", "\033[2J", "\033[K",
        "\033[3;7r", "\033[r", "\033[1;5r", "\033[H", "\033[10;3H", "\033[6;1H", "\033[A", "\033[5B",
        "\033[P", "\033[2@", "\033[7m", "\033[0m", "\033[?1049h", "\033[?1049l", "\0337", "\0338",
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "\033[X", "\033[1J", "\033[4h", "\033[4l"
    };
    VT vt;
    VTCell *screen;
    int round, i, y, bad = 0, scrolls = 0;
    unsigned seed = 12345;
    fresh(&vt, 30, 10);
    screen = (VTCell *)malloc(30 * 10 * sizeof(VTCell));
    apply_damage(&vt, screen);
    for (round = 0; round < 20000 && !bad; round++) {
        int k = 1 + (seed >> 16) % 6;
        for (i = 0; i < k; i++) {
            seed = seed * 1103515245 + 12345;
            feed(&vt, pieces[(seed >> 16) % (sizeof pieces / sizeof pieces[0])]);
        }
        if (!vt.full_redraw && vt.scroll_n) scrolls++;
        apply_damage(&vt, screen);
        for (y = 0; y < vt.rows; y++)
            if (memcmp(&screen[y * vt.cols], &VT_CELL(&vt, 0, y), vt.cols * sizeof(VTCell))) {
                bad = 1;
                printf("FAIL damage tracking: row %d differs after round %d\n", y, round);
                break;
            }
    }
    checks++;
    if (bad) failures++;
    CHECK(scrolls > 1000, "only %d rounds used the scroll optimisation", scrolls);
    free(screen);
    vt_free(&vt);
}

int main(void)
{
    test_basic();
    test_cursor_and_erase();
    test_scroll_region();
    test_sgr_and_modes();
    test_reports();
    test_charsets_utf8();
    test_resize();
    test_damage_random();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
