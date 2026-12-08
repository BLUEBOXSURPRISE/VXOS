#ifndef VXOS_EXINT_H
#define VXOS_EXINT_H

#include <stdint.h>
#include "term.h"
#include "path.h"

// File Explorer internals, shared by explorer.c (state, actions, input)
// and exview.c (layout, painting, hit testing). Nothing else includes it.

#define EX_WINDOWS   4
#define EX_MAX_ITEMS 256
#define EX_HIST      12
#define EX_THUMBS    24
#define EX_THUMB     48                 // thumbnail edge in pixels
#define EX_QUERY     32
#define EX_EDIT      60
#define EX_CRUMBS    8
#define EX_CMDS      8
#define EX_PLACES    6

// layout (body-relative pixels)
#define EX_TOP_H     46                 // back/forward/up, address, search
#define EX_CMD_H     40                 // command buttons
#define EX_SIDE_W    188                // places sidebar
#define EX_STATUS_H  28
#define EX_CELL_W    110                // icon view cell
#define EX_CELL_H    104
#define EX_ROW_H     28                 // details view row
#define EX_HEAD_H    30                 // details column headers
#define EX_SEARCH_W  220
#define EX_SCROLL_W  10

enum ex_view { EX_ICONS, EX_DETAILS };
enum ex_sort { SORT_NAME, SORT_DATE, SORT_TYPE, SORT_SIZE };
enum ex_mode { MODE_NONE, MODE_RENAME, MODE_PROPS, MODE_CONFIRM };

enum ex_cmd {
    CMD_NEWFOLDER, CMD_NEWFILE, CMD_CUT, CMD_COPY, CMD_PASTE, CMD_RENAME,
    CMD_DELETE, CMD_RESTORE, CMD_PURGE, CMD_EMPTY, CMD_VIEW, CMD_NONE,
};

enum ex_hit_kind {
    HIT_NONE, HIT_BACK, HIT_FWD, HIT_UP, HIT_CRUMB, HIT_SEARCH, HIT_CMD,
    HIT_PLACE, HIT_HEAD, HIT_ITEM, HIT_EMPTY, HIT_SCROLL, HIT_OK, HIT_YES,
    HIT_NO, HIT_PANEL,
};

struct ex_hit {
    enum ex_hit_kind kind;
    int idx;                            // item / crumb / command / place / col
};

struct ex_item {
    char path[PATH_MAX];
    uint32_t size, mtime;
    uint8_t is_dir, sel;
    int8_t thumb;                       // index into thumbs, -1 = none
};

struct explorer {
    uint8_t used;
    struct console *con;
    char dir[PATH_MAX];
    char back[EX_HIST][PATH_MAX];
    int nback;
    char fwd[EX_HIST][PATH_MAX];
    int nfwd;

    struct ex_item items[EX_MAX_ITEMS];
    int n;
    int cursor, anchor;
    int32_t scroll;                     // content scrolled up by this many px
    uint32_t gen;                       // ramfs generation the list is from
    int dirty;                          // re-list before the next paint
    enum ex_view view;
    enum ex_sort sort;
    int sort_desc;

    char query[EX_QUERY];
    int qn;
    int search_on;                      // typing goes to the search box

    enum ex_mode mode;
    char edit[EX_EDIT];
    int edit_n;
    int edit_cur;                       // caret position in edit
    int edit_all;                       // name highlighted: typing replaces it
    int edit_item;
    int confirm_what;                   // the command a confirm box confirms

    char status[96];

    // pointer
    uint8_t left;
    int press_x, press_y;
    struct ex_hit press;
    int dragging;                       // moving files with the mouse
    int boxing;                         // rubber-band select
    int32_t box_x0, box_y0, box_x1, box_y1;   // content coords (with scroll)
    int drop_kind, drop_idx;            // highlighted drop target
    uint64_t click_ms;
    int click_item;

    uint32_t *thumbs[EX_THUMBS];
    uint16_t thumb_w[EX_THUMBS], thumb_h[EX_THUMBS];
    int nthumbs;

    // filled by the painter, used by hit tests
    uint32_t bx, by, bw, bh;
    int ncrumbs;
    char crumb_path[EX_CRUMBS][PATH_MAX];
    uint32_t crumb_x0[EX_CRUMBS], crumb_x1[EX_CRUMBS];
    int ncmds;
    enum ex_cmd cmds[EX_CMDS];
    uint32_t cmd_x0[EX_CMDS], cmd_x1[EX_CMDS];
    int nplaces;
};

// places in the sidebar
struct ex_place {
    const char *label;
    const char *path;
};
int ex_places(const struct ex_place **out);    // the ones that exist

// exview.c
void ex_paint(struct explorer *e, uint32_t x, uint32_t y, uint32_t w,
              uint32_t h);
struct ex_hit ex_hit_test(struct explorer *e, int mx, int my);
void ex_content(const struct explorer *e, uint32_t *x, uint32_t *y,
                uint32_t *w, uint32_t *h);
int  ex_cols(const struct explorer *e);
void ex_item_rect(const struct explorer *e, int i, int32_t *x, int32_t *y,
                  int32_t *w, int32_t *h);    // content coords, with scroll
int32_t ex_content_height(const struct explorer *e);
const char *ex_cmd_label(enum ex_cmd c);
int  ex_cmd_enabled(const struct explorer *e, enum ex_cmd c);
void ex_fmt_size(uint32_t n, char *out);

// explorer.c
int  ex_nsel(const struct explorer *e);
int  ex_in_trash(const struct explorer *e);
const char *ex_base(const char *path);
int  ex_edit_stem(const struct explorer *e);

#endif
