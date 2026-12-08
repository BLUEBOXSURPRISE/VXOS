#ifndef VXOS_WEB_H
#define VXOS_WEB_H

#include <stdint.h>

// VXOS's web renderer (2.2): HTML in, a laid-out page out. web_load
// keeps a copy of the page; web_layout flows it into a width (headings,
// bold / italic, links, lists, tables, preformatted text, rules, forms);
// web_paint draws the slice that is on screen. Coordinates inside the
// page start at 0,0 at its top-left; the caller owns scrolling.

#define WEB_URL_MAX   512

enum web_hit_kind { WEB_NONE, WEB_LINK, WEB_INPUT, WEB_BUTTON };

struct web_hit {
    enum web_hit_kind kind;
    int idx;                          // input / button index
    const char *href;                 // WEB_LINK: absolute where possible
};

int  web_load(const char *html, uint32_t len, const char *url); // 0 = ok
void web_unload(void);
int  web_loaded(void);
void web_layout(uint32_t width);         // no-op when width is unchanged
int32_t web_height(void);
void web_paint(uint32_t x, uint32_t y, uint32_t w, uint32_t h, int32_t scroll);
struct web_hit web_hit_test(int32_t px, int32_t py);   // page coordinates
const char *web_title(void);
const char *web_url(void);               // where the page really is
int32_t web_anchor_y(const char *name);  // "#section" -> y, -1 = none

// forms
int  web_focused_input(void);            // -1 = none
void web_focus_input(int idx);           // -1 to drop focus
int  web_input_key(char c);              // 1 = the field changed
int  web_input_y(int idx);               // where a field sits (to scroll to)
int  web_next_input(int from);           // Tab order, -1 = none
// build what pressing a button (or Enter in a field) sends: *post = 1 when
// the form posts (then body holds "a=b&c=d"); url gets the absolute action
int  web_submit(int input_or_button, int is_button, char *url, int url_max,
                char *body, int body_max, int *post);

// URL helpers
void web_join(const char *base, const char *href, char *out, int max);
void web_urlencode(const char *in, char *out, int max);

#endif
