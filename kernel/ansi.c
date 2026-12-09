#include "ansi.h"

#define SLOTS   8
#define PARAMS  16
#define DEF_ATTR 0x1F                   // the console's normal ink on paper

enum { S_TEXT, S_ESC, S_CSI, S_OSC, S_OSC_ESC, S_CHARSET, S_UTF8 };

static struct ansi {
    struct console *con;
    int state;
    int p[PARAMS], np;
    int priv;                           // '?' sequences
    char lead;                          // '?', '>' or '=' right after CSI
    char inter;                         // '$', ' ' ... before the final byte
    char osc[24];                       // the start of an OSC string
    int on, is_osc;
    int fg, bg, bold, rev;              // -1 = default
    int sr, sc;                         // saved cursor
    int top, bot;                       // scroll region (-1 = whole screen)
    uint32_t cp;                        // UTF-8 being assembled
    int need;
} slots[SLOTS];

// ANSI colour number -> the VGA ink index of the VXOS palette
static const uint8_t ink_of[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };

static struct ansi *slot(struct console *con)
{
    for (int i = 0; i < SLOTS; i++)
        if (slots[i].con == con)
            return &slots[i];
    for (int i = 0; i < SLOTS; i++)
        if (!slots[i].con) {
            struct ansi *a = &slots[i];
            for (uint32_t k = 0; k < sizeof *a; k++) ((uint8_t *)a)[k] = 0;
            a->con = con;
            a->fg = a->bg = -1;
            a->top = a->bot = -1;
            return a;
        }
    return &slots[0];
}

void ansi_reset(struct console *con)
{
    for (int i = 0; i < SLOTS; i++)
        if (slots[i].con == con) {
            slots[i].con = 0;
            term_target(con);
            term_setcolor(DEF_ATTR);
        }
}

static void apply_color(struct ansi *a)
{
    int fg = a->fg < 0 ? 15 : a->fg;                // default: dark ink
    int bg = a->bg < 0 ? 1 : a->bg;                 // default: paper
    if (a->bold && fg < 8 && a->fg >= 0) fg += 8;
    if (a->rev) {                                   // highlight: grey band
        bg = 7;
        if (fg == 7) fg = 15;
    }
    term_setcolor((uint8_t)((bg << 4) | (fg & 15)));
}

static void sgr(struct ansi *a)
{
    if (!a->np) { a->p[0] = 0; a->np = 1; }
    for (int i = 0; i < a->np; i++) {
        int v = a->p[i];
        if (v == 0) { a->fg = a->bg = -1; a->bold = a->rev = 0; }
        else if (v == 1) a->bold = 1;
        else if (v == 22) a->bold = 0;
        else if (v == 7) a->rev = 1;
        else if (v == 27) a->rev = 0;
        else if (v >= 30 && v <= 37) a->fg = ink_of[v - 30];
        else if (v == 39) a->fg = -1;
        else if (v >= 40 && v <= 47) a->bg = v == 40 ? -1 : (v == 47 ? 7 : ink_of[v - 40]);
        else if (v == 49) a->bg = -1;
        else if (v >= 90 && v <= 97) a->fg = ink_of[v - 90] + 8;
        else if (v >= 100 && v <= 107) a->bg = 7;
        else if ((v == 38 || v == 48) && i + 1 < a->np) {
            // 256-colour / truecolour: pick the nearest of our 16
            int idx = 7;
            if (a->p[i + 1] == 5 && i + 2 < a->np) {
                int n = a->p[i + 2];
                idx = n < 8 ? ink_of[n] : n < 16 ? ink_of[n - 8] + 8 : 7;
                i += 2;
            } else if (a->p[i + 1] == 2 && i + 4 < a->np) {
                int r = a->p[i + 2], g = a->p[i + 3], b = a->p[i + 4];
                int k = (r > 127 ? 1 : 0) | (g > 127 ? 2 : 0) | (b > 127 ? 4 : 0);
                idx = ink_of[k] + ((r + g + b) > 500 ? 8 : 0);
                i += 4;
            }
            if (v == 38) a->fg = idx;
            else a->bg = (idx == 0 || idx == 15) ? -1 : 7;
        }
    }
    apply_color(a);
}

