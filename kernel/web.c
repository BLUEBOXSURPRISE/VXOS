#include "web.h"
#include "gfx.h"
#include "font.h"
#include "heap.h"

// The VXOS web renderer. web_layout walks the HTML once per width and
// turns it into a display list of boxes (runs of text, rules, bullets,
// form fields, image stand-ins); web_paint draws the boxes that are on
// screen. Text runs merge while the style stays the same, so a long
// paragraph is a handful of boxes per line, not one per word.

#define MAX_BOXES    16000
#define TEXT_POOL    (512 * 1024)
#define HREF_POOL    (256 * 1024)
#define MAX_LINKS    4000
#define MAX_ANCHORS  512
#define MAX_INPUTS   64
#define MAX_FORMS    16
#define MAX_DEPTH    32
#define VALUE_MAX    160

#define PAD          16                 // page margin, each side
#define LIST_INDENT  28
#define QUOTE_INDENT 24
#define CELL_GAP     18
#define FIELD_H      28

#define COL_TEXT     0x202124
#define COL_HEAD     0x111418
#define COL_LINK     0x1A56C4
#define COL_SOFT     0x5F6368
#define COL_PRE_BG   0xF1F3F5
#define COL_RULE     0xD9DCE1
#define COL_QUOTE    0xC9CED6
#define COL_IMG_BG   0xEEF0F3
#define COL_IMG_INK  0x8A9099
#define COL_FIELD    0xFFFFFF
#define COL_FIELD_ED 0xB9BEC7
#define COL_FOCUS    0x2F6FDE
#define COL_BTN      0xF1F3F4
#define COL_BTN_EDGE 0xC8CCD2
#define COL_TH_BG    0xF4F5F7

enum box_kind { BX_TEXT, BX_RECT, BX_BULLET, BX_FIELD, BX_IMG, BX_FRAME };

#define F_BOLD    1
#define F_ITALIC  2
#define F_UNDER   4

struct wbox {
    int32_t x, y;
    uint16_t w, h;
    uint32_t col;
    uint32_t t;                         // text pool offset
    uint16_t n;                         // text length
    uint8_t kind, scale, flags, pad;
    int16_t link;                       // -1 = not a link
    int16_t input;                      // BX_FIELD: which field
};

enum in_kind { IN_TEXT, IN_PASSWORD, IN_HIDDEN, IN_SUBMIT, IN_CHECK,
               IN_TEXTAREA, IN_SELECT };

struct winput {
    uint8_t kind, checked;
    int8_t form;
    char name[48];
    char value[VALUE_MAX];
    int vlen;
    int box;                            // its BX_FIELD box
};

struct wform {
    char action[WEB_URL_MAX];
    uint8_t post;
};

// --- the loaded page ----------------------------------------------------------

static char *src;
static uint32_t srclen;
static char page_url[WEB_URL_MAX];
static char page_title[128];

static struct wbox *boxes;
static int nbox;
static char *tpool;
static uint32_t tlen;
static char *hpool;
static uint32_t hlen;
static uint32_t link_off[MAX_LINKS];
static int nlinks;
static uint32_t anchor_off[MAX_ANCHORS];
static int32_t anchor_y[MAX_ANCHORS];
static int nanchors;
static struct winput inputs[MAX_INPUTS];
static int ninputs;
static int inputs_seeded;               // values come from HTML only once
static struct wform forms[MAX_FORMS];
static int nforms;
static int focus_in = -1;
static uint32_t laid_w;
static int32_t doc_h;

// --- small helpers ------------------------------------------------------------