static int arg(struct ansi *a, int i, int def)
{
    return i < a->np && a->p[i] > 0 ? a->p[i] : def;
}

static int rows_of(struct console *c) { return term_visible_rows(c); }

void (*ansi_reply)(struct console *con, const char *s, int n);

static void reply(struct ansi *a, const char *s)
{
    int n = 0;
    while (s[n]) n++;
    if (ansi_reply)
        ansi_reply(a->con, s, n);
}

static void put_num(char *b, int *k, int v)
{
    char d[12];
    int dn = 0;
    if (v < 0) v = 0;
    do { d[dn++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (dn) b[(*k)++] = d[--dn];
}

// a program asked the terminal something: answer like a modern xterm would
static int query(struct ansi *a, char f, int row, int col)
{
    char b[48];
    int k = 0;
    if (f == 'c' && a->lead != '>' && !a->inter) {          // DA1: who are you?
        reply(a, "\x1b[?62;22c");
        return 1;
    }
    if (f == 'c' && a->lead == '>') {                        // DA2
        reply(a, "\x1b[>1;10;0c");
        return 1;
    }
    if (f == 'n' && !a->lead && a->np && a->p[0] == 6) {    // where's the cursor?
        b[k++] = 27; b[k++] = '[';
        put_num(b, &k, row + 1);
        b[k++] = ';';
        put_num(b, &k, col + 1);
        b[k++] = 'R';
        b[k] = 0;
        reply(a, b);
        return 1;
    }
    if (f == 'n' && !a->lead && a->np && a->p[0] == 5) {    // are you ok?
        reply(a, "\x1b[0n");
        return 1;
    }
    if (f == 'p' && a->inter == '$') {                       // DECRQM: not supported
        b[k++] = 27; b[k++] = '[';
        if (a->lead == '?') b[k++] = '?';
        put_num(b, &k, a->np ? a->p[0] : 0);
        b[k++] = ';'; b[k++] = '0'; b[k++] = '$'; b[k++] = 'y';
        b[k] = 0;
        reply(a, b);
        return 1;
    }
    if (a->lead == '?' && f == 'u') return 1;               // kitty keys: no
    if (a->lead == '>' && (f == 'q' || f == 'u' || f == 'm')) return 1;
    if (a->lead == '<' || a->lead == '=') return 1;
    return 0;
}

static void osc_done(struct ansi *a)
{
    if (!a->is_osc)
        return;
    a->osc[a->on] = 0;
    // OSC 10 / 11 ;? = what colour are the text and the paper?
    if (a->osc[0] == '1' && (a->osc[1] == '0' || a->osc[1] == '1') &&
        a->osc[2] == ';' && a->osc[3] == '?')
        reply(a, a->osc[1] == '1' ? "\x1b]11;rgb:ffff/ffff/ffff\x1b\\"
                                  : "\x1b]10;rgb:2828/2828/2e2e\x1b\\");
}

static void csi(struct ansi *a, char f)
{
    struct console *c = a->con;
    int row, col;
    term_cur_get(c, &row, &col);
    if (query(a, f, row, col))
        return;
    int rows = rows_of(c), cols = term_cols(c);
    int top = a->top < 0 ? 0 : a->top, bot = a->bot < 0 ? rows - 1 : a->bot;
    switch (f) {
    case 'A': term_cur_set(c, row - arg(a, 0, 1), col); break;
    case 'B': case 'e': term_cur_set(c, row + arg(a, 0, 1), col); break;
    case 'C': case 'a': term_cur_set(c, row, col + arg(a, 0, 1)); break;
    case 'D': term_cur_set(c, row, col - arg(a, 0, 1)); break;
    case 'E': term_cur_set(c, row + arg(a, 0, 1), 0); break;
    case 'F': term_cur_set(c, row - arg(a, 0, 1), 0); break;
    case 'G': case '`': term_cur_set(c, row, arg(a, 0, 1) - 1); break;
    case 'd': term_cur_set(c, arg(a, 0, 1) - 1, col); break;
    case 'H': case 'f': term_cur_set(c, arg(a, 0, 1) - 1, arg(a, 1, 1) - 1); break;
    case 'J': {
        int m = a->np ? a->p[0] : 0;
        if (m == 0) {
            term_erase(c, row, col, cols);
            for (int r = row + 1; r < rows; r++) term_erase(c, r, 0, cols);
        } else if (m == 1) {
            for (int r = 0; r < row; r++) term_erase(c, r, 0, cols);
            term_erase(c, row, 0, col + 1);
        } else
            for (int r = 0; r < rows; r++) term_erase(c, r, 0, cols);
        break;
    }
    case 'K': {
        int m = a->np ? a->p[0] : 0;
        if (m == 0) term_erase(c, row, col, cols);
        else if (m == 1) term_erase(c, row, 0, col + 1);
        else term_erase(c, row, 0, cols);
        break;
    }
    case 'X': term_erase(c, row, col, col + arg(a, 0, 1)); break;
    case 'L': term_scroll_region_down(c, row, bot, arg(a, 0, 1)); break;
    case 'M': term_scroll_region(c, row, bot, arg(a, 0, 1)); break;
    case 'S': term_scroll_region(c, top, bot, arg(a, 0, 1)); break;
    case 'T': term_scroll_region_down(c, top, bot, arg(a, 0, 1)); break;
    case 'm': sgr(a); break;
    case 'r':
        a->top = a->np ? arg(a, 0, 1) - 1 : -1;
        a->bot = a->np > 1 ? arg(a, 1, rows) - 1 : -1;
        term_cur_set(c, 0, 0);
        break;
    case 's': a->sr = row; a->sc = col; break;
    case 'u': term_cur_set(c, a->sr, a->sc); break;
    case 'h': case 'l':
        // ?1049 / ?47 / ?1047: the full-screen "alternate screen" --
        // a fresh page to draw on (and a clean one when it ends)
        if (a->priv && (a->p[0] == 1049 || a->p[0] == 47 || a->p[0] == 1047)) {
            for (int r = 0; r < rows; r++) term_erase(c, r, 0, cols);
            term_cur_set(c, 0, 0);
            if (f == 'l') { a->top = a->bot = -1; }
        }
        break;
    default:
        break;                          // n (status), t, c, ... : ignored
    }
}

// a whole code point: show it if we can, as something close if we can't
static void glyph(struct ansi *a, uint32_t cp)
{
    char ch;
    if (cp < 128) ch = (char)cp;
    else if (cp >= 0x2500 && cp <= 0x257F) {         // box drawing
        if (cp == 0x2500 || cp == 0x2501 || cp == 0x2504 || cp == 0x2508 ||
            cp == 0x254C || cp == 0x2550) ch = '-';
        else if (cp == 0x2502 || cp == 0x2503 || cp == 0x2506 || cp == 0x250A ||
                 cp == 0x254E || cp == 0x2551) ch = '|';
        else ch = '+';
    } else if (cp >= 0x2580 && cp <= 0x259F) ch = '#';    // blocks
    else if (cp == 0x2022 || cp == 0x25CF || cp == 0x25CB || cp == 0x2219) ch = '*';
    else if (cp == 0x2026) { term_putc('.'); term_putc('.'); ch = '.'; }
    else if (cp == 0x2190) ch = '<';
    else if (cp == 0x2192 || cp == 0x276F || cp == 0x203A || cp == 0x25B6) ch = '>';
    else if (cp == 0x2191 || cp == 0x25B2) ch = '^';
    else if (cp == 0x2193 || cp == 0x25BC) ch = 'v';
    else if (cp == 0x2713 || cp == 0x2714) ch = 'v';
    else if (cp == 0x2717 || cp == 0x2718 || cp == 0x00D7) ch = 'x';
    else if (cp == 0x2018 || cp == 0x2019) ch = '\'';
    else if (cp == 0x201C || cp == 0x201D) ch = '"';
    else if (cp == 0x2013 || cp == 0x2014) ch = '-';
    else if (cp == 0x00A0) ch = ' ';
    else if (cp >= 0x2800 && cp <= 0x28FF) ch = '.';     // braille spinners
    else if (cp >= 0xFE00 && cp <= 0xFE0F) return;       // variation selectors
    else if (cp == 0x200B || cp == 0x200D) return;
    else ch = '?';
    (void)a;
    term_putc(ch);
}

static void feed1(struct ansi *a, unsigned char ch)
{
    switch (a->state) {
    case S_UTF8:
        if ((ch & 0xC0) == 0x80) {
            a->cp = (a->cp << 6) | (ch & 0x3F);
            if (--a->need == 0) {
                a->state = S_TEXT;
                glyph(a, a->cp);
            }
            return;
        }
        a->state = S_TEXT;              // broken sequence: start over
        break;
    case S_ESC:
        if (ch == '[') {
            a->state = S_CSI; a->np = 0; a->priv = 0; a->p[0] = 0;
            a->lead = 0; a->inter = 0;
            return;
        }
        if (ch == ']' || ch == '_' || ch == 'P' || ch == '^' || ch == 'X') {
            a->state = S_OSC;             // strings: skipped (OSC queries answered)
            a->is_osc = ch == ']';
            a->on = 0;
            return;
        }
        if (ch == '(' || ch == ')') { a->state = S_CHARSET; return; }
        a->state = S_TEXT;
        if (ch == '7') { term_cur_get(a->con, &a->sr, &a->sc); return; }
        if (ch == '8') { term_cur_set(a->con, a->sr, a->sc); return; }
        if (ch == 'M') {                // reverse index
            int r, c;
            term_cur_get(a->con, &r, &c);
            int top = a->top < 0 ? 0 : a->top;
            if (r <= top)
                term_scroll_region_down(a->con, top,
                                        a->bot < 0 ? rows_of(a->con) - 1 : a->bot, 1);
            else
                term_cur_set(a->con, r - 1, c);
            return;
        }
        if (ch == 'c') {                // full reset
            for (int r = 0; r < rows_of(a->con); r++)
                term_erase(a->con, r, 0, term_cols(a->con));
            term_cur_set(a->con, 0, 0);
        }
        return;
    case S_CHARSET:
        a->state = S_TEXT;
        return;
    case S_OSC:                         // window titles etc: skipped
        if (ch == 7) { a->state = S_TEXT; osc_done(a); }
        else if (ch == 27) a->state = S_OSC_ESC;
        else if (a->on < (int)sizeof a->osc - 1) a->osc[a->on++] = (char)ch;
        return;
    case S_OSC_ESC:
        if (ch == '\\') { a->state = S_TEXT; osc_done(a); }
        else a->state = S_OSC;
        return;
    case S_CSI:
        if (ch == '?' || ch == '>' || ch == '=') { a->priv = 1; a->lead = (char)ch; return; }
        if (ch >= 0x20 && ch <= 0x2F) { a->inter = (char)ch; return; }
        if (ch >= '0' && ch <= '9') {
            if (!a->np) a->np = 1;
            a->p[a->np - 1] = a->p[a->np - 1] * 10 + (ch - '0');
            return;
        }
        if (ch == ';' || ch == ':') {
            if (!a->np) a->np = 1;
            if (a->np < PARAMS) a->p[a->np++] = 0;
            return;
        }
        if (ch >= 0x40 && ch <= 0x7E) {
            a->state = S_TEXT;
            csi(a, (char)ch);
        }
        return;
    }
    // plain text
    if (ch == 27) { a->state = S_ESC; return; }
    if (ch >= 0xC0) {
        a->state = S_UTF8;
        a->need = ch >= 0xF0 ? 3 : ch >= 0xE0 ? 2 : 1;
        a->cp = ch & (ch >= 0xF0 ? 7 : ch >= 0xE0 ? 15 : 31);
        return;
    }
    if (ch >= 0x80)
        return;
    if (ch == 7)
        return;                          // bell
    if (ch == '\n' && a->bot >= 0) {     // inside a scroll region
        int r, c;
        term_cur_get(a->con, &r, &c);
        if (r == a->bot) {
            term_scroll_region(a->con, a->top < 0 ? 0 : a->top, a->bot, 1);
            term_cur_set(a->con, r, 0);
            return;
        }
    }
    term_putc((char)ch);
}

void ansi_feed(struct console *con, const char *s, uint64_t n)
{
    struct ansi *a = slot(con);
    term_target(con);
    for (uint64_t i = 0; i < n; i++)
        feed1(a, (unsigned char)s[i]);
}