static int slen(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static void cpy(char *d, const char *s, int max)
{
    int i = 0;
    for (; s[i] && i < max - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static int is_space(char c)
{
    return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f';
}

static int streq(const char *a, const char *b)
{
    for (int i = 0; ; i++) {
        if (a[i] != b[i])
            return 0;
        if (!a[i])
            return 1;
    }
}

// --- URLs -----------------------------------------------------------------------

static int scheme_len(const char *u)
{
    int i = 0;
    while ((u[i] >= 'a' && u[i] <= 'z') || (u[i] >= 'A' && u[i] <= 'Z') ||
           (i && ((u[i] >= '0' && u[i] <= '9') || u[i] == '+' || u[i] == '-' ||
                  u[i] == '.')))
        i++;
    return i > 0 && u[i] == ':' ? i : 0;
}

// drop "./" and resolve "../" in the path part of an absolute URL
static void tidy_path(char *u, int path_at)
{
    char out[WEB_URL_MAX];
    int k = 0;
    for (int i = 0; i < path_at && k < WEB_URL_MAX - 1; i++)
        out[k++] = u[i];
    int root = k;
    int i = path_at;
    while (u[i] && u[i] != '?' && u[i] != '#') {
        if (u[i] == '/' && u[i + 1] == '.' && (u[i + 2] == '/' || !u[i + 2] ||
                                               u[i + 2] == '?' || u[i + 2] == '#')) {
            i += 2;
            continue;
        }
        if (u[i] == '/' && u[i + 1] == '.' && u[i + 2] == '.' &&
            (u[i + 3] == '/' || !u[i + 3] || u[i + 3] == '?' || u[i + 3] == '#')) {
            while (k > root && out[k - 1] != '/')
                k--;
            if (k > root)
                k--;
            i += 3;
            continue;
        }
        if (k < WEB_URL_MAX - 1)
            out[k++] = u[i];
        i++;
    }
    while (u[i] && k < WEB_URL_MAX - 1)
        out[k++] = u[i++];
    out[k] = 0;
    cpy(u, out, WEB_URL_MAX);
}

void web_join(const char *base, const char *href, char *out, int max)
{
    while (is_space(*href))
        href++;
    if (!href[0]) {
        cpy(out, base, max);
        return;
    }
    if (scheme_len(href)) {                       // already absolute
        cpy(out, href, max);
        return;
    }
    char tmp[WEB_URL_MAX];
    int bs = scheme_len(base);
    int k = 0;
    if (href[0] == '/' && href[1] == '/') {       // //host/path
        for (int i = 0; i <= bs && k < WEB_URL_MAX - 1; i++)
            tmp[k++] = base[i];
        for (int i = 0; href[i] && k < WEB_URL_MAX - 1; i++)
            tmp[k++] = href[i];
        tmp[k] = 0;
        cpy(out, tmp, max);
        return;
    }
    // where the host ends (the path starts) in base
    int p = bs ? bs + 1 : 0;
    if (base[p] == '/' && base[p + 1] == '/') {
        p += 2;
        while (base[p] && base[p] != '/' && base[p] != '?' && base[p] != '#')
            p++;
    }
    int path_at = p;
    if (href[0] == '/') {
        for (int i = 0; i < path_at && k < WEB_URL_MAX - 1; i++)
            tmp[k++] = base[i];
    } else if (href[0] == '#' || href[0] == '?') {
        int end = path_at;
        while (base[end] && base[end] != '#' && (href[0] == '#' || base[end] != '?'))
            end++;
        for (int i = 0; i < end && k < WEB_URL_MAX - 1; i++)
            tmp[k++] = base[i];
    } else {                                      // relative to the folder
        int end = path_at, last = -1;
        while (base[end] && base[end] != '?' && base[end] != '#') {
            if (base[end] == '/')
                last = end;
            end++;
        }
        int keep = last >= 0 ? last + 1 : path_at;
        for (int i = 0; i < keep && k < WEB_URL_MAX - 2; i++)
            tmp[k++] = base[i];
        if (last < 0)
            tmp[k++] = '/';
    }
    for (int i = 0; href[i] && k < WEB_URL_MAX - 1; i++)
        tmp[k++] = href[i];
    tmp[k] = 0;
    tidy_path(tmp, path_at);
    cpy(out, tmp, max);
}

void web_urlencode(const char *in, char *out, int max)
{
    static const char hex[] = "0123456789ABCDEF";
    int n = 0;
    for (int i = 0; in[i] && n < max - 4; i++) {
        char c = in[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
            c == '~')
            out[n++] = c;
        else if (c == ' ')
            out[n++] = '+';
        else {
            out[n++] = '%';
            out[n++] = hex[(c >> 4) & 0xF];
            out[n++] = hex[c & 0xF];
        }
    }
    out[n] = 0;
}

// --- entities + text decoding ------------------------------------------------------

static const struct { const char *name; const char *text; } ents[] = {
    { "amp", "&" }, { "lt", "<" }, { "gt", ">" }, { "quot", "\"" },
    { "apos", "'" }, { "nbsp", " " }, { "copy", "(c)" }, { "reg", "(R)" },
    { "mdash", "--" }, { "ndash", "-" }, { "hellip", "..." }, { "bull", "*" },
    { "middot", "*" }, { "rsquo", "'" }, { "lsquo", "'" }, { "rdquo", "\"" },
    { "ldquo", "\"" }, { "laquo", "<<" }, { "raquo", ">>" }, { "times", "x" },
    { "deg", " deg" }, { "trade", "(TM)" }, { "euro", "EUR" }, { "pound", "GBP" },
    { "rarr", "->" }, { "larr", "<-" }, { "minus", "-" }, { "thinsp", " " },
    { "ensp", " " }, { "emsp", " " }, { "zwj", "" }, { "zwnj", "" },
    { "shy", "" }, { "eacute", "e" }, { "egrave", "e" }, { "aacute", "a" },
    { "agrave", "a" }, { "ouml", "o" }, { "uuml", "u" }, { "auml", "a" },
    { "szlig", "ss" }, { "ccedil", "c" }, { "ntilde", "n" }, { "iacute", "i" },
    { "oacute", "o" }, { "uacute", "u" },
};

// one code point in plain ASCII (the VXOS font has no accents yet)
static const char *cp_ascii(uint32_t cp, char *one)
{
    one[1] = 0;
    if (cp < 128) {
        one[0] = (char)cp;
        return one;
    }
    switch (cp) {
    case 0xA0: case 0x2002: case 0x2003: case 0x2009: return " ";
    case 0x2018: case 0x2019: case 0x2032: return "'";
    case 0x201C: case 0x201D: return "\"";
    case 0x2013: case 0x2212: return "-";
    case 0x2014: return "--";
    case 0x2026: return "...";
    case 0x2022: case 0xB7: return "*";
    case 0xA9: return "(c)";
    case 0x200B: case 0x200E: case 0x200F: case 0xAD: case 0xFEFF: return "";
    }
    if ((cp >= 0xC0 && cp <= 0xC5) || (cp >= 0xE0 && cp <= 0xE5))
        one[0] = cp < 0xE0 ? 'A' : 'a';
    else if (cp == 0xC7 || cp == 0xE7) one[0] = cp < 0xE0 ? 'C' : 'c';
    else if ((cp >= 0xC8 && cp <= 0xCB) || (cp >= 0xE8 && cp <= 0xEB))
        one[0] = cp < 0xE0 ? 'E' : 'e';
    else if ((cp >= 0xCC && cp <= 0xCF) || (cp >= 0xEC && cp <= 0xEF))
        one[0] = cp < 0xE0 ? 'I' : 'i';
    else if (cp == 0xD1 || cp == 0xF1) one[0] = cp < 0xE0 ? 'N' : 'n';
    else if ((cp >= 0xD2 && cp <= 0xD6) || (cp >= 0xF2 && cp <= 0xF6))
        one[0] = cp < 0xE0 ? 'O' : 'o';
    else if ((cp >= 0xD9 && cp <= 0xDC) || (cp >= 0xF9 && cp <= 0xFC))
        one[0] = cp < 0xE0 ? 'U' : 'u';
    else
        one[0] = '?';
    return one;
}

// decode the entity or UTF-8 sequence at s[i]; returns bytes eaten
static int decode_at(const char *s, uint32_t i, uint32_t end, const char **out,
                     char *one)
{
    unsigned char c = (unsigned char)s[i];
    if (c == '&') {
        uint32_t j = i + 1;
        if (j < end && s[j] == '#') {               // &#65; &#x41;
            uint32_t cp = 0;
            int hexa = j + 1 < end && (s[j + 1] == 'x' || s[j + 1] == 'X');
            j += hexa ? 2 : 1;
            uint32_t st = j;
            while (j < end && j - st < 8) {
                char d = s[j];
                if (d >= '0' && d <= '9') cp = cp * (hexa ? 16 : 10) + (uint32_t)(d - '0');
                else if (hexa && lower(d) >= 'a' && lower(d) <= 'f')
                    cp = cp * 16 + (uint32_t)(lower(d) - 'a' + 10);
                else break;
                j++;
            }
            if (j > st) {
                if (j < end && s[j] == ';')
                    j++;
                *out = cp_ascii(cp, one);
                return (int)(j - i);
            }
        } else {
            char nm[10];
            int k = 0;
            while (j < end && k < 9 && ((s[j] >= 'a' && s[j] <= 'z') ||
                                        (s[j] >= 'A' && s[j] <= 'Z') ||
                                        (s[j] >= '0' && s[j] <= '9')))
                nm[k++] = s[j++];
            nm[k] = 0;
            if (k && j < end && s[j] == ';')
                for (unsigned e = 0; e < sizeof ents / sizeof ents[0]; e++)
                    if (streq(nm, ents[e].name)) {
                        *out = ents[e].text;
                        return (int)(j + 1 - i);
                    }
        }
        *out = "&";
        return 1;
    }
    if (c >= 0x80) {                                // UTF-8
        int n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        uint32_t cp = n == 4 ? c & 7 : n == 3 ? c & 15 : n == 2 ? c & 31 : '?';
        for (int k = 1; k < n && i + (uint32_t)k < end; k++)
            cp = (cp << 6) | ((unsigned char)s[i + (uint32_t)k] & 63);
        *out = cp_ascii(n == 1 ? '?' : cp, one);
        return n;
    }
    one[0] = (char)c;
    one[1] = 0;
    *out = one;
    return 1;
}

// --- attributes -------------------------------------------------------------------

// find attr in the tag text [a, b) and copy its (decoded) value
static int attr(uint32_t a, uint32_t b, const char *name, char *out, int max)
{
    int nl = slen(name);
    uint32_t i = a;
    while (i < b) {
        while (i < b && (is_space(src[i]) || src[i] == '/'))
            i++;
        uint32_t ns = i;
        while (i < b && !is_space(src[i]) && src[i] != '=' && src[i] != '>' &&
               src[i] != '/')
            i++;
        int match = (int)(i - ns) == nl;
        for (int k = 0; match && k < nl; k++)
            if (lower(src[ns + (uint32_t)k]) != name[k])
                match = 0;
        while (i < b && is_space(src[i]))
            i++;
        uint32_t vs = i, ve = i;
        if (i < b && src[i] == '=') {
            i++;
            while (i < b && is_space(src[i]))
                i++;
            char q = src[i];
            if (q == '"' || q == '\'') {
                vs = ++i;
                while (i < b && src[i] != q)
                    i++;
                ve = i;
                if (i < b)
                    i++;
            } else {
                vs = i;
                while (i < b && !is_space(src[i]) && src[i] != '>')
                    i++;
                ve = i;
            }
        }
        if (match) {
            int k = 0;
            for (uint32_t j = vs; j < ve && k < max - 4;) {
                const char *t;
                char one[2];
                j += (uint32_t)decode_at(src, j, ve, &t, one);
                for (int m = 0; t[m] && k < max - 1; m++)
                    out[k++] = t[m];
            }
            out[k] = 0;
            return 1;
        }
        if (i == ns)
            i++;
    }
    out[0] = 0;
    return 0;
}

// --- the layout -------------------------------------------------------------------

static struct {
    int32_t x, y, left, right;
    int32_t line_h;
    int line_first;                     // first box on the current line
    int32_t margin;                     // vertical space owed before content
    int bold, italic, under, pre, small, center;
    int head;                           // 1..6 inside a heading
    int link;
    int form;
    int space;                          // a space is owed before the next word
    int stop;                           // the display list is full
    int in_cell;
    int32_t indents[MAX_DEPTH];
    int nind;
    char lists[MAX_DEPTH];              // 'u' / 'o'
    int counters[MAX_DEPTH];
    int nlist;
    int pre_box;
    int32_t pre_y;
    int select_in;                      // the <select> being filled
} L;

static int cur_scale(void)
{
    return (L.head == 1 || L.head == 2) ? 2 : 1;
}

static int32_t line_height(int scale)
{
    return scale * FONT_H + (scale == 1 ? 6 : 10);
}

static uint32_t cur_color(void)
{
    if (L.link >= 0) return COL_LINK;
    if (L.head) return COL_HEAD;
    if (L.small) return COL_SOFT;
    return COL_TEXT;
}

static int cur_flags(void)
{
    return (L.bold || L.head ? F_BOLD : 0) | (L.italic ? F_ITALIC : 0) |
           (L.under || L.link >= 0 ? F_UNDER : 0);
}

static struct wbox *new_box(int kind)
{
    if (nbox >= MAX_BOXES) {
        L.stop = 1;
        return 0;
    }
    struct wbox *b = &boxes[nbox++];
    b->kind = (uint8_t)kind;
    b->link = -1;
    b->input = -1;
    b->flags = 0;
    b->scale = 1;
    b->n = 0;
    b->t = 0;
    b->col = COL_TEXT;
    return b;
}

static void end_line(void)
{
    if (nbox > L.line_first) {
        if (L.center) {                 // shift the whole line to the middle
            int32_t used = L.x - L.left;
            int32_t shift = (L.right - L.left - used) / 2;
            if (shift > 0)
                for (int i = L.line_first; i < nbox; i++)
                    boxes[i].x += shift;
        }
        L.y += L.line_h;
    }
    L.x = L.left;
    L.line_h = 0;
    L.line_first = nbox;
    L.space = 0;
}

static void owe_margin(int32_t m)
{
    end_line();
    if (m > L.margin)
        L.margin = m;
}

// before content lands on a fresh line, pay the margin owed
static void pay_margin(void)
{
    if (L.x == L.left && nbox == L.line_first) {
        if (L.y > 0)
            L.y += L.margin;
        L.margin = 0;
    }
}

static void grow_line(int32_t h)
{
    if (h > L.line_h)
        L.line_h = h;
}

static void put_word(const char *w, int n)
{
    if (L.stop || n <= 0)
        return;
    int scale = cur_scale();
    int32_t cw = FONT_W * scale;
    pay_margin();
    for (;;) {
        int32_t need = (L.space && L.x > L.left ? cw : 0) + n * cw;
        if (L.x + need > L.right && L.x > L.left && !L.pre) {
            end_line();
            pay_margin();
            continue;
        }
        // a word wider than the whole line: cut it
        int fit = n;
        if (L.x + need > L.right) {
            fit = (int)((L.right - L.x) / cw) - (L.space ? 1 : 0);
            if (fit < 1) fit = 1;
            if (fit > n) fit = n;
        }
        int sp = L.space && L.x > L.left;
        struct wbox *last = nbox > L.line_first ? &boxes[nbox - 1] : 0;
        uint32_t col = cur_color();
        int fl = cur_flags();
        if (last && last->kind == BX_TEXT && last->col == col &&
            last->flags == fl && last->scale == scale &&
            last->link == L.link && last->x + last->w == L.x &&
            last->t + last->n == tlen && last->n + fit + 1 < 60000 &&
            tlen + (uint32_t)fit + 1 < TEXT_POOL) {
            if (sp) { tpool[tlen++] = ' '; last->n++; last->w += (uint16_t)cw; L.x += cw; }
            for (int i = 0; i < fit; i++) tpool[tlen++] = w[i];
            last->n += (uint16_t)fit;
            last->w += (uint16_t)(fit * cw);
            L.x += fit * cw;
        } else {
            if (sp)
                L.x += cw;
            if (tlen + (uint32_t)fit >= TEXT_POOL) { L.stop = 1; return; }
            struct wbox *b = new_box(BX_TEXT);
            if (!b) return;
            b->x = L.x;
            b->y = L.y;
            b->w = (uint16_t)(fit * cw);
            b->h = (uint16_t)(FONT_H * scale);
            b->col = col;
            b->flags = (uint8_t)fl;
            b->scale = (uint8_t)scale;
            b->link = (int16_t)L.link;
            b->t = tlen;
            b->n = (uint16_t)fit;
            for (int i = 0; i < fit; i++) tpool[tlen++] = w[i];
            L.x += fit * cw;
        }
        grow_line(line_height(scale));
        L.space = 0;
        if (fit == n)
            return;
        w += fit;
        n -= fit;
        end_line();
    }
}

// text between tags: words + collapsed spaces (or kept, in <pre>)
static void put_text(uint32_t a, uint32_t b)
{
    char word[256];
    int wn = 0;
    for (uint32_t i = a; i < b && !L.stop;) {
        char c = src[i];
        if (is_space(c) && !L.pre) {
            put_word(word, wn);
            wn = 0;
            L.space = 1;
            i++;
            continue;
        }
        if (L.pre && (c == '\n' || c == '\r')) {
            put_word(word, wn);
            wn = 0;
            if (c == '\r' && i + 1 < b && src[i + 1] == '\n')
                i++;
            i++;
            int had = nbox > L.line_first;
            end_line();
            if (!had)
                L.y += line_height(1);    // an empty line still takes room
            continue;
        }
        if (L.pre && c == '\t') {
            put_word(word, wn);
            wn = 0;
            int32_t col = (L.x - L.left) / FONT_W;
            L.x += (8 - col % 8) * FONT_W;
            i++;
            continue;
        }
        if (L.pre && c == ' ') {
            put_word(word, wn);
            wn = 0;
            L.x += FONT_W;
            i++;
            continue;
        }
        const char *t;
        char one[2];
        i += (uint32_t)decode_at(src, i, b, &t, one);
        for (int k = 0; t[k]; k++) {
            if (t[k] == ' ' && !L.pre) {
                put_word(word, wn);
                wn = 0;
                L.space = 1;
            } else if (wn < (int)sizeof word - 1)
                word[wn++] = t[k];
            else {
                put_word(word, wn);
                wn = 0;
                word[wn++] = t[k];
            }
        }
    }
    put_word(word, wn);
}

static void push_indent(int32_t by)
{
    if (L.nind < MAX_DEPTH)
        L.indents[L.nind++] = by;
    L.left += by;
    L.x = L.left;
}

static void pop_indent(void)
{
    if (L.nind <= 0)
        return;
    L.left -= L.indents[--L.nind];
    if (L.left < PAD) L.left = PAD;
    L.x = L.left;
}

static int add_link(const char *href)
{
    if (nlinks >= MAX_LINKS)
        return -1;
    char abs[WEB_URL_MAX];
    web_join(page_url, href, abs, sizeof abs);
    int n = slen(abs);
    if (hlen + (uint32_t)n + 1 >= HREF_POOL)
        return -1;
    link_off[nlinks] = hlen;
    for (int i = 0; i <= n; i++)
        hpool[hlen++] = abs[i];
    return nlinks++;
}

static void add_anchor(const char *name)
{
    if (!name[0] || nanchors >= MAX_ANCHORS)
        return;
    int n = slen(name);
    if (hlen + (uint32_t)n + 1 >= HREF_POOL)
        return;
    anchor_off[nanchors] = hlen;
    anchor_y[nanchors] = L.y;
    for (int i = 0; i <= n; i++)
        hpool[hlen++] = name[i];
    nanchors++;
}

static int new_input(int kind, uint32_t a, uint32_t b)
{
    if (ninputs >= MAX_INPUTS)
        return -1;
    int i = ninputs++;
    struct winput *in = &inputs[i];
    if (!inputs_seeded) {
        in->kind = (uint8_t)kind;
        in->form = (int8_t)L.form;
        attr(a, b, "name", in->name, sizeof in->name);
        attr(a, b, "value", in->value, sizeof in->value);
        if (kind == IN_SUBMIT && !in->value[0])
            cpy(in->value, "Submit", VALUE_MAX);
        in->vlen = slen(in->value);
        char tmp[8];
        in->checked = (uint8_t)attr(a, b, "checked", tmp, sizeof tmp);
    }
    in->box = -1;
    return i;
}

static void place_field(int idx, int32_t w, int32_t h, const char *label)
{
    if (idx < 0)
        return;
    pay_margin();
    if (L.space && L.x > L.left)
        L.x += FONT_W;
    if (L.x + w > L.right && L.x > L.left) {
        end_line();
        pay_margin();
    }
    if (w > L.right - L.left)
        w = L.right - L.left;
    struct wbox *bx = new_box(BX_FIELD);
    if (!bx)
        return;
    bx->x = L.x;
    bx->y = L.y;
    bx->w = (uint16_t)w;
    bx->h = (uint16_t)h;
    bx->input = (int16_t)idx;
    bx->link = -1;
    if (label) {                        // placeholder text, kept in the pool
        int n = slen(label);
        if (n > 60) n = 60;
        if (tlen + (uint32_t)n < TEXT_POOL) {
            bx->t = tlen;
            bx->n = (uint16_t)n;
            for (int i = 0; i < n; i++) tpool[tlen++] = label[i];
        }
    }
    inputs[idx].box = nbox - 1;
    L.x += w + 6;
    grow_line(h + 6);
    L.space = 0;
}

static void image(uint32_t a, uint32_t b)
{
    char alt[80], ws[8], hs[8];
    attr(a, b, "alt", alt, sizeof alt);
    attr(a, b, "width", ws, sizeof ws);
    attr(a, b, "height", hs, sizeof hs);
    int32_t w = 0, h = 0;
    for (int i = 0; ws[i] >= '0' && ws[i] <= '9'; i++) w = w * 10 + ws[i] - '0';
    for (int i = 0; hs[i] >= '0' && hs[i] <= '9'; i++) h = h * 10 + hs[i] - '0';
    if (w < 40 || h < 40) {             // icons: just the words, if any
        if (alt[0]) {
            L.space = 1;
            int k = 0;
            char t[84];
            t[k++] = '[';
            for (int i = 0; alt[i] && k < 80; i++) t[k++] = alt[i];
            t[k++] = ']';
            int saved = L.small;
            L.small = 1;
            put_word(t, k);
            L.small = saved;
            L.space = 1;
        }
        return;
    }
    if (w > L.right - L.left) {
        h = h * (L.right - L.left) / w;
        w = L.right - L.left;
    }
    if (h > 220) { w = w * 220 / h; h = 220; }
    if (w < 60) w = 60;
    pay_margin();
    if (L.x + w > L.right && L.x > L.left) {
        end_line();
        pay_margin();
    }
    struct wbox *bx = new_box(BX_IMG);
    if (!bx)
        return;
    bx->x = L.x;
    bx->y = L.y;
    bx->w = (uint16_t)w;
    bx->h = (uint16_t)h;
    bx->link = (int16_t)L.link;
    int n = slen(alt);
    if (n > (int)(w / FONT_W) - 2) n = (int)(w / FONT_W) - 2;
    if (n < 0) n = 0;
    if (tlen + (uint32_t)n < TEXT_POOL) {
        bx->t = tlen;
        bx->n = (uint16_t)n;
        for (int i = 0; i < n; i++) tpool[tlen++] = alt[i];
    }
    L.x += w + 6;
    grow_line(h + 6);
}

static int is_block(const char *t)
{
    static const char *const blocks[] = {
        "p", "div", "section", "article", "header", "footer", "main",
        "aside", "nav", "figure", "figcaption", "address", "dl", "dt",
        "dd", "caption", "form", "fieldset", "details", "summary", "center",
        "tr", "table", "body", "html", "legend", "menu", 0,
    };
    for (int i = 0; blocks[i]; i++)
        if (streq(t, blocks[i]))
            return 1;
    return 0;
}

static void tag(const char *t, int closing, uint32_t a, uint32_t b)
{
    char v[WEB_URL_MAX];
    if (!closing && attr(a, b, "id", v, 96))
        add_anchor(v);

    if (t[0] == 'h' && t[1] >= '1' && t[1] <= '6' && !t[2]) {
        int lvl = t[1] - '0';
        owe_margin(lvl <= 2 ? 18 : 12);
        L.head = closing ? 0 : lvl;
        if (closing && lvl == 1 && nbox) {   // a rule under the page title
            end_line();
            struct wbox *r = new_box(BX_RECT);
            if (r) {
                r->x = L.left; r->y = L.y + 4;
                r->w = (uint16_t)(L.right - L.left); r->h = 1;
                r->col = COL_RULE;
            }
            L.y += 6;
        }
        return;
    }
    if (streq(t, "br")) {
        if (nbox == L.line_first)
            L.y += line_height(cur_scale());
        end_line();
        return;
    }
    if (streq(t, "p")) { owe_margin(10); return; }
    if (streq(t, "center")) { owe_margin(4); L.center += closing ? -1 : 1; if (L.center < 0) L.center = 0; return; }
    if (streq(t, "b") || streq(t, "strong")) { L.bold += closing ? -1 : 1; if (L.bold < 0) L.bold = 0; return; }
    if (streq(t, "i") || streq(t, "em") || streq(t, "cite") || streq(t, "var")) { L.italic += closing ? -1 : 1; if (L.italic < 0) L.italic = 0; return; }
    if (streq(t, "u") || streq(t, "ins")) { L.under += closing ? -1 : 1; if (L.under < 0) L.under = 0; return; }
    if (streq(t, "small") || streq(t, "sup") || streq(t, "sub")) { L.small += closing ? -1 : 1; if (L.small < 0) L.small = 0; return; }
    if (streq(t, "a")) {
        if (closing) { L.link = -1; return; }
        char nm[96];
        if (attr(a, b, "name", nm, sizeof nm))
            add_anchor(nm);
        if (attr(a, b, "href", v, sizeof v) && v[0])
            L.link = add_link(v);
        return;
    }
    if (streq(t, "ul") || streq(t, "ol") || streq(t, "menu")) {
        owe_margin(L.nlist ? 2 : 8);
        if (!closing) {
            if (L.nlist < MAX_DEPTH) {
                L.lists[L.nlist] = t[0] == 'o' ? 'o' : 'u';
                L.counters[L.nlist] = 0;
                L.nlist++;
            }
            push_indent(LIST_INDENT);
        } else {
            if (L.nlist) L.nlist--;
            pop_indent();
        }
        return;
    }
    if (streq(t, "li")) {
        owe_margin(3);
        if (closing || L.stop)
            return;
        pay_margin();
        int depth = L.nlist ? L.nlist - 1 : 0;
        if (L.nlist && L.lists[depth] == 'o') {
            char num[8];
            int k = 0, nn = ++L.counters[depth];
            char d[6];
            int dn = 0;
            do { d[dn++] = (char)('0' + nn % 10); nn /= 10; } while (nn && dn < 5);
            while (dn) num[k++] = d[--dn];
            num[k++] = '.';
            int32_t save = L.x;
            L.x = L.left - (k + 1) * FONT_W;
            put_word(num, k);
            L.x = save > L.x ? save : L.x;
        } else {
            struct wbox *bl = new_box(BX_BULLET);
            if (bl) {
                bl->x = L.left - 14;
                bl->y = L.y + 7;
                bl->w = bl->h = 5;
                bl->col = depth ? COL_SOFT : COL_TEXT;
            }
            grow_line(line_height(1));
        }
        return;
    }
    if (streq(t, "blockquote") || streq(t, "dd")) {
        owe_margin(8);
        if (!closing) push_indent(QUOTE_INDENT); else pop_indent();
        return;
    }
    if (streq(t, "pre")) {
        owe_margin(10);
        if (!closing) {
            L.pre++;
            pay_margin();
            struct wbox *r = new_box(BX_RECT);
            if (r) {
                r->x = L.left - 8;
                r->y = L.y - 4;
                r->w = (uint16_t)(L.right - L.left + 16);
                r->h = 8;
                r->col = COL_PRE_BG;
                L.pre_box = nbox - 1;
                L.pre_y = L.y - 4;
            }
        } else if (L.pre) {
            L.pre--;
            if (L.pre_box >= 0 && L.pre_box < nbox) {
                int32_t h = L.y - L.pre_y + 4;
                boxes[L.pre_box].h = (uint16_t)(h > 8 ? h : 8);
            }
            L.pre_box = -1;
            L.y += 4;
        }
        return;
    }
    if (streq(t, "code") || streq(t, "kbd") || streq(t, "tt") || streq(t, "samp"))
        return;                         // monospace already
    if (streq(t, "hr")) {
        owe_margin(10);
        pay_margin();
        struct wbox *r = new_box(BX_RECT);
        if (r) {
            r->x = L.left; r->y = L.y + 4;
            r->w = (uint16_t)(L.right - L.left); r->h = 1;
            r->col = COL_RULE;
        }
        L.y += 9;
        L.margin = 10;
        return;
    }
    if (streq(t, "td") || streq(t, "th")) {
        if (!closing) {
            if (L.x > L.left)
                L.x += CELL_GAP;        // the gap between cells
            L.space = 0;
            if (t[1] == 'h') L.bold++;
        } else if (t[1] == 'h' && L.bold > 0)
            L.bold--;
        return;
    }
    if (streq(t, "dt")) { owe_margin(6); L.bold += closing ? -1 : 1; if (L.bold < 0) L.bold = 0; return; }
    if (streq(t, "img")) { image(a, b); return; }
    if (streq(t, "form")) {
        owe_margin(8);
        if (closing) { L.form = -1; return; }
        if (nforms < MAX_FORMS) {
            struct wform *f = &forms[nforms];
            char act[WEB_URL_MAX], m[8];
            attr(a, b, "action", act, sizeof act);
            web_join(page_url, act, f->action, WEB_URL_MAX);
            attr(a, b, "method", m, sizeof m);
            f->post = lower(m[0]) == 'p';
            L.form = nforms++;
        }
        return;
    }
    if (streq(t, "input") && !closing) {
        char ty[16], ph[64];
        attr(a, b, "type", ty, sizeof ty);
        for (int i = 0; ty[i]; i++) ty[i] = lower(ty[i]);
        attr(a, b, "placeholder", ph, sizeof ph);
        if (streq(ty, "hidden")) { new_input(IN_HIDDEN, a, b); return; }
        if (streq(ty, "submit") || streq(ty, "button") || streq(ty, "image") ||
            streq(ty, "reset")) {
            int i = new_input(IN_SUBMIT, a, b);
            if (i >= 0)
                place_field(i, inputs[i].vlen * FONT_W + 28, FIELD_H, 0);
            return;
        }
        if (streq(ty, "checkbox") || streq(ty, "radio")) {
            int i = new_input(IN_CHECK, a, b);
            if (i >= 0 && !inputs[i].value[0]) cpy(inputs[i].value, "on", VALUE_MAX);
            place_field(i, 16, 16, 0);
            return;
        }
        int i = new_input(streq(ty, "password") ? IN_PASSWORD : IN_TEXT, a, b);
        place_field(i, 280, FIELD_H, ph);
        return;
    }
    if (streq(t, "button")) {
        if (!closing) {
            int i = new_input(IN_SUBMIT, a, b);
            if (i >= 0) {
                // its label is the text inside: read ahead to </button>
                uint32_t j = b + 1, k = 0;
                char lab[VALUE_MAX];
                while (j < srclen && !(src[j] == '<' && src[j + 1] == '/' &&
                                       lower(src[j + 2]) == 'b'))
                    j++;
                for (uint32_t q = b + 1; q < j && k < VALUE_MAX - 1; q++) {
                    if (src[q] == '<') { while (q < j && src[q] != '>') q++; continue; }
                    if (!is_space(src[q]) || (k && lab[k - 1] != ' '))
                        lab[k++] = is_space(src[q]) ? ' ' : src[q];
                }
                while (k && lab[k - 1] == ' ') k--;
                lab[k] = 0;
                if (!inputs_seeded && k) {
                    if (!inputs[i].value[0]) {
                        cpy(inputs[i].value, lab, VALUE_MAX);
                        inputs[i].vlen = slen(inputs[i].value);
                    }
                }
                place_field(i, slen(k ? lab : inputs[i].value) * FONT_W + 28,
                            FIELD_H, k ? lab : 0);
            }
            L.select_in = -2;           // swallow the label text
        } else
            L.select_in = -1;
        return;
    }
    if (streq(t, "select")) {
        if (!closing) {
            int i = new_input(IN_SELECT, a, b);
            L.select_in = i;
            if (i >= 0 && !inputs_seeded) { inputs[i].value[0] = 0; inputs[i].vlen = 0; }
        } else {
            int i = L.select_in;
            if (i >= 0)
                place_field(i, 200, FIELD_H, 0);
            L.select_in = -1;
        }
        return;
    }
    if (streq(t, "option") && !closing) {
        int i = L.select_in;
        char sel[8], val[VALUE_MAX];
        if (i >= 0 && !inputs_seeded &&
            (!inputs[i].vlen || attr(a, b, "selected", sel, sizeof sel))) {
            if (!attr(a, b, "value", val, sizeof val)) {
                uint32_t j = b + 1, k = 0;   // no value: its text
                while (j < srclen && src[j] != '<' && k < VALUE_MAX - 1)
                    val[k++] = src[j++];
                val[k] = 0;
            }
            cpy(inputs[i].value, val, VALUE_MAX);
            inputs[i].vlen = slen(inputs[i].value);
        }
        return;
    }
    if (is_block(t)) {
        if (streq(t, "tr")) { owe_margin(4); return; }
        if (streq(t, "table")) { owe_margin(10); return; }
        owe_margin(streq(t, "div") || streq(t, "dd") ? 2 : 6);
        return;
    }
}

// <textarea>...</textarea>: a big field holding the text inside
static uint32_t textarea(uint32_t a, uint32_t b)
{
    int i = new_input(IN_TEXTAREA, a, b);
    uint32_t j = b + 1;
    uint32_t start = j;
    while (j + 10 < srclen && !(src[j] == '<' && src[j + 1] == '/' &&
                                lower(src[j + 2]) == 't' && lower(src[j + 3]) == 'e'))
        j++;
    if (i >= 0 && !inputs_seeded) {
        int k = 0;
        for (uint32_t q = start; q < j && k < VALUE_MAX - 1; q++)
            inputs[i].value[k++] = src[q] == '\n' ? ' ' : src[q];
        inputs[i].value[k] = 0;
        inputs[i].vlen = k;
    }
    owe_margin(4);
    char ph[64];
    attr(a, b, "placeholder", ph, sizeof ph);
    place_field(i, L.right - L.left, 72, ph);
    owe_margin(4);
    while (j < srclen && src[j] != '>')
        j++;
    return j + 1;
}

static uint32_t skip_raw(uint32_t i, const char *name)
{
    int nl = slen(name);
    while (i + (uint32_t)nl + 2 < srclen) {
        if (src[i] == '<' && src[i + 1] == '/') {
            int ok = 1;
            for (int k = 0; k < nl && ok; k++)
                if (lower(src[i + 2 + (uint32_t)k]) != name[k])
                    ok = 0;
            if (ok) {
                while (i < srclen && src[i] != '>')
                    i++;
                return i + 1;
            }
        }
        i++;
    }
    return srclen;
}

void web_layout(uint32_t width)
{
    if (!src || (width == laid_w && nbox))
        return;
    laid_w = width;
    nbox = 0;
    tlen = 0;
    hlen = 0;
    nlinks = 0;
    nanchors = 0;
    nforms = 0;
    ninputs = 0;
    for (uint32_t i = 0; i < sizeof L; i++)
        ((uint8_t *)&L)[i] = 0;
    L.left = PAD;
    L.x = PAD;
    L.right = (int32_t)width - PAD;
    if (L.right < L.left + 80)
        L.right = L.left + 80;
    L.y = 12;
    L.link = -1;
    L.form = -1;
    L.pre_box = -1;
    L.select_in = -1;

    uint32_t i = 0;
    while (i < srclen && !L.stop) {
        if (src[i] != '<') {
            uint32_t j = i;
            while (j < srclen && src[j] != '<')
                j++;
            if (L.select_in == -1)
                put_text(i, j);
            i = j;
            continue;
        }
        if (i + 3 < srclen && src[i + 1] == '!' && src[i + 2] == '-' &&
            src[i + 3] == '-') {                     // <!-- comment -->
            uint32_t j = i + 4;
            while (j + 2 < srclen && !(src[j] == '-' && src[j + 1] == '-' &&
                                       src[j + 2] == '>'))
                j++;
            i = j + 3;
            continue;
        }
        uint32_t j = i + 1;
        int closing = j < srclen && src[j] == '/';
        if (closing) j++;
        char name[16];
        int nn = 0;
        while (j < srclen && nn < 15 && ((src[j] >= 'a' && src[j] <= 'z') ||
               (src[j] >= 'A' && src[j] <= 'Z') || (src[j] >= '0' && src[j] <= '9')))
            name[nn++] = lower(src[j++]);
        name[nn] = 0;
        if (!nn) {                                   // "<" in text, or <!doctype
            if (src[i + 1] == '!' || src[i + 1] == '?') {
                while (j < srclen && src[j] != '>') j++;
                i = j + 1;
            } else {
                put_text(i, i + 1);
                i++;
            }
            continue;
        }
        uint32_t a = j, q = 0;
        while (j < srclen && (src[j] != '>' || q)) {  // quotes may hold '>'
            if (src[j] == '"' || src[j] == '\'') {
                if (!q) q = (uint32_t)src[j];
                else if ((uint32_t)src[j] == q) q = 0;
            }
            j++;
        }
        uint32_t b = j;
        i = j + 1;
        if (!closing && (streq(name, "script") || streq(name, "style") ||
                         streq(name, "head") || streq(name, "svg") ||
                         streq(name, "noscript") || streq(name, "template"))) {
            if (streq(name, "head"))
                continue;               // keep reading: title lives in head
            i = skip_raw(i, name);
            continue;
        }
        if (streq(name, "title")) {
            if (!closing) i = skip_raw(i, "title");
            continue;
        }
        if (!closing && streq(name, "textarea")) {
            i = textarea(a, b);
            continue;
        }
        tag(name, closing, a, b);
    }
    end_line();
    doc_h = L.y + 24;
    inputs_seeded = 1;
}

// --- loading ----------------------------------------------------------------------

static void find_title(void)
{
    page_title[0] = 0;
    for (uint32_t i = 0; i + 7 < srclen; i++) {
        if (src[i] != '<' || lower(src[i + 1]) != 't' || lower(src[i + 2]) != 'i' ||
            lower(src[i + 3]) != 't' || lower(src[i + 4]) != 'l' ||
            lower(src[i + 5]) != 'e')
            continue;
        uint32_t j = i + 6;
        while (j < srclen && src[j] != '>')
            j++;
        j++;
        int k = 0, sp = 0;
        while (j < srclen && src[j] != '<' && k < (int)sizeof page_title - 2) {
            const char *t;
            char one[2];
            j += (uint32_t)decode_at(src, j, srclen, &t, one);
            for (int m = 0; t[m] && k < (int)sizeof page_title - 2; m++) {
                if (is_space(t[m])) { sp = k > 0; continue; }
                if (sp) { page_title[k++] = ' '; sp = 0; }
                page_title[k++] = t[m];
            }
        }
        page_title[k] = 0;
        return;
    }
}

void web_unload(void)
{
    if (src) kfree(src);
    if (boxes) kfree(boxes);
    if (tpool) kfree(tpool);
    if (hpool) kfree(hpool);
    src = 0;
    boxes = 0;
    tpool = 0;
    hpool = 0;
    srclen = 0;
    nbox = 0;
    laid_w = 0;
    doc_h = 0;
    ninputs = 0;
    focus_in = -1;
}

int web_load(const char *html, uint32_t len, const char *url)
{
    web_unload();
    cpy(page_url, url ? url : "", WEB_URL_MAX);
    // the server tells us where the page really ended up: <!--vxos-url:...-->
    const char *tag_s = "<!--vxos-url:";
    int tl = slen(tag_s);
    if (len > (uint32_t)tl) {
        int ok = 1;
        for (int i = 0; i < tl && ok; i++)
            if (html[i] != tag_s[i]) ok = 0;
        if (ok) {
            uint32_t j = (uint32_t)tl;
            int k = 0;
            while (j < len && html[j] != '-' && k < WEB_URL_MAX - 1)
                page_url[k++] = html[j++];
            page_url[k] = 0;
        }
    }
    src = kmalloc(len + 1);
    boxes = kmalloc(MAX_BOXES * sizeof *boxes);
    tpool = kmalloc(TEXT_POOL);
    hpool = kmalloc(HREF_POOL);
    if (!src || !boxes || !tpool || !hpool) {
        web_unload();
        return -1;
    }
    for (uint32_t i = 0; i < len; i++)
        src[i] = html[i];
    src[len] = 0;
    srclen = len;
    inputs_seeded = 0;
    focus_in = -1;
    find_title();
    return 0;
}

int web_loaded(void) { return src != 0; }
int32_t web_height(void) { return doc_h; }
const char *web_title(void) { return page_title; }
const char *web_url(void) { return page_url; }

int32_t web_anchor_y(const char *name)
{
    for (int i = 0; i < nanchors; i++)
        if (streq(hpool + anchor_off[i], name))
            return anchor_y[i];
    return -1;
}

// --- painting -----------------------------------------------------------------------

static void draw_run(int32_t x, int32_t y, const char *t, int n, uint32_t col,
                     int scale, int flags)
{
    char buf[128];
    while (n > 0) {
        int k = n > 127 ? 127 : n;
        for (int i = 0; i < k; i++) buf[i] = t[i];
        buf[k] = 0;
        if (x >= 0 && y >= 0) {
            if (scale == 1 && !(flags & F_ITALIC)) {
                gfx_text_fg((uint32_t)x, (uint32_t)y, buf, col);
                if (flags & F_BOLD)
                    gfx_text_fg((uint32_t)x + 1, (uint32_t)y, buf, col);
            } else {
                int sh = flags & F_ITALIC ? 2 * scale : 0;
                gfx_text_scaled((uint32_t)x, (uint32_t)y, buf, col, scale, sh);
                if (flags & F_BOLD)
                    gfx_text_scaled((uint32_t)x + 1, (uint32_t)y, buf, col, scale, sh);
            }
        }
        x += k * FONT_W * scale;
        t += k;
        n -= k;
    }
}

static void draw_field(const struct wbox *bx, int32_t x, int32_t y)
{
    const struct winput *in = &inputs[bx->input];
    int focused = bx->input == focus_in;
    uint32_t w = bx->w, h = bx->h;
    if (in->kind == IN_SUBMIT) {
        gfx_fill_rect_r((uint32_t)x, (uint32_t)y, w, h, 8, COL_BTN);
        gfx_rect_r((uint32_t)x, (uint32_t)y, w, h, 8, COL_BTN_EDGE);
        const char *lab = bx->n ? tpool + bx->t : in->value;
        int n = bx->n ? bx->n : in->vlen;
        draw_run(x + 14, y + ((int32_t)h - FONT_H) / 2, lab, n, COL_TEXT, 1, 0);
        return;
    }
    if (in->kind == IN_CHECK) {
        gfx_fill_rect_r((uint32_t)x, (uint32_t)y, w, h, 3, COL_FIELD);
        gfx_rect_r((uint32_t)x, (uint32_t)y, w, h, 3, COL_FIELD_ED);
        if (in->checked)
            gfx_fill_rect_r((uint32_t)x + 4, (uint32_t)y + 4, w - 8, h - 8, 2,
                            COL_FOCUS);
        return;
    }
    gfx_fill_rect_r((uint32_t)x, (uint32_t)y, w, h, 6, COL_FIELD);
    gfx_rect_r((uint32_t)x, (uint32_t)y, w, h, 6, focused ? COL_FOCUS : COL_FIELD_ED);
    if (focused)
        gfx_rect_r((uint32_t)x - 1, (uint32_t)y - 1, w + 2, h + 2, 7, COL_FOCUS);
    int maxc = (int)(w - 20) / FONT_W;
    int32_t ty = y + (in->kind == IN_TEXTAREA ? 8 : ((int32_t)h - FONT_H) / 2);
    if (in->vlen) {
        char shown[VALUE_MAX];
        int start = in->vlen > maxc ? in->vlen - maxc : 0, k = 0;
        for (int i = start; i < in->vlen; i++)
            shown[k++] = in->kind == IN_PASSWORD ? '*' : in->value[i];
        draw_run(x + 10, ty, shown, k, COL_TEXT, 1, 0);
        if (focused)
            gfx_fill_rect((uint32_t)(x + 10 + k * FONT_W), (uint32_t)ty, 1,
                          FONT_H, COL_TEXT);
    } else {
        if (bx->n && in->kind != IN_SELECT)
            draw_run(x + 10, ty, tpool + bx->t, bx->n < maxc ? bx->n : maxc,
                     COL_IMG_INK, 1, 0);
        if (focused)
            gfx_fill_rect((uint32_t)x + 10, (uint32_t)ty, 1, FONT_H, COL_TEXT);
    }
    if (in->kind == IN_SELECT) {          // a little down arrow
        for (int i = 0; i < 4; i++)
            gfx_fill_rect((uint32_t)(x + (int32_t)w - 18 + i), (uint32_t)(y + 12 + i),
                          (uint32_t)(8 - 2 * i), 1, COL_SOFT);
    }
}

void web_paint(uint32_t x, uint32_t y, uint32_t w, uint32_t h, int32_t scroll)
{
    gfx_fill_rect(x, y, w, h, 0xFFFFFF);
    if (!src)
        return;
    gfx_clip_push((int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h);
    int32_t top = scroll, bottom = scroll + (int32_t)h;
    for (int i = 0; i < nbox; i++) {
        const struct wbox *bx = &boxes[i];
        if (bx->y + bx->h < top || bx->y > bottom)
            continue;
        int32_t sx = (int32_t)x + bx->x, sy = (int32_t)y + bx->y - scroll;
        switch (bx->kind) {
        case BX_TEXT:
            draw_run(sx, sy, tpool + bx->t, bx->n, bx->col, bx->scale, bx->flags);
            if (bx->flags & F_UNDER)
                gfx_fill_rect((uint32_t)sx, (uint32_t)(sy + FONT_H * bx->scale - 1),
                              bx->w, 1, bx->col);
            break;
        case BX_RECT:
            gfx_fill_rect((uint32_t)sx, (uint32_t)(sy > 0 ? sy : 0), bx->w,
                          sy > 0 ? bx->h : (uint32_t)(bx->h + sy > 0 ? bx->h + sy : 0),
                          bx->col);
            break;
        case BX_BULLET:
            gfx_fill_circle((uint32_t)sx + 2, (uint32_t)sy + 2, 3, bx->col);
            break;
        case BX_IMG:
            gfx_fill_rect_r((uint32_t)sx, (uint32_t)(sy > 0 ? sy : 0), bx->w,
                            bx->h, 6, COL_IMG_BG);
            gfx_fill_circle((uint32_t)(sx + bx->w / 2), (uint32_t)(sy + bx->h / 2 - 10),
                            8, COL_QUOTE);
            if (bx->n)
                draw_run(sx + ((int32_t)bx->w - bx->n * FONT_W) / 2,
                         sy + bx->h / 2 + 4, tpool + bx->t, bx->n, COL_IMG_INK, 1, 0);
            break;
        case BX_FIELD:
            if (bx->input >= 0)
                draw_field(bx, sx, sy);
            break;
        }
    }
    gfx_clip_pop();
}

// --- hits + forms --------------------------------------------------------------------

struct web_hit web_hit_test(int32_t px, int32_t py)
{
    struct web_hit h = { WEB_NONE, -1, 0 };
    for (int i = nbox - 1; i >= 0; i--) {
        const struct wbox *bx = &boxes[i];
        int pad = bx->kind == BX_TEXT ? 3 : 0;
        if (px < bx->x - pad || px >= bx->x + bx->w + pad ||
            py < bx->y - pad || py >= bx->y + bx->h + pad)
            continue;
        if (bx->kind == BX_FIELD && bx->input >= 0) {
            h.kind = inputs[bx->input].kind == IN_SUBMIT ? WEB_BUTTON : WEB_INPUT;
            h.idx = bx->input;
            return h;
        }
        if (bx->link >= 0) {
            h.kind = WEB_LINK;
            h.href = hpool + link_off[bx->link];
            return h;
        }
    }
    return h;
}

int web_focused_input(void) { return focus_in; }

void web_focus_input(int idx)
{
    if (idx >= 0 && idx < ninputs && inputs[idx].kind == IN_CHECK) {
        inputs[idx].checked ^= 1;
        focus_in = -1;
        return;
    }
    if (idx >= 0 && idx < ninputs && inputs[idx].kind == IN_SELECT)
        idx = -1;                       // shown, not changeable (yet)
    focus_in = idx < ninputs ? idx : -1;
}

int web_input_key(char c)
{
    if (focus_in < 0)
        return 0;
    struct winput *in = &inputs[focus_in];
    if (c == '\b') {
        if (!in->vlen)
            return 0;
        in->value[--in->vlen] = 0;
        return 1;
    }
    if (c >= 32 && c < 127 && in->vlen < VALUE_MAX - 1) {
        in->value[in->vlen++] = c;
        in->value[in->vlen] = 0;
        return 1;
    }
    return 0;
}

int web_input_y(int idx)
{
    if (idx < 0 || idx >= ninputs || inputs[idx].box < 0)
        return -1;
    return boxes[inputs[idx].box].y;
}

int web_next_input(int from)
{
    for (int k = 1; k <= ninputs; k++) {
        int i = (from + k + ninputs) % ninputs;
        if (i < 0)
            continue;
        if (inputs[i].box >= 0 && (inputs[i].kind == IN_TEXT ||
                                   inputs[i].kind == IN_PASSWORD ||
                                   inputs[i].kind == IN_TEXTAREA))
            return i;
    }
    return -1;
}

int web_submit(int idx, int is_button, char *url, int url_max, char *body,
               int body_max, int *post)
{
    if (idx < 0 || idx >= ninputs)
        return 0;
    int f = inputs[idx].form;
    const char *action = f >= 0 ? forms[f].action : page_url;
    *post = f >= 0 ? forms[f].post : 0;
    int k = 0;
    body[0] = 0;
    for (int i = 0; i < ninputs; i++) {
        const struct winput *in = &inputs[i];
        if (in->form != f || !in->name[0])
            continue;
        if (in->kind == IN_SUBMIT && !(is_button && i == idx))
            continue;
        if (in->kind == IN_CHECK && !in->checked)
            continue;
        char enc[VALUE_MAX * 3];
        if (k && k < body_max - 1) body[k++] = '&';
        web_urlencode(in->name, enc, sizeof enc);
        for (int j = 0; enc[j] && k < body_max - 1; j++) body[k++] = enc[j];
        if (k < body_max - 1) body[k++] = '=';
        web_urlencode(in->value, enc, sizeof enc);
        for (int j = 0; enc[j] && k < body_max - 1; j++) body[k++] = enc[j];
    }
    body[k] = 0;
    if (*post) {
        cpy(url, action, url_max);
        return 1;
    }
    // GET: the action, without its old query, then ?fields
    int n = 0;
    for (; action[n] && action[n] != '?' && action[n] != '#' && n < url_max - 2; n++)
        url[n] = action[n];
    url[n++] = '?';
    for (int j = 0; body[j] && n < url_max - 1; j++)
        url[n++] = body[j];
    url[n] = 0;
    return 1;
}
