#include "si.h"
#include "app.h"

#include <ctype.h>
#include <limits.h>

/* ------------------------------------------------------------------ */
/* ANSI helpers                                                        */
/* ------------------------------------------------------------------ */

static int g_colors = 256;

static int ansi16_from_256(int idx, bool bg)
{
    int base = bg ? 40 : 30;
    int bright = bg ? 100 : 90;
    int r;
    int g;
    int b;
    int c;

    if (idx < 0)
    idx = 0;
    if (idx < 16) {
        int bright_bit = idx & 8;
        return (bright_bit ? bright : base) + (idx & 7);
    }
    if (idx >= 232) {
        int level = (idx - 232) * 10 / 24;
        if (level >= 7)
        return bright + 7;
        if (level >= 4)
        return base + 7;
        return base;
    }
    idx -= 16;
    r = idx / 36;
    g = (idx / 6) % 6;
    b = idx % 6;
    c = 0;
    if (r >= 2)
    c |= 1;
    if (g >= 2)
    c |= 2;
    if (b >= 2)
    c |= 4;
    if (c == 0)
    return base;
    return ((r >= 4 || g >= 4 || b >= 4) ? bright : base) + c;
}

static void sgr_fg(Str *s, int color)
{
    if (g_colors >= 256)
    str_printf(s, "\x1b[38;5;%dm", color);
    else
    str_printf(s, "\x1b[%dm", ansi16_from_256(color, false));
}

static void sgr_bg(Str *s, int color)
{
    if (g_colors >= 256)
    str_printf(s, "\x1b[48;5;%dm", color);
    else
    str_printf(s, "\x1b[%dm", ansi16_from_256(color, true));
}

static void sgr_reset(Str *s)
{
    str_puts(s, "\x1b[0m");
}

static void sgr_find_highlight_bg(Str *s)
{
    if (g_colors >= 256)
        sgr_bg(s, 178);
    else
        sgr_bg(s, 3);
}

static void sgr_find_highlight_fg(Str *s)
{
    if (g_colors >= 256)
    sgr_fg(s, 16);
    else
    sgr_fg(s, 0);
}

static int find_highlight_bg_color(void)
{
    return g_colors >= 256 ? 178 : 3;
}

static int find_highlight_fg_color(void)
{
    return g_colors >= 256 ? 16 : 0;
}

static void sgr_bold(Str *s)
{
    str_puts(s, "\x1b[1m");
}

static void sgr_move(Str *s, int row, int col)
{
    str_printf(s, "\x1b[%d;%dH", row + 1, col + 1);
}

static void draw_spaces(Str *out, int n);
static void dialog_text_row(App *a, Str *out, int x, int y, int w,
const char *text, int fg);

/* Draw up to maxw cells from s, optionally padding to maxw. */
static int draw_text(Str *out, const char *s, size_t len, int maxw, bool pad)
{
    int w = 0;
    size_t i = 0;

    if (maxw <= 0)
    return 0;
    while (i < len && w < maxw) {
        uint32_t cp;
        int n = utf8_decode(s + i, len - i, &cp);
        int cw;
        if (n <= 0) {
            char q = '?';
            str_append(out, &q, 1);
            w++;
            i++;
            continue;
        }
        if (cp == '\t') {
            int emit = SI_TAB_WIDTH - (w % SI_TAB_WIDTH);
            if (w + emit > maxw)
            emit = maxw - w;
            draw_spaces(out, emit);
            w += emit;
            i += (size_t)n;
            continue;
        }
        if (cp < 32 || (cp >= 0x7F && cp < 0xA0)) {
            if (w + 1 > maxw)
            break;
            str_putc(out, '?');
            w++;
            i += (size_t)n;
            continue;
        }
        cw = utf8_cp_width(cp);
        if (cw == 0) {
            str_append(out, s + i, (size_t)n);
            i += (size_t)n;
            continue;
        }
        if (w + cw > maxw)
        break;
        str_append(out, s + i, (size_t)n);
        w += cw;
        i += (size_t)n;
    }
    if (pad) {
        while (w < maxw) {
            str_putc(out, ' ');
            w++;
        }
    }
    return w;
}

static void draw_spaces(Str *out, int n)
{
    while (n-- > 0)
    str_putc(out, ' ');
}

static void draw_center(Str *out, const char *text, int width)
{
    int tw = utf8_text_width(text, strlen(text));
    int left = (width - tw) / 2;
    if (left < 0)
    left = 0;
    draw_spaces(out, left);
    draw_text(out, text, strlen(text), width - left, true);
}

static void cell(Str *out, const char *text, int width, int bg, int fg,
bool bold)
{
    sgr_bg(out, bg);
    if (bold)
    sgr_bold(out);
    sgr_fg(out, fg);
    draw_text(out, text, strlen(text), width, true);
    sgr_reset(out);
}

static void sep_cell(Str *out, App *a, bool active)
{
    sgr_bg(out, a->theme.panel);
    sgr_fg(out, active ? a->theme.accent_bg : a->theme.dim);
    str_puts(out, "\xe2\x94\x82");
    sgr_reset(out);
}

static void fill_cells(Str *out, int bg, int n)
{
    sgr_bg(out, bg);
    while (n-- > 0)
    str_putc(out, ' ');
}

static void draw_button(Str *out, App *a, int x, int y, int w, int h,
const char *label, bool pressed)
{
    const Theme *t = &a->theme;
    int lw = (int)utf8_text_width(label, strlen(label));
    int total;
    int lx;
    int ly;

    if (w < 4 || h < 1)
    return;
    ly = y + (h - 1) / 2;
    if (lw > w - 4)
    lw = w - 4;
    if (lw < 0)
    lw = 0;
    total = lw + 4;
    lx = x + (w - total) / 2;
    if (lx < x + 1)
    lx = x + 1;
    sgr_move(out, ly, x);
    fill_cells(out, pressed ? t->accent_bg : t->panel, w);
    sgr_move(out, ly, lx);
    sgr_bg(out, pressed ? t->accent_bg : t->panel);
    sgr_fg(out, pressed ? t->selection_fg : t->fg);
    sgr_bold(out);
    str_puts(out, "[ ");
    draw_text(out, label, strlen(label), lw, false);
    str_puts(out, " ]");
    sgr_reset(out);
}

static void draw_caption_button(Str *out, App *a, int x, int y,
const char *glyph, bool pressed)
{
    const Theme *t = &a->theme;
    sgr_move(out, y, x);
    sgr_bg(out, pressed ? t->accent_bg : t->panel);
    sgr_fg(out, pressed ? t->selection_fg : t->dim);
    str_putc(out, '[');
    sgr_fg(out, pressed ? t->selection_fg : t->accent_bg);
    sgr_bold(out);
    str_puts(out, glyph);
    sgr_fg(out, pressed ? t->selection_fg : t->dim);
    str_putc(out, ']');
    sgr_reset(out);
}

/* Draw a flat tmux-style window frame and title line.  Content starts at
* y + 2 and spans x + 1 .. x + w - 2. */
static void draw_window_frame(App *a, Str *out, int x, int y, int w, int h,
const char *title, bool active)
{
    const Theme *t = &a->theme;
    int i;
    int tw = (int)utf8_text_width(title, strlen(title));

    if (w < 4 || h < 3)
    return;
    for (i = 0; i < h; i++) {
        sgr_move(out, y + i, x);
        sgr_bg(out, t->panel);
        if (i == 0 || i == h - 1) {
            int j;
            sgr_fg(out, t->border);
            str_puts(out, i == 0 ? "\xe2\x94\x8c" : "\xe2\x94\x94");
            for (j = 0; j < w - 2; j++)
            str_puts(out, "\xe2\x94\x80");
            str_puts(out, i == 0 ? "\xe2\x94\x90" : "\xe2\x94\x98");
        } else {
            sgr_fg(out, t->border);
            str_puts(out, "\xe2\x94\x82");
            if (i == 1) {
                sgr_fg(out, active ? t->accent_bg : t->dim);
                if (active)
                sgr_bold(out);
                if (tw > w - 4)
                tw = w - 4;
                {
                    int lead = (w - 2 - tw) / 2;
                    int j;
                    for (j = 0; j < lead; j++)
                    str_putc(out, ' ');
                    draw_text(out, title, strlen(title), tw, false);
                    for (j = lead + tw; j < w - 2; j++)
                    str_putc(out, ' ');
                }
            } else {
                fill_cells(out, t->panel, w - 2);
            }
            sgr_fg(out, t->border);
            str_puts(out, "\xe2\x94\x82");
        }
        sgr_reset(out);
    }
}

/* ------------------------------------------------------------------ */
/* Editor text                                                         */
/* ------------------------------------------------------------------ */

static bool line_in_function_file(App *a, int fi, int line)
{
    int i;
    int ln = line + 1;
    if (fi < 0 || (size_t)fi >= a->project.file_count)
    return false;
    for (i = 0; i < a->project.files[fi].sym_count; i++) {
        Symbol *s = &a->project.syms[a->project.files[fi].sym_start + i];
        if (s->kind == SYM_FUNCTION && ln >= s->line && ln <= s->end_line)
        return true;
    }
    return false;
}

static bool code_ident_char(unsigned char c)
{
    return isalnum(c) || c == '_';
}

static bool code_highlight_allowed(const HlSpan *spans, int ns,
int pos, int len)
{
    int k;
    for (k = 0; k < ns; k++) {
        if (pos >= spans[k].start && pos + len <= spans[k].end)
        return spans[k].kind == HL_NORMAL ||
        spans[k].kind == HL_LOCAL ||
        spans[k].kind == HL_GLOBAL;
    }
    return true;
}

static void draw_code_range(App *a, Str *out, Buffer *b, int line, int width,
int scroll, bool current, bool semantic,
int semantic_file, bool definition_line,
bool full_selection)
{
    HlSpan spans[1024];
    int ns;
    size_t start = buf_line_start(b, line);
    size_t end = buf_line_content_end(b, line);
    int vcol = 0;
    int printed = 0;
    size_t i = start;
    int si = 0;
    HlKind cur_kind = HL_NORMAL;
    int bg_mode = 0; /* 0 normal, 1 find, 2 selection, 3 variable, 4 def */
    int hstart[256];
    int hend[256];
    int nh = 0;
    int hi = 0;
    bool sel_active = full_selection ||
    (current && a->has_selection &&
    a->sel_buf == a->active);
    int sel_lo = 0;
    int sel_hi = 0;

    if (full_selection) {
        sel_lo = 0;
        sel_hi = (int)b->len;
    } else if (sel_active)
    {
        if (a->sel_anchor <= a->sel_cursor) {
            sel_lo = a->sel_anchor;
            sel_hi = a->sel_cursor;
        } else {
            sel_lo = a->sel_cursor;
            sel_hi = a->sel_anchor;
        }
    }

    ns = syntax_line_spans(&b->syn, b, line, spans, (int)SI_ARRAY_LEN(spans));
    if (semantic && (a->globals.count > 0 || a->types.count > 0 ||
    a->macros.count > 0 || a->nlocals > 0))
    {
        int k;
        for (k = 0; k < ns; k++) {
            const char *word;
            size_t wlen;
            if (spans[k].end <= spans[k].start)
            continue;
            word = b->data + start + spans[k].start;
            wlen = (size_t)(spans[k].end - spans[k].start);
            if (!(isalpha((unsigned char)word[0]) || word[0] == '_'))
            continue;
            if (spans[k].kind == HL_FUNC) {
                if (strlist_contains_n(&a->macros, word, wlen))
                spans[k].kind = HL_PREPROC;
                continue;
            }
            if (spans[k].kind != HL_NORMAL)
            continue;
            if (semantic_file == a->active &&
            app_local_in_scope(a, line + 1, word, wlen))
            spans[k].kind = HL_LOCAL;
            else if (strlist_contains_n(&a->globals, word, wlen))
            spans[k].kind = HL_GLOBAL;
            else if (strlist_contains_n(&a->types, word, wlen))
            spans[k].kind = HL_TYPE;
            else if (strlist_contains_n(&a->macros, word, wlen))
            spans[k].kind = HL_PREPROC;
            else if (line_in_function_file(a, semantic_file, line))
            spans[k].kind = HL_LOCAL;
        }
    }
    {
        const char *mark_word = NULL;
        const char *ld;
        size_t llen;
        size_t hlen;
        size_t p;
        if (definition_line && a->info_word[0])
        mark_word = a->info_word;
        else if (a->highlight_active && a->highlight_word[0])
        mark_word = a->highlight_word;
        if (mark_word)
        hlen = strlen(mark_word);
        else
        hlen = 0;
        ld = b->data + start;
        llen = end - start;
        for (p = 0; hlen > 0 && p + hlen <= llen && nh < 256; p++) {
            if (!code_ident_char((unsigned char)ld[p]))
            continue;
            if (p > 0 && code_ident_char((unsigned char)ld[p - 1]))
            continue;
            if (p + hlen < llen &&
            code_ident_char((unsigned char)ld[p + hlen]))
            continue;
            if (memcmp(ld + p, mark_word, hlen) == 0 &&
            (definition_line ||
            code_highlight_allowed(spans, ns, (int)p, (int)hlen)))
            {
                hstart[nh] = (int)p;
                hend[nh] = (int)(p + hlen);
                nh++;
                p += hlen - 1;
            }
        }
    }
    sgr_bg(out, full_selection ? a->theme.accent_bg :
    (current ? a->theme.current : a->theme.panel));
    sgr_fg(out, full_selection ? a->theme.selection_fg :
    a->theme.syn[HL_NORMAL]);

    while (i < end && printed < width) {
        uint32_t cp;
        int n = utf8_decode(b->data + i, end - i, &cp);
        int w;
        HlKind kind = HL_NORMAL;
        bool match;
        bool selected;
        bool highlighted;
        int want_mode;
        bool bad = false;

        while (si < ns && (int)(i - start) >= spans[si].end)
        si++;
        if (si < ns && (int)(i - start) >= spans[si].start)
        kind = spans[si].kind;
        if (n <= 0) {
            cp = '?';
            n = 1;
            w = 1;
            bad = true;
        } else if (cp == '\t')
        {
            w = SI_TAB_WIDTH - (vcol % SI_TAB_WIDTH);
        } else if (cp < 32 || (cp >= 0x7F && cp < 0xA0))
        {
            cp = '?';
            w = 1;
            bad = true;
        } else {
            w = utf8_cp_width(cp);
        }
        if (w < 0)
        w = 1;

        match = current && a->find_len > 0 && (int)i >= a->find_pos &&
        (int)i < a->find_pos + a->find_len;
        selected = sel_active && (int)i >= sel_lo && (int)i < sel_hi;
        while (hi < nh && (int)(i - start) >= hend[hi])
        hi++;
        highlighted = hi < nh && (int)(i - start) >= hstart[hi];
        want_mode = selected ? 2 : (highlighted ? 3 : (match ? 1 : 0));
        if (want_mode != bg_mode) {
            bg_mode = want_mode;
            if (bg_mode == 2) {
                sgr_bg(out, a->theme.accent_bg);
                sgr_fg(out, a->theme.selection_fg);
            } else if (bg_mode == 3) {
                /* Muted yellow background + black text: deliberately
                 * louder than syntax colors and the find-match color. */
                sgr_find_highlight_bg(out);
                sgr_find_highlight_fg(out);
            } else if (bg_mode == 1)
            {
                sgr_bg(out, 58);
                sgr_fg(out, 255);
            } else {
                sgr_bg(out, current ? a->theme.current : a->theme.panel);
                sgr_fg(out, a->theme.syn[cur_kind]);
            }
        }

        if (w > 0 && vcol + w <= scroll) {
            vcol += w;
            i += (size_t)n;
            continue;
        }
        if (w > 0 && vcol < scroll) {
            int show = vcol + w - scroll;
            if (show > width - printed)
            show = width - printed;
            draw_spaces(out, show);
            printed += show;
            vcol += w;
            i += (size_t)n;
            continue;
        }
        if (w > 0 && printed + w > width)
        break;
        if (kind != cur_kind) {
            cur_kind = kind;
            if (bg_mode == 0)
            sgr_fg(out, a->theme.syn[kind]);
        }
        if (w == 0) {
            if (!bad && vcol >= scroll && n > 0)
            str_append(out, b->data + i, (size_t)n);
            i += (size_t)n;
            continue;
        }
        if (cp == '\t') {
            draw_spaces(out, w);
        } else if (bad)
        {
            str_putc(out, '?');
        } else {
            str_append(out, b->data + i, (size_t)n);
        }
        printed += w;
        vcol += w;
        i += (size_t)n;
    }
    if (printed < width) {
        /* Normally do not let a match/highlight/selection background pad the
        * rest of the row; a full-file selection is the exception and covers
        * the whole editor width. */
        sgr_bg(out, full_selection ? a->theme.accent_bg :
        (current ? a->theme.current : a->theme.panel));
        sgr_fg(out, full_selection ? a->theme.selection_fg :
        a->theme.syn[cur_kind]);
        draw_spaces(out, width - printed);
    }
    sgr_reset(out);
}

static void draw_code(App *a, Str *out, Buffer *b, int line, int width,
bool full_selection)
{
    bool current = line == buf_line_of_offset(b, (size_t)b->cursor);
    draw_code_range(a, out, b, line, width, b->scroll_col, current, true,
    a->active, false, full_selection);
}

static const char *fold_guide_glyph(int line, int start, int end)
{
    if (line == start)
        return "\xe2\x94\x8c";
    if (line == end)
        return "\xe2\x94\x94";
    return "\xe2\x94\x82";
}

static void draw_editor_row(App *a, Str *out, int row, int line)
{
    Buffer *b = app_buffer(a);
    const Theme *t = &a->theme;
    bool current = b && line == buf_line_of_offset(b, (size_t)b->cursor);
    bool full_selection = b && a->has_selection &&
    a->sel_buf == a->active &&
    a->sel_anchor == 0 &&
    a->sel_cursor == (int)b->len;
    bool foldable = false;
    bool folded = false;
    bool marker = false;
    const char *outer = NULL;
    const char *inner = NULL;
    char num[32];

    (void)row;
    if (!b || line < 0 || (size_t)line >= buf_line_count(b)) {
        sgr_bg(out, full_selection ? t->accent_bg : t->panel);
        if (full_selection)
        sgr_fg(out, t->selection_fg);
        draw_spaces(out, a->cw);
        sgr_reset(out);
        return;
    }
    foldable = buffer_fold_range(b, line, NULL, NULL, &folded);
    marker = foldable && (folded || current);
    if (a->fold_chain_active && line >= a->fold_chain_start &&
        line <= a->fold_chain_end)
        outer = fold_guide_glyph(line, a->fold_chain_start,
                                 a->fold_chain_end);
    if (!marker && a->fold_guide_active && line >= a->fold_guide_start &&
        line <= a->fold_guide_end)
        inner = fold_guide_glyph(line, a->fold_guide_start,
                                 a->fold_guide_end);

    sgr_bg(out, full_selection ? t->accent_bg :
    (current ? t->current : t->face));
    sgr_fg(out, full_selection ? t->selection_fg :
    (current ? t->fg : t->dim));
    if (current && !full_selection)
    sgr_bold(out);
    snprintf(num, sizeof(num), "%*d", a->gutter_w, line + 1);
    draw_text(out, num, strlen(num), a->gutter_w, true);

    /* Outer column: full if/else-if/else chain scope. */
    if (outer) {
        sgr_fg(out, full_selection ? t->selection_fg : t->dim);
        str_puts(out, outer);
        sgr_fg(out, full_selection ? t->selection_fg :
        (current ? t->fg : t->dim));
    } else {
        str_putc(out, ' ');
    }

    /* Inner column: current fold marker, else the nearest block guide. */
    if (marker) {
        str_putc(out, folded ? '+' : '-');
    } else if (inner) {
        sgr_fg(out, full_selection ? t->selection_fg : t->dim);
        str_puts(out, inner);
    } else {
        str_putc(out, ' ');
    }
    sgr_reset(out);

    sgr_bg(out, full_selection ? t->accent_bg :
    (current ? t->current : t->panel));
    sgr_fg(out, full_selection ? t->selection_fg : t->border);
    str_puts(out, " \xe2\x94\x82 ");
    sgr_reset(out);

    draw_code(a, out, b, line, a->ed_w, full_selection);
}

/* ------------------------------------------------------------------ */
/* Side panels                                                         */
/* ------------------------------------------------------------------ */

static void draw_outline_row(App *a, Str *out, int row)
{
    const Theme *t = &a->theme;
    int idx = a->outline_scroll + row;
    bool selected = a->focus == FOCUS_OUTLINE && idx == a->outline_sel;
    bool active = idx == a->outline_sel;
    int bg = selected ? t->accent_bg : (active ? t->panel_alt : t->panel);
    int fg = selected ? t->selection_fg : (active ? t->fg : t->dim);
    int detail_fg = selected ? t->selection_fg : t->dim;
    ViewItem *it;
    int inner;
    int dw;
    int lw;

    if ((size_t)idx >= a->outline.count) {
        sgr_bg(out, t->panel);
        draw_spaces(out, a->lw);
        sgr_reset(out);
        return;
    }
    it = &a->outline.items[idx];
    sgr_bg(out, bg);
    sgr_fg(out, fg);
    inner = a->lw - 2;
    dw = utf8_text_width(it->detail, strlen(it->detail));
    if (dw > 6)
    dw = 6;
    lw = inner - dw - 1;
    if (lw < 4) {
        lw = inner;
        dw = 0;
    }
    str_putc(out, ' ');
    draw_text(out, it->label, strlen(it->label), lw, true);
    if (dw > 0) {
        str_putc(out, ' ');
        sgr_fg(out, detail_fg);
        draw_text(out, it->detail, strlen(it->detail), dw, true);
        sgr_fg(out, fg);
    }
    str_putc(out, ' ');
    sgr_reset(out);
}

static unsigned char lower_ascii_byte(unsigned char c)
{
    if (c >= 'A' && c <= 'Z')
    return (unsigned char)(c - 'A' + 'a');
    return c;
}

static int file_match_marks(const char *text, const char *filter, int *marks,
int max_marks)
{
    int n = 0;
    int ti = 0;
    const char *f;

    for (f = filter; *f; f++) {
        unsigned char fc = lower_ascii_byte((unsigned char)*f);
        bool found = false;

        while (text[ti]) {
            if (lower_ascii_byte((unsigned char)text[ti]) == fc) {
                found = true;
                break;
            }
            ti++;
        }
        if (!found)
        return 0;
        if (n < max_marks)
        marks[n++] = ti;
        ti++;
    }
    return n;
}

static int draw_file_text(Str *out, const char *s, size_t len, int maxw,
bool pad, int base_off, const char *filter,
int bg, int fg)
{
    int marks[128];
    int nmarks = 0;
    int w = 0;
    size_t i = 0;
    bool hl = false;

    if (maxw <= 0)
    return 0;
    if (base_off >= 0 && (size_t)base_off < len && filter[0])
    nmarks = file_match_marks(s + base_off, filter, marks, 128);
    sgr_bg(out, bg);
    sgr_fg(out, fg);
    while (i < len && w < maxw) {
        uint32_t cp;
        int n = utf8_decode(s + i, len - i, &cp);
        bool want = false;
        int cw;

        if (n <= 0) {
            char q = '?';

            str_append(out, &q, 1);
            w++;
            i++;
            continue;
        }
        if (cp == '\t') {
            int emit = SI_TAB_WIDTH - (w % SI_TAB_WIDTH);

            if (w + emit > maxw)
            emit = maxw - w;
            draw_spaces(out, emit);
            w += emit;
            i += (size_t)n;
            continue;
        }
        if (cp < 32 || (cp >= 0x7F && cp < 0xA0)) {
            if (w + 1 > maxw)
            break;
            str_putc(out, '?');
            w++;
            i += (size_t)n;
            continue;
        }
        cw = utf8_cp_width(cp);
        if (cw == 0) {
            str_append(out, s + i, (size_t)n);
            i += (size_t)n;
            continue;
        }
        if (w + cw > maxw)
        break;
        if (base_off >= 0 && (int)i >= base_off) {
            int k;
            int off = (int)i - base_off;

            for (k = 0; k < nmarks; k++) {
                if (marks[k] == off) {
                    want = true;
                    break;
                }
            }
        }
        if (want != hl) {
            if (want) {
                sgr_find_highlight_bg(out);
                sgr_find_highlight_fg(out);
            } else {
                sgr_bg(out, bg);
                sgr_fg(out, fg);
            }
            hl = want;
        }
        str_append(out, s + i, (size_t)n);
        w += cw;
        i += (size_t)n;
    }
    if (hl) {
        sgr_bg(out, bg);
        sgr_fg(out, fg);
    }
    if (pad)
    draw_spaces(out, maxw - w);
    return w;
}

static void draw_file_filter(App *a, Str *out)
{
    const Theme *t = &a->theme;
    bool active = a->focus == FOCUS_PROJECT;
    const char *hint = "Ctrl+Alt+F";
    int hint_w = (int)strlen(hint);
    int hint_margin = 2; /* keep one cell before the outer right border */
    int width = a->rw;
    int used;
    int avail;
    int text_end;
    int hint_start;

    sgr_bg(out, active ? t->panel_alt : t->panel);
    sgr_fg(out, active ? t->fg : t->dim);
    if (active)
    sgr_bold(out);
    used = draw_text(out, " Filter: ", 9, width, false);
    /* Reserve the right edge for the shortcut hint when the pane is wide
       enough; otherwise the input gets the whole row. */
    avail = width - used;
    if (avail >= hint_w + hint_margin + 1)
        avail -= hint_w + hint_margin + 1;
    if (avail < 0)
        avail = 0;
    text_end = used + avail;
    if (avail > 0) {
        if (a->file_filter_len > 0) {
            sgr_fg(out, t->fg);
            used += draw_text(out, a->file_filter,
            (size_t)a->file_filter_len, avail, false);
        } else {
            const char *placeholder = "type to filter";
            if (avail < (int)strlen(placeholder))
                placeholder = "type";
            sgr_fg(out, t->dim);
            used += draw_text(out, placeholder, strlen(placeholder), avail,
                              false);
        }
    }
    if (active && used < text_end) {
        sgr_bg(out, t->accent_bg);
        sgr_fg(out, t->selection_fg);
        str_putc(out, ' ');
        used++;
    }
    hint_start = width - hint_w - hint_margin;
    if (used < hint_start) {
        sgr_reset(out);
        sgr_bg(out, active ? t->panel_alt : t->panel);
        sgr_fg(out, t->dim);
        draw_spaces(out, hint_start - used);
        used = hint_start;
        used += draw_text(out, hint, (size_t)strlen(hint), hint_w, false);
    }
    if (used < width) {
        sgr_bg(out, active ? t->panel_alt : t->panel);
        draw_spaces(out, width - used);
    }
    sgr_reset(out);
}

static void draw_file_row(App *a, Str *out, int row)
{
    const Theme *t = &a->theme;
    int vr = a->file_scroll + row;
    int idx;
    bool selected;
    bool info_selected;
    int active_fi = app_active_file_index(a);
    int bg;
    int fg;
    char path[1024];
    char dir[1024];
    char shortpath[1024];
    char label[1200];
    const char *base;
    const char *slash;
    int name_w;
    int path_w;
    Buffer *b;

    if ((size_t)vr >= a->file_view_count) {
        sgr_bg(out, t->panel);
        draw_spaces(out, a->rw);
        sgr_reset(out);
        return;
    }
    idx = a->file_view[vr];
    selected = a->focus == FOCUS_PROJECT && idx == a->file_sel;
    info_selected = a->info_valid && a->info_def_file == idx;
    bg = selected ? t->accent_bg : (idx == active_fi ? t->panel_alt : t->panel);
    fg = selected ? t->selection_fg : (idx == active_fi ? t->fg : t->dim);
    if (info_selected) {
        bg = find_highlight_bg_color();
        fg = find_highlight_fg_color();
    }
    b = NULL;
    {
        int i;
        for (i = 0; i < a->nbuf; i++) {
            if (strcmp(a->bufs[i]->path, a->project.files[idx].path) == 0) {
                b = a->bufs[i];
                break;
            }
        }
    }
    snprintf(path, sizeof(path), "%s", a->project.files[idx].rel);
    slash = strrchr(path, '/');
    if (slash) {
        base = slash + 1;
        snprintf(dir, sizeof(dir), "%.*s/", (int)(slash - path), path);
    } else {
        base = path;
        snprintf(dir, sizeof(dir), "./");
    }

    /* Two columns: directory path on the left, file name on the right. */
    name_w = (a->rw - 1) / 2;
    if (name_w < 8)
        name_w = 8;
    if (name_w > a->rw - 10)
        name_w = a->rw - 10;
    if (name_w < 1)
        name_w = 1;
    path_w = a->rw - name_w - 1;
    if (path_w < 1)
        path_w = 1;

    path_shorten(dir, path_w, shortpath, sizeof(shortpath));
    draw_file_text(out, shortpath, strlen(shortpath), path_w, true, -1,
                   "", bg, fg);

    sgr_bg(out, bg);
    sgr_fg(out, t->border);
    str_puts(out, "\xe2\x94\x82");

    snprintf(label, sizeof(label), "%c %s%s", idx == active_fi ? '>' : ' ',
             base, b && buf_is_dirty(b) ? "*" : "");
    draw_file_text(out, label, strlen(label), name_w, true, 2,
                   a->file_filter, bg, fg);
    sgr_reset(out);
}

static void draw_right_row(App *a, Str *out, int row)
{
    const Theme *t = &a->theme;
    int idx = a->sym_scroll + row;
    ViewItem *it;
    bool selected;
    int bg;
    int fg;
    int detail_fg;
    int inner;
    int dw;
    int lw;

    if ((size_t)idx >= a->view.count) {
        sgr_bg(out, t->panel);
        draw_spaces(out, a->rw);
        sgr_reset(out);
        return;
    }
    it = &a->view.items[idx];
    if (it->is_header) {
        sgr_bg(out, t->panel_alt);
        sgr_fg(out, t->fg);
        sgr_bold(out);
        str_putc(out, ' ');
        draw_text(out, it->label, strlen(it->label), a->rw - 1, true);
        sgr_reset(out);
        return;
    }
    selected = a->focus == FOCUS_CONTEXT && idx == a->sym_sel;
    bg = selected ? t->accent_bg : t->panel;
    fg = selected ? t->selection_fg : t->fg;
    detail_fg = selected ? t->selection_fg : t->dim;
    sgr_bg(out, bg);
    sgr_fg(out, fg);
    inner = a->rw - 2;
    dw = utf8_text_width(it->detail, strlen(it->detail));
    if (dw > 14)
    dw = 14;
    if (dw > inner / 2)
    dw = inner / 2;
    {
        int depth = it->depth;
        if (depth > 8)
        depth = 8;
        if (depth > 0) {
            draw_spaces(out, (depth - 1) * 2);
            str_puts(out, "\xe2\x86\xb3 "); /* ↳ */
            inner -= (depth - 1) * 2 + 2;
        }
    }
    lw = inner - dw - 1;
    if (lw < 4) {
        lw = inner;
        dw = 0;
    }
    str_putc(out, ' ');
    draw_text(out, it->label, strlen(it->label), lw, true);
    if (dw > 0) {
        str_putc(out, ' ');
        sgr_fg(out, detail_fg);
        draw_text(out, it->detail, strlen(it->detail), dw, true);
        sgr_fg(out, fg);
    }
    str_putc(out, ' ');
    sgr_reset(out);
}

/* ------------------------------------------------------------------ */
/* CALL FLOW graph                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *ch;
    int fg;
    int bg;
    bool bold;
} CfCell;

typedef struct {
    int item;
    int parent;
    int first;
    int next;
    int depth;
    int row;
    int col;
    int w;
    bool visible;
} CfNode;

#define CF_BOX_H 3
#define CF_GAP 3
#define CF_MIN_W 8

static void cf_put(CfCell *cv, int w, int h, int x, int y,
const char *ch, int fg, int bg)
{
    if (x < 0 || x >= w || y < 0 || y >= h)
    return;
    cv[y * w + x].ch = ch;
    cv[y * w + x].fg = fg;
    cv[y * w + x].bg = bg;
}

static int cf_layout_node(CfNode *n, int idx, int visible_depth,
int *cursor)
{
    int child = n[idx].first;
    int start = -1;
    int end = -1;
    if (child < 0 || n[idx].depth >= visible_depth) {
        n[idx].row = *cursor;
        *cursor += CF_BOX_H + 1;
        return n[idx].row;
    }
    while (child >= 0) {
        int r = cf_layout_node(n, child, visible_depth, cursor);
        if (start < 0 || r < start)
        start = r;
        if (r > end)
        end = r;
        child = n[child].next;
    }
    n[idx].row = start + (end - start) / 2;
    return n[idx].row;
}

static void cf_draw_edges(CfCell *cv, int w, int h, CfNode *n, int nn,
int scroll, int fg, int bg)
{
    int i;
    for (i = 0; i < nn; i++) {
        int child;
        int first_y = -1;
        int last_y = -1;
        int busx;
        int py;
        if (!n[i].visible || n[i].first < 0)
        continue;
        for (child = n[i].first; child >= 0; child = n[child].next) {
            int cy;
            if (!n[child].visible)
            continue;
            cy = n[child].row + 1 - scroll;
            if (first_y < 0)
            first_y = cy;
            last_y = cy;
        }
        if (first_y < 0)
        continue;
        busx = n[i].col + n[i].w + 1;
        py = n[i].row + 1 - scroll;
        if (first_y == last_y) {
            int x;
            for (x = n[i].col + n[i].w; x < busx + 1; x++)
            cf_put(cv, w, h, x, py, "\xe2\x94\x80", fg, bg);
            child = n[i].first;
            while (child >= 0 && !n[child].visible)
            child = n[child].next;
            if (child >= 0) {
                for (x = busx + 1; x < n[child].col; x++)
                cf_put(cv, w, h, x, py, "\xe2\x94\x80", fg, bg);
            }
            cf_put(cv, w, h, busx, py, "\xe2\x97\x80", fg, bg);
        } else {
            int y;
            if (first_y > last_y) {
                int t = first_y;
                first_y = last_y;
                last_y = t;
            }
            for (y = first_y; y <= last_y; y++)
            cf_put(cv, w, h, busx, y, "\xe2\x94\x82", fg, bg);
            for (y = n[i].col + n[i].w; y <= busx; y++)
            cf_put(cv, w, h, y, py, "\xe2\x94\x80", fg, bg);
            cf_put(cv, w, h, n[i].col + n[i].w + 1, py,
            "\xe2\x97\x80", fg, bg);
            for (child = n[i].first; child >= 0; child = n[child].next) {
                int cy;
                int x;
                if (!n[child].visible)
                continue;
                cy = n[child].row + 1 - scroll;
                for (x = busx + 1; x < n[child].col; x++)
                cf_put(cv, w, h, x, cy, "\xe2\x94\x80", fg, bg);
                cf_put(cv, w, h, busx, cy, "\xe2\x94\x9c", fg, bg);
            }
        }
    }
}

static void cf_draw_box(CfCell *cv, int w, int h, CfNode *n, int scroll,
bool selected, const Theme *t)
{
    int y = n->row - scroll;
    int x = n->col;
    int i;
    int bg = selected ? t->accent_bg : t->panel_alt;
    int border = selected ? t->selection_fg : t->border;
    if (y + CF_BOX_H <= 0 || y >= h)
    return;
    for (i = 0; i < n->w; i++) {
        const char *top = i == 0 ? "\xe2\x94\x8c"
        : i == n->w - 1 ? "\xe2\x94\x90" : "\xe2\x94\x80";
        const char *bot = i == 0 ? "\xe2\x94\x94"
        : i == n->w - 1 ? "\xe2\x94\x98" : "\xe2\x94\x80";
        cf_put(cv, w, h, x + i, y, top, border, bg);
        cf_put(cv, w, h, x + i, y + 2, bot, border, bg);
        cf_put(cv, w, h, x + i, y + 1, " ", border, bg);
    }
    cf_put(cv, w, h, x, y + 1, "\xe2\x94\x82", border, bg);
    cf_put(cv, w, h, x + n->w - 1, y + 1, "\xe2\x94\x82", border, bg);
}

static void cf_function_name(const char *sig, char *out, size_t outsz)
{
    if (!symbol_short_name(sig, out, outsz))
    snprintf(out, outsz, "%s", sig ? sig : "");
}

static void draw_relations_missing(App *a, Str *out, int top, int pane_h)
{
    int r;
    int x0 = a->lw + 1 + a->cw + 1;
    for (r = 0; r < pane_h; r++) {
        sgr_move(out, top + r, x0);
        sgr_bg(out, a->theme.panel);
        draw_spaces(out, a->rw);
        sgr_reset(out);
    }
    if (pane_h > 0) {
        sgr_move(out, top, x0);
        sgr_bg(out, a->theme.panel);
        sgr_fg(out, a->theme.fg);
        sgr_bold(out);
        draw_center(out, "RELATION INDEX NOT BUILT", a->rw);
        sgr_reset(out);
    }
    if (pane_h > 2) {
        sgr_move(out, top + 2, x0);
        sgr_bg(out, a->theme.panel);
        sgr_fg(out, a->theme.dim);
        draw_center(out, "Press Ctrl+R, or Project > Build Relations", a->rw);
        sgr_reset(out);
    }
    if (pane_h > 3) {
        sgr_move(out, top + 3, x0);
        sgr_bg(out, a->theme.panel);
        sgr_fg(out, a->theme.dim);
        draw_center(out, "call/variable tables", a->rw);
        sgr_reset(out);
    }
    a->show_cursor = false;
}

static bool draw_call_flow_pane(App *a, Str *out, int top, int pane_h)
{
    int pane_w = a->rw;
    int x0 = a->lw + 1 + a->cw + 1;
    CfNode *nodes;
    CfCell *cv;
    int nn = 0;
    int root = -1;
    int i;
    int maxdepth = 0;
    int max_levels;
    int levels;
    int bw;
    int gap = CF_GAP;
    int cursor = 0;
    int total;
    int selected = -1;
    int selrow = -1;
    int scroll;
    int visible_depth;

    a->call_box_count = 0;
    if (a->context_need_relations) {
        draw_relations_missing(a, out, top, pane_h);
        return true;
    }
    if (pane_h < 4 || pane_w < 16)
    return false;

    nodes = xcalloc(a->view.count ? a->view.count : 1, sizeof(*nodes));
    {
        int last[10];
        for (i = 0; i < 10; i++)
        last[i] = -1;
        for (i = 0; i < (int)a->view.count; i++) {
            ViewItem *it = &a->view.items[i];
            int d;
            int p;
            if (it->is_header || it->file_index < 0)
            continue;
            if (root < 0) {
                root = nn;
                nodes[nn].item = i;
                nodes[nn].parent = -1;
                nodes[nn].first = -1;
                nodes[nn].next = -1;
                nodes[nn].depth = 0;
                last[0] = nn;
                nn++;
                continue;
            }
            d = it->depth;
            if (d < 1)
            d = 1;
            if (d > 8)
            d = 8;
            p = last[d - 1];
            if (p < 0)
            p = root;
            nodes[nn].item = i;
            nodes[nn].parent = p;
            nodes[nn].first = -1;
            nodes[nn].next = -1;
            nodes[nn].depth = d;
            if (nodes[p].first < 0)
            nodes[p].first = nn;
            else {
                int s = nodes[p].first;
                while (nodes[s].next >= 0)
                s = nodes[s].next;
                nodes[s].next = nn;
            }
            last[d] = nn;
            if (d > maxdepth)
            maxdepth = d;
            nn++;
        }
    }
    if (root < 0 || nn == 0) {
        free(nodes);
        return false;
    }
    max_levels = (pane_w - 2 + gap) / (CF_MIN_W + gap);
    if (max_levels < 1)
    max_levels = 1;
    levels = maxdepth + 1;
    if (levels > max_levels)
    levels = max_levels;
    bw = (pane_w - 2 - gap * (levels - 1)) / levels;
    if (bw > 22)
    bw = 22;
    if (bw < CF_MIN_W)
    bw = CF_MIN_W;
    visible_depth = levels - 1;

    for (i = 0; i < nn; i++) {
        nodes[i].visible = nodes[i].depth <= visible_depth;
        nodes[i].w = bw;
        nodes[i].col = 1 + nodes[i].depth * (bw + gap);
    }
    cf_layout_node(nodes, root, visible_depth, &cursor);
    total = cursor;

    for (i = 0; i < nn; i++) {
        if (nodes[i].item == a->sym_sel) {
            selected = i;
            break;
        }
    }
    if (selected < 0)
    selected = root;
    if (nodes[selected].visible)
    selrow = nodes[selected].row;
    scroll = a->context_scroll;
    if (selrow >= 0) {
        if (selrow < scroll)
        scroll = selrow;
        if (selrow + CF_BOX_H > scroll + pane_h)
        scroll = selrow + CF_BOX_H - pane_h;
    }
    if (scroll > total - pane_h)
    scroll = total - pane_h;
    if (scroll < 0)
    scroll = 0;
    a->context_scroll = scroll;

    if (a->call_box_cap < (size_t)nn) {
        a->call_box_cap = (size_t)nn;
        a->call_boxes = xrealloc(a->call_boxes,
        a->call_box_cap * sizeof(*a->call_boxes));
    }
    a->call_box_count = 0;
    a->call_box_top = top;
    a->call_box_x = x0;
    a->call_box_scroll = scroll;
    for (i = 0; i < nn; i++) {
        if (!nodes[i].visible)
        continue;
        a->call_boxes[a->call_box_count].item = nodes[i].item;
        a->call_boxes[a->call_box_count].row = nodes[i].row;
        a->call_boxes[a->call_box_count].col = nodes[i].col;
        a->call_boxes[a->call_box_count].w = nodes[i].w;
        a->call_box_count++;
    }

    cv = xcalloc((size_t)pane_w * (size_t)pane_h, sizeof(*cv));
    for (i = 0; i < pane_w * pane_h; i++) {
        cv[i].ch = " ";
        cv[i].fg = a->theme.panel;
        cv[i].bg = a->theme.panel;
    }
    cf_draw_edges(cv, pane_w, pane_h, nodes, nn, scroll,
    a->theme.dim, a->theme.panel);
    for (i = 0; i < nn; i++) {
        if (nodes[i].visible)
        cf_draw_box(cv, pane_w, pane_h, &nodes[i], scroll,
        i == selected, &a->theme);
    }

    for (i = 0; i < pane_h; i++) {
        int x;
        int lastfg = -1;
        int lastbg = -1;
        sgr_move(out, top + i, x0);
        for (x = 0; x < pane_w; x++) {
            CfCell *c = &cv[i * pane_w + x];
            if (c->fg != lastfg) {
                sgr_fg(out, c->fg);
                lastfg = c->fg;
            }
            if (c->bg != lastbg) {
                sgr_bg(out, c->bg);
                lastbg = c->bg;
            }
            str_puts(out, c->ch);
        }
        sgr_reset(out);
        /* Labels are overlaid after the cell row, so UTF-8 text is not
        * split into one-byte canvas cells. */
        for (int j = 0; j < nn; j++) {
            CfNode *n = &nodes[j];
            int by = n->row + 1 - scroll;
            if (!n->visible || by != i)
            continue;
            sgr_move(out, top + i, x0 + n->col + 1);
            char name[128];
            cf_function_name(a->view.items[n->item].label, name,
            sizeof(name));
            sgr_bg(out, j == selected ? a->theme.accent_bg
            : a->theme.panel_alt);
            sgr_fg(out, j == selected ? a->theme.selection_fg
            : a->theme.fg);
            draw_text(out, name, strlen(name), n->w - 2, true);
            sgr_reset(out);
        }
    }
    free(cv);
    free(nodes);
    (void)total;
    return true;
}

/* ------------------------------------------------------------------ */
/* Header / status                                                     */
/* ------------------------------------------------------------------ */

static void draw_title(App *a, Str *out)
{
    const Theme *t = &a->theme;
    Str text;
    int i;
    int bx = a->cols - 12;
    int maxw;
    bool pressed = a->press_kind == PRESS_TITLE_BUTTON && a->press_inside;

    if (bx < 1)
    bx = 1;
    maxw = bx - 2;
    str_init(&text);
    if (a->project.root)
    str_printf(&text, " SI-C - %s  ", path_basename(a->project.root));
    else
    str_puts(&text, " SI-C - [no project]  ");
    if (a->nbuf == 0) {
        str_puts(&text, "[no file]");
    } else {
        for (i = 0; i < a->nbuf; i++) {
            Buffer *b = a->bufs[i];
            if (i > 0)
            str_putc(&text, ' ');
            if (i == a->active)
            str_putc(&text, '[');
            str_puts(&text, b->name);
            if (buf_is_dirty(b))
            str_putc(&text, '*');
            if (i == a->active)
            str_putc(&text, ']');
            if (utf8_text_width(text.data, text.len) > maxw)
            break;
        }
        if (i < a->nbuf - 1)
        str_printf(&text, " +%d", a->nbuf - i - 1);
    }
    sgr_move(out, 0, 0);
    fill_cells(out, t->panel, a->cols);
    sgr_move(out, 0, 1);
    sgr_bg(out, t->panel);
    sgr_fg(out, t->fg);
    sgr_bold(out);
    if (maxw > 0)
    draw_text(out, text.data ? text.data : "", text.len, maxw, true);
    sgr_reset(out);
    draw_caption_button(out, a, bx, 0, "_", pressed && a->press_arg == 0);
    draw_caption_button(out, a, bx + 4, 0,
    a->maximized ? "\xe2\x9d\x90" : "\xe2\x96\xa1",
    pressed && a->press_arg == 1);
    draw_caption_button(out, a, bx + 8, 0, "\xc3\x97",
    pressed && a->press_arg == 2);
    str_free(&text);
}

static void draw_menubar(App *a, Str *out)
{
    const Theme *t = &a->theme;
    int xs[APP_MENU_GROUPS];
    int ws[APP_MENU_GROUPS];
    int i;

    app_menu_tab_layout(a, xs, ws);
    sgr_move(out, 1, 0);
    fill_cells(out, t->face, a->cols);
    for (i = 0; i < APP_MENU_GROUPS; i++) {
        const char *name = app_menu_group_name(i);
        bool open = a->menu_active && a->menu_group == i;
        bool down = a->press_kind == PRESS_MENU_TAB && a->press_inside &&
        a->press_arg == i;
        sgr_move(out, 1, xs[i]);
        sgr_bg(out, open || down ? t->accent_bg : t->face);
        sgr_fg(out, open || down ? t->selection_fg : t->fg);
        if (open || down)
        sgr_bold(out);
        str_putc(out, ' ');
        draw_text(out, name, strlen(name), ws[i] - 2, false);
        str_putc(out, ' ');
        sgr_reset(out);
    }
}

static void title_cell(Str *out, App *a, const char *text, int width,
bool active)
{
    const Theme *t = &a->theme;
    int used;
    if (width <= 0)
    return;
    sgr_bg(out, t->panel);
    sgr_fg(out, active ? t->accent_bg : t->dim);
    if (active)
    sgr_bold(out);
    used = draw_text(out, text, strlen(text), width, false);
    sgr_fg(out, active ? t->accent_bg : t->border);
    while (used < width) {
        str_puts(out, "\xe2\x94\x80");
        used++;
    }
    sgr_reset(out);
}

static void draw_header(App *a, Str *out)
{
    char title[256];
    Buffer *b = app_buffer(a);
    int row = a->content_top - 1;
    bool left_active = a->focus != FOCUS_PROJECT &&
    a->focus != FOCUS_CONTEXT;
    bool right_active = a->focus != FOCUS_OUTLINE;

    sgr_move(out, row, 0);
    title_cell(out, a, "  FILE OUTLINE ", a->lw,
    a->focus == FOCUS_OUTLINE);
    sep_cell(out, a, left_active);

    if (b) {
        snprintf(title, sizeof(title), " %s%s ", b->name,
        buf_is_dirty(b) ? " *" : "");
    } else {
        snprintf(title, sizeof(title), " SI-C ");
    }
    title_cell(out, a, title, a->cw, a->focus == FOCUS_EDITOR);
    if (a->rw > 0) {
        sep_cell(out, a, right_active);
        if (a->view.kind == VIEW_CONTEXT &&
        a->focus == FOCUS_CONTEXT)
        {
            size_t nodes = 0;
            size_t vi;
            for (vi = 0; vi < a->view.count; vi++) {
                if (!a->view.items[vi].is_header &&
                a->view.items[vi].file_index >= 0)
                nodes++;
            }
            snprintf(title, sizeof(title), " CALL FLOW (%lu) ",
            (unsigned long)nodes);
        } else if (a->file_filter_len > 0)
        {
            snprintf(title, sizeof(title), " PROJECT FILES (%lu/%lu) ",
            (unsigned long)a->file_view_count,
            (unsigned long)a->project.file_count);
        } else {
            snprintf(title, sizeof(title), " PROJECT FILES (%lu) ",
            (unsigned long)a->project.file_count);
        }
        title_cell(out, a, title, a->rw, a->focus == FOCUS_PROJECT);
    }
    sgr_reset(out);
}

static void current_function(App *a, char *out, size_t size)
{
    Buffer *b = app_buffer(a);
    int fi;
    int line;
    int i;
    int best = -1;
    int best_span = INT_MAX;

    out[0] = '\0';
    if (!b)
    return;
    fi = app_active_file_index(a);
    if (fi < 0 || (size_t)fi >= a->project.file_count)
    return;
    line = buf_line_of_offset(b, (size_t)b->cursor) + 1;
    for (i = 0; i < a->project.files[fi].sym_count; i++) {
        Symbol *s = &a->project.syms[a->project.files[fi].sym_start + i];
        if (s->kind != SYM_FUNCTION)
        continue;
        if (s->line <= line && line <= s->end_line) {
            int span = s->end_line - s->line;
            if (span < best_span) {
                best_span = span;
                best = a->project.files[fi].sym_start + i;
            }
        }
    }
    if (best >= 0)
    snprintf(out, size, "%s", a->project.syms[best].name);
}

static void draw_hint(App *a, Str *out)
{
    const char *hint;
    if (a->help)
    hint = " press any key to close help ";
    else if (a->compile_active)
    hint = a->compile_running
    ? " COMPILE  Esc cancel  Up/Down PgUp/PgDn scroll "
    : " COMPILE  Enter/Esc close  Up/Down PgUp/PgDn scroll ";
    else if (a->menu_active)
    hint = " MENU  Up/Down select  Enter execute  Esc close ";
    else if (a->prompt == PROMPT_QUIT)
    hint = " y save all   n discard changes   c cancel ";
    else if (a->prompt == PROMPT_FORMAT)
    hint = " c/Enter current file   a all files   Esc cancel ";
    else if (a->prompt == PROMPT_PROJECT || a->prompt == PROMPT_NEW_PROJECT ||
    a->prompt == PROMPT_PROJECT_NAME)
    hint = " Enter confirm   Esc cancel   Left/Right edit ";
    else if (a->prompt != PROMPT_NONE)
    hint = " Enter execute   Esc cancel   Left/Right edit   Ctrl+U clear ";
    else if (a->dir_active)
    hint = " PROJECT FOLDER  Enter select   Backspace parent   Esc cancel ";
    else if (a->project_picker_active)
    hint = " RECENT PROJECTS  Up/Down select  Enter open  Ctrl+O browse  Ctrl+N new  Esc close ";
    else if (!a->project.root)
    hint = " NO PROJECT  Ctrl+O open folder  Ctrl+N new project  F1 help ";
    else if (a->comp_active)
    hint = " COMPLETION  Up/Down select  PgUp/PgDn  Tab/Enter accept  Esc close ";
    else if (a->defs_active && a->focus == FOCUS_INFO)
    hint = " DEFINITIONS  Up/Down preview  Enter preview  Esc close ";
    else if (a->defs_active && a->focus == FOCUS_EDITOR)
    hint = " DEFINITIONS  Tab focuses list  Esc closes  F1 help ";
    else if (a->build_config_changed)
    hint = " BUILD CONFIG CHANGED  press F5 to rebuild the index ";
    else if (a->focus == FOCUS_OUTLINE)
    hint = " OUTLINE  Up/Down select  Enter jumps  Tab focus  Esc editor  F1 help ";
    else if (a->focus == FOCUS_PROJECT)
    hint = " PROJECT  type to filter  Up/Down select  Enter opens  Esc clear/editor ";
    else if (a->focus == FOCUS_CONTEXT)
    hint = " CALL FLOW  Up/Down select  Enter jumps  Tab focus  Esc editor  F1 help ";
    else if (a->focus == FOCUS_INFO)
    hint = " SYMBOL INFO  Tab focus  Ctrl+F4/Esc editor  F1 help ";
    else if (a->cols < 120)
    hint = " F2 outline  ^F3 flow  ^F4 editor  F3 next  F4 prev  F7 files  F6 format  ^F find  ^F5 compile  F1 help ";
    else
    hint = " F2 outline  Ctrl+F3 call-flow  Ctrl+F4 editor  F3 next  F4 prev  F7 files  F6 format  ^F find  F8 highlight  F10 back  ^F10 fwd  ^F5 compile  F12 def  F1 help ";

    sgr_move(out, a->rows - 2, 0);
    sgr_bg(out, a->theme.panel);
    sgr_fg(out, a->theme.dim);
    draw_text(out, hint, strlen(hint), a->cols, true);
    sgr_reset(out);
}

static void draw_status(App *a, Str *out)
{
    const Theme *t = &a->theme;
    int row = a->rows - 1;

    sgr_move(out, row, 0);
    sgr_bg(out, t->status_bg);
    sgr_fg(out, t->title_fg);

    if (a->prompt != PROMPT_NONE) {
        const char *label = "";
        int lw;
        switch (a->prompt) {
            case PROMPT_FIND:
            label = "Find: ";
            break;
            case PROMPT_GREP:
            label = "Project search: ";
            break;
            case PROMPT_SYMBOL:
            label = "Symbol: ";
            break;
            case PROMPT_OPEN:
            label = "Open file: ";
            break;
            case PROMPT_GOTO:
            label = "Go to line: ";
            break;
            case PROMPT_PROJECT:
            label = "Open project directory: ";
            break;
            case PROMPT_NEW_PROJECT:
            label = "New project directory: ";
            break;
            case PROMPT_PROJECT_NAME:
            label = "New project folder name: ";
            break;
            case PROMPT_FORMAT:
            label = "Format: [c] current file  [a] all files  [Esc] cancel  ";
            break;
            case PROMPT_QUIT:
            label = "Unsaved changes: y=save all  n=discard  c=cancel  ";
            break;
            default:
            break;
        }
        lw = utf8_text_width(label, strlen(label));
        sgr_bold(out);
        draw_text(out, label, strlen(label), a->cols, false);
        if (a->prompt != PROMPT_QUIT) {
            int remaining = a->cols - lw;
            int used;
            if (remaining > 0)
            draw_text(out, a->prompt_text, (size_t)a->prompt_len,
            remaining, false);
            used = lw + utf8_text_width(a->prompt_text,
            (size_t)a->prompt_len);
            if (used < a->cols)
            draw_spaces(out, a->cols - used);
            a->cursor_x = lw + utf8_text_width(a->prompt_text,
            (size_t)a->prompt_cursor);
            if (a->cursor_x >= a->cols)
            a->cursor_x = a->cols - 1;
            a->cursor_y = row;
            a->show_cursor = true;
        }
        sgr_reset(out);
        return;
    }

    {
        char info[256];
        char fn[128];
        Buffer *b = app_buffer(a);
        int info_w;
        int left_w;
        int line = 1;
        int col = 1;

        if (b) {
            line = buf_line_of_offset(b, (size_t)b->cursor) + 1;
            col = buf_visual_col(b, (size_t)b->cursor) + 1;
        }
        current_function(a, fn, sizeof(fn));
        if (b && fn[0])
        snprintf(info, sizeof(info), "Ln %d, Col %d  %s  fn:%s ",
        line, col, buf_is_dirty(b) ? "modified" : "saved", fn);
        else if (b)
        snprintf(info, sizeof(info), "Ln %d, Col %d  %s ",
        line, col, buf_is_dirty(b) ? "modified" : "saved");
        else
        snprintf(info, sizeof(info), " no file ");

        info_w = utf8_text_width(info, strlen(info));
        if (info_w > a->cols / 2)
        info_w = a->cols / 2;
        left_w = a->cols - info_w;
        if (left_w < 0)
        left_w = 0;
        cell(out, a->status, left_w, t->status_bg, t->title_fg, true);
        cell(out, info, info_w, t->panel_alt, t->fg, false);
    }

    if (!a->help && a->focus == FOCUS_EDITOR && app_buffer(a)) {
        Buffer *b = app_buffer(a);
        int line;
        int vcol;
        int first;
        int y;
        int x;

        buffer_folds_ensure(b);
        line = buf_line_of_offset(b, (size_t)b->cursor);
        vcol = buf_visual_col(b, (size_t)b->cursor);
        first = buffer_visible_line_at(b, b->scroll_line, 0);
        y = a->content_top + buffer_visible_index(b, line) -
        buffer_visible_index(b, first);
        x = a->lw + 1 + a->gutter_w + 5 + vcol - b->scroll_col;
        if (y >= a->content_top && y < a->content_top + a->ed_h &&
        x >= a->lw + 1 + a->gutter_w + 5 &&
        x < a->lw + 1 + a->cw)
        {
            a->cursor_y = y;
            a->cursor_x = x;
            a->show_cursor = true;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Centered New Project name prompt                                    */
/* ------------------------------------------------------------------ */

static void draw_project_name_prompt(App *a, Str *out)
{
    int boxw = SI_MIN(66, a->cols - 4);
    int boxh = 9;
    int x = (a->cols - boxw) / 2;
    int y = (a->rows - boxh) / 2;
    int content = boxw - 4;
    char parent[512];
    char line[600];
    int input_cols;
    int cursor_col;

    if (boxw < 48 || boxh >= a->rows)
    return;

    path_shorten(a->pending_parent[0] ? a->pending_parent : "",
    SI_MAX(10, content - 9), parent, sizeof(parent));
    input_cols = (int)utf8_text_width(a->prompt_text,
    (size_t)a->prompt_len);
    cursor_col = (int)utf8_text_width(a->prompt_text,
    (size_t)a->prompt_cursor);

    draw_window_frame(a, out, x, y, boxw, boxh, "NEW PROJECT", true);
    snprintf(line, sizeof(line), "Parent: %s", parent);
    dialog_text_row(a, out, x + 2, y + 3, content, line, a->theme.fg);
    dialog_text_row(a, out, x + 2, y + 4, content, "Project folder name:",
    a->theme.dim);
    sgr_move(out, y + 5, x + 2);
    sgr_bg(out, a->theme.panel);
    sgr_fg(out, a->theme.fg);
    sgr_bold(out);
    str_puts(out, "> ");
    {
        int used = 2 + input_cols;
        draw_text(out, a->prompt_text, (size_t)a->prompt_len,
        content - 2, false);
        if (used < content)
        draw_spaces(out, content - used);
    }
    sgr_reset(out);
    a->cursor_x = x + 4 + cursor_col;
    a->cursor_y = y + 5;
    if (a->cursor_x > x + boxw - 2)
    a->cursor_x = x + boxw - 2;
    a->show_cursor = true;
    dialog_text_row(a, out, x + 2, y + 7, content,
    "Enter: create    Esc: cancel", a->theme.dim);
}

/* ------------------------------------------------------------------ */
/* Prominent modal prompts                                             */
/* ------------------------------------------------------------------ */

static void draw_input_modal(App *a, Str *out, const char *title,
const char *message, const char *hint)
{
    int boxw = SI_MIN(64, a->cols - 4);
    int boxh = 7;
    int x = (a->cols - boxw) / 2;
    int y = (a->rows - boxh) / 2;
    int content = boxw - 4;
    int cursor_col;

    if (boxw < 40 || boxh >= a->rows)
    return;
    cursor_col = (int)utf8_text_width(a->prompt_text,
    (size_t)a->prompt_cursor);

    draw_window_frame(a, out, x, y, boxw, boxh, title, true);
    dialog_text_row(a, out, x + 2, y + 2, content, message, a->theme.fg);
    sgr_move(out, y + 3, x + 2);
    sgr_bg(out, a->theme.panel);
    sgr_fg(out, a->theme.fg);
    sgr_bold(out);
    str_puts(out, "> ");
    {
        int used = 2 + draw_text(out, a->prompt_text,
        (size_t)a->prompt_len, content - 2, false);
        if (used < content)
        draw_spaces(out, content - used);
    }
    sgr_reset(out);
    a->cursor_x = x + 2 + 2 + cursor_col;
    a->cursor_y = y + 3;
    if (a->cursor_x > x + boxw - 2)
    a->cursor_x = x + boxw - 2;
    a->show_cursor = true;
    dialog_text_row(a, out, x + 2, y + 4, content, hint, a->theme.dim);
}

static void dialog_text_row(App *a, Str *out, int x, int y, int w,
const char *text, int fg)
{
    sgr_move(out, y, x);
    sgr_bg(out, a->theme.face);
    sgr_fg(out, fg);
    draw_text(out, text, strlen(text), w, true);
    sgr_reset(out);
}

static void draw_quit_modal(App *a, Str *out)
{
    int boxw = SI_MIN(70, a->cols - 4);
    int boxh = 12;
    int x = (a->cols - boxw) / 2;
    int y = (a->rows - boxh) / 2;
    int i;
    int dirty = 0;
    int shown = 0;
    char list[512];
    char msg[128];
    list[0] = '\0';
    for (i = 0; i < a->nbuf; i++) {
        Buffer *b = a->bufs[i];
        if (!b || !buf_is_dirty(b))
        continue;
        dirty++;
        if (shown < 2) {
            size_t used = strlen(list);
            snprintf(list + used, sizeof(list) - used, "%s%s",
            used ? ", " : "", b->name ? b->name : "?");
            shown++;
        }
    }
    if (dirty > shown) {
        size_t used = strlen(list);
        snprintf(list + used, sizeof(list) - used, " ...");
    }
    snprintf(msg, sizeof(msg), "%d file%s %s unsaved changes:",
    dirty, dirty == 1 ? "" : "s",
    dirty == 1 ? "has" : "have");
    if (boxw < 44 || boxh >= a->rows)
    return;

    draw_window_frame(a, out, x, y, boxw, boxh, "UNSAVED CHANGES", true);
    dialog_text_row(a, out, x + 2, y + 2, boxw - 4, msg, a->theme.fg);
    dialog_text_row(a, out, x + 2, y + 3, boxw - 4, list, a->theme.dim);
    dialog_text_row(a, out, x + 2, y + 9, boxw - 4,
    "Y save all   N discard   C cancel", a->theme.dim);
    for (i = 0; i < 3; i++) {
        int bx;
        int by;
        int bw;
        int bh;
        bool pressed;
        if (!app_prompt_button_rect(a, i, &bx, &by, &bw, &bh))
        continue;
        pressed = a->press_kind == PRESS_PROMPT_BUTTON &&
        a->press_inside && a->press_arg == i;
        draw_button(out, a, bx, by, bw, bh,
        app_prompt_button_label(a, i), pressed);
    }
    a->show_cursor = false;
}

static void draw_format_modal(App *a, Str *out)
{
    int boxw = SI_MIN(64, a->cols - 4);
    int boxh = 10;
    int x = (a->cols - boxw) / 2;
    int y = (a->rows - boxh) / 2;
    int i;
    if (boxw < 40 || boxh >= a->rows)
    return;
    draw_window_frame(a, out, x, y, boxw, boxh, "FORMAT CODE", true);
    dialog_text_row(a, out, x + 2, y + 2, boxw - 4,
    "Choose formatting scope:", a->theme.fg);
    dialog_text_row(a, out, x + 2, y + 8, boxw - 4,
    "C current file   A all files   Esc cancel",
    a->theme.dim);
    for (i = 0; i < 3; i++) {
        int bx;
        int by;
        int bw;
        int bh;
        bool pressed;
        if (!app_prompt_button_rect(a, i, &bx, &by, &bw, &bh))
        continue;
        pressed = a->press_kind == PRESS_PROMPT_BUTTON &&
        a->press_inside && a->press_arg == i;
        draw_button(out, a, bx, by, bw, bh,
        app_prompt_button_label(a, i), pressed);
    }
    a->show_cursor = false;
}

static void draw_search_prompt(App *a, Str *out)
{
    const char *title;
    const char *hint;
    int boxw = SI_MIN(72, a->cols - 4);
    int boxh = 5;
    int x = (a->cols - boxw) / 2;
    int y = 1;
    int content = boxw - 4;
    int cursor_col;

    switch (a->prompt) {
        case PROMPT_GREP:
        title = "PROJECT TEXT SEARCH";
        hint = "Enter: search     Esc: cancel";
        break;
        case PROMPT_SYMBOL:
        title = "PROJECT SYMBOL SEARCH";
        hint = "Up/Down: select   Enter: jump   Esc: cancel";
        break;
        default:
        title = "FIND IN FILE";
        hint = "Enter: find next     Esc: close";
        break;
    }
    if (boxw < 44 || y + boxh > a->rows)
    return;
    cursor_col = (int)utf8_text_width(a->prompt_text,
    (size_t)a->prompt_cursor);
    draw_window_frame(a, out, x, y, boxw, boxh, title, true);
    sgr_move(out, y + 2, x + 2);
    sgr_bg(out, a->theme.panel);
    sgr_fg(out, a->theme.fg);
    sgr_bold(out);
    str_puts(out, "> ");
    {
        int used = 2 + draw_text(out, a->prompt_text,
        (size_t)a->prompt_len, content - 2, false);
        if (used < content)
        draw_spaces(out, content - used);
    }
    sgr_reset(out);
    a->cursor_x = x + 4 + cursor_col;
    a->cursor_y = y + 2;
    if (a->cursor_x > x + boxw - 2)
    a->cursor_x = x + boxw - 2;
    a->show_cursor = true;
    dialog_text_row(a, out, x + 2, y + 3, content, hint, a->theme.dim);
}

static void draw_prompt_modal(App *a, Str *out)
{
    char msg[160];
    if (a->prompt == PROMPT_GOTO) {
        Buffer *b = app_buffer(a);
        int count = b ? (int)buf_line_count(b) : 1;
        if (count < 1)
        count = 1;
        snprintf(msg, sizeof(msg), "Enter a line from 1 to %d (digits only)",
        count);
        draw_input_modal(a, out, "GO TO LINE", msg,
        "Enter: jump     Esc: cancel");
    } else if (a->prompt == PROMPT_QUIT)
    {
        draw_quit_modal(a, out);
    } else if (a->prompt == PROMPT_FORMAT)
    {
        draw_format_modal(a, out);
    } else if (a->prompt == PROMPT_OPEN)
    {
        draw_input_modal(a, out, "OPEN FILE", "Enter a file path",
        "Enter: open     Esc: cancel");
    } else if (a->prompt == PROMPT_PROJECT)
    {
        draw_input_modal(a, out, "OPEN PROJECT", "Enter project directory",
        "Enter: open     Esc: cancel");
    } else if (a->prompt == PROMPT_NEW_PROJECT)
    {
        draw_input_modal(a, out, "NEW PROJECT", "Enter parent directory",
        "Enter: continue     Esc: cancel");
    }
}

/* ------------------------------------------------------------------ */
/* Relation-table build / confirmation modal                           */
/* ------------------------------------------------------------------ */

static void draw_relation_modal(App *a, Str *out)
{
    int boxw = SI_MIN(68, a->cols - 4);
    int boxh = 12;
    int x = (a->cols - boxw) / 2;
    int y = (a->rows - boxh) / 2;
    int content = boxw - 4;
    const char *title = a->relation_building
    ? "BUILDING RELATION TABLES"
    : "RELATION TABLES READY";

    if (boxw < 40 || boxh >= a->rows)
    return;
    draw_window_frame(a, out, x, y, boxw, boxh, title, true);
    {
        char line[256];
        snprintf(line, sizeof(line), "files: %lu    symbols: %lu",
        (unsigned long)a->relation_files,
        (unsigned long)a->relation_symbols);
        dialog_text_row(a, out, x + 2, y + 3, content, line, a->theme.fg);
    }
    if (a->relation_building) {
        dialog_text_row(a, out, x + 2, y + 6, content,
        "Scanning all files and building edges...",
        a->theme.dim);
    } else {
        char line[256];
        snprintf(line, sizeof(line),
        "call edges: %lu    variable uses: %lu",
        (unsigned long)a->relation_edges,
        (unsigned long)a->relation_vars);
        dialog_text_row(a, out, x + 2, y + 4, content, line, a->theme.fg);
        dialog_text_row(a, out, x + 2, y + 7, content,
        "Enter / Esc / mouse click: OK", a->theme.dim);
        draw_button(out, a, x + (boxw - 10) / 2, y + 8, 10, 3, "OK",
        false);
    }
    a->show_cursor = false;
}

/* ------------------------------------------------------------------ */
/* Large-project relation notice                                       */
/* ------------------------------------------------------------------ */

static void draw_large_project_prompt(App *a, Str *out)
{
    int boxw = SI_MIN(72, a->cols - 4);
    int boxh = 10;
    int x = (a->cols - boxw) / 2;
    int y = (a->rows - boxh) / 2;
    int content = boxw - 4;
    char line[256];

    if (boxw < 48 || boxh >= a->rows)
    return;
    draw_window_frame(a, out, x, y, boxw, boxh, "LARGE PROJECT", true);
    snprintf(line, sizeof(line), "files: %lu    depth: %d",
    (unsigned long)a->project.file_count, a->project.scan_depth);
    dialog_text_row(a, out, x + 2, y + 3, content, line, a->theme.fg);
    dialog_text_row(a, out, x + 2, y + 4, content,
    "Relation tables were not built at startup.",
    a->theme.fg);
    dialog_text_row(a, out, x + 2, y + 5, content,
    "This keeps opening a very large tree responsive.",
    a->theme.dim);
    dialog_text_row(a, out, x + 2, y + 7, content,
    "Enter: build now   Esc: browse without it",
    a->theme.fg);
    dialog_text_row(a, out, x + 2, y + 8, content,
    "Project > Build Relations (or Ctrl+R) builds later",
    a->theme.dim);
    a->show_cursor = false;
}

/* ------------------------------------------------------------------ */
/* Recent project picker overlay                                       */
/* ------------------------------------------------------------------ */

static void draw_project_picker(App *a, Str *out)
{
    int boxw = SI_MIN(APP_PROJECT_PICKER_MAX_W, a->cols - 4);
    int boxh = SI_MIN(APP_PROJECT_PICKER_MAX_H, a->rows - 4);
    int x = (a->cols - boxw) / 2;
    int y = (a->rows - boxh) / 2;
    int content = boxw - 4;
    int i;
    char title[64];

    if (!a->project_picker_active || boxw < 40 || boxh < 8)
    return;

    if (a->recent_projects.count > 0) {
        snprintf(title, sizeof(title), "OPEN PROJECT (%lu)",
        (unsigned long)a->recent_projects.count);
    } else {
        snprintf(title, sizeof(title), "OPEN PROJECT");
    }
    draw_window_frame(a, out, x, y, boxw, boxh, title, true);
    if (a->recent_projects.count > 0)
    dialog_text_row(a, out, x + 2, y + 2, content, "Recent projects",
    a->theme.dim);
    for (i = 3; i < boxh - 2; i++) {
        int idx = a->project_scroll + (i - 3);
        sgr_move(out, y + i, x + 2);
        if (idx >= 0 && (size_t)idx < a->recent_projects.count) {
            const char *path = a->recent_projects.items[idx];
            const char *base = path_basename(path);
            const char *marker = path_is_dir(path) ? "" : "! ";
            char shown[1024];
            char label[1400];
            int avail;
            bool selected = idx == a->project_sel;
            bool exists = marker[0] == '\0';

            avail = content - (int)utf8_text_width(base, strlen(base)) - 2;
            if (avail < 8)
            avail = 8;
            path_shorten(path, avail, shown, sizeof(shown));
            snprintf(label, sizeof(label), "%s%s  %s", marker, base, shown);
            sgr_bg(out, selected ? a->theme.accent_bg : a->theme.face);
            sgr_fg(out, selected ? a->theme.selection_fg
            : (exists ? a->theme.fg : a->theme.dim));
            if (selected)
            sgr_bold(out);
            draw_text(out, label, strlen(label), content, true);
        } else {
            fill_cells(out, a->theme.face, content);
        }
        sgr_reset(out);
    }
    dialog_text_row(a, out, x + 2, y + boxh - 2, content,
    "Enter open   Ctrl+O browse   Ctrl+N new   Esc close",
    a->theme.dim);
    a->show_cursor = false;
}

/* ------------------------------------------------------------------ */
/* Directory picker overlay                                            */
/* ------------------------------------------------------------------ */

static void draw_dir_picker(App *a, Str *out)
{
    int boxw = SI_MIN(76, a->cols - 4);
    int boxh = SI_MIN(24, a->rows - 4);
    int x = (a->cols - boxw) / 2;
    int y = (a->rows - boxh) / 2;
    int content = boxw - 4;
    int i;

    if (boxw < 40 || boxh < 10)
    return;
    draw_window_frame(a, out, x, y, boxw, boxh,
    a->dir_for_new
    ? "NEW PROJECT: SELECT PARENT FOLDER"
    : "OPEN PROJECT: SELECT FOLDER",
    true);
    {
        char shown[1024];
        path_shorten(a->dir_path, content, shown, sizeof(shown));
        dialog_text_row(a, out, x + 2, y + 2, content, shown,
        a->theme.dim);
    }
    dialog_text_row(a, out, x + 2, y + 3, content, "Folders",
    a->theme.dim);
    for (i = 4; i < boxh - 2; i++) {
        int idx = a->dir_scroll + (i - 4);
        int count = (int)a->dir_count + 2;
        sgr_move(out, y + i, x + 2);
        if (idx >= 0 && idx < count) {
            bool selected = idx == a->dir_sel;
            char label[1200];
            if (idx == 0)
            snprintf(label, sizeof(label), "[ Use this folder ]");
            else if (idx == 1)
            snprintf(label, sizeof(label), "..");
            else
            snprintf(label, sizeof(label), "%s/",
            a->dir_items[idx - 2]);
            sgr_bg(out, selected ? a->theme.accent_bg : a->theme.face);
            sgr_fg(out, selected ? a->theme.selection_fg : a->theme.fg);
            if (selected)
            sgr_bold(out);
            draw_text(out, label, strlen(label), content, true);
        } else {
            fill_cells(out, a->theme.face, content);
        }
        sgr_reset(out);
    }
    dialog_text_row(a, out, x + 2, y + boxh - 2, content,
    "Enter open/select   Backspace parent   Esc cancel",
    a->theme.dim);
    a->show_cursor = false;
}

/* ------------------------------------------------------------------ */
/* Right-click copy/paste menu                                        */
/* ------------------------------------------------------------------ */

static void draw_context_menu(App *a, Str *out)
{
    int w = 24;
    int h = 4;
    int x = a->context_menu_x;
    int y = a->context_menu_y;
    int content = w - 4;
    int i;
    const char *items[2] = {"Copy", "Paste"};
    bool enabled[2] = {a->context_menu_copy, a->context_menu_paste};

    if (!a->context_menu_active)
    return;
    if (x + w > a->cols - 1)
    x = a->cols - 1 - w;
    if (y + h > a->rows - 1)
    y = a->rows - 1 - h;
    if (x < 0)
    x = 0;
    if (y < 0)
    y = 0;
    for (i = 0; i < h; i++) {
        sgr_move(out, y + i, x);
        sgr_bg(out, a->theme.panel);
        sgr_fg(out, a->theme.border);
        if (i == 0 || i == h - 1) {
            int j;
            str_puts(out, i == 0 ? "\xe2\x94\x8c" : "\xe2\x94\x94");
            for (j = 0; j < w - 2; j++)
            str_puts(out, "\xe2\x94\x80");
            str_puts(out, i == 0 ? "\xe2\x94\x90" : "\xe2\x94\x98");
        } else {
            int item = i - 1;
            bool sel = item == a->context_menu_sel;
            str_puts(out, "\xe2\x94\x82");
            str_putc(out, ' ');
            sgr_bg(out, sel ? a->theme.accent_bg : a->theme.panel);
            if (enabled[item])
            sgr_fg(out, sel ? a->theme.selection_fg : a->theme.fg);
            else
            sgr_fg(out, a->theme.dim);
            if (sel)
            sgr_bold(out);
            draw_text(out, items[item], strlen(items[item]), content, true);
            sgr_reset(out);
            sgr_bg(out, a->theme.panel);
            sgr_fg(out, a->theme.border);
            str_putc(out, ' ');
            str_puts(out, "\xe2\x94\x82");
        }
        sgr_reset(out);
    }
    a->show_cursor = false;
}

/* ------------------------------------------------------------------ */
/* Main menu overlay                                                   */
/* ------------------------------------------------------------------ */

static void draw_menu(App *a, Str *out)
{
    int xs[APP_MENU_GROUPS];
    int ws[APP_MENU_GROUPS];
    int group = a->menu_group;
    int count = app_menu_group_size(group);
    int x;
    int boxw;
    int boxh = count + 2;
    int content;
    int i;

    if (!a->menu_active)
    return;
    app_menu_tab_layout(a, xs, ws);
    boxw = SI_MIN(app_menu_group_width(group), a->cols - 2);
    x = xs[group];
    if (x + boxw > a->cols - 1)
    x = a->cols - 1 - boxw;
    if (x < 0)
    x = 0;
    if (boxw < 20)
    return;
    content = boxw - 4;
    for (i = 0; i < boxh; i++) {
        sgr_move(out, 2 + i, x);
        sgr_bg(out, a->theme.panel);
        sgr_fg(out, a->theme.border);
        if (i == 0 || i == boxh - 1) {
            int j;
            str_puts(out, i == 0 ? "\xe2\x94\x8c" : "\xe2\x94\x94");
            for (j = 0; j < boxw - 2; j++)
            str_puts(out, "\xe2\x94\x80");
            str_puts(out, i == 0 ? "\xe2\x94\x90" : "\xe2\x94\x98");
        } else {
            int idx = i - 1;
            const char *label = app_menu_item_label(group, idx);
            const char *key = app_menu_item_key(group, idx);
            bool selected = idx == a->menu_sel;
            str_puts(out, "\xe2\x94\x82");
            str_putc(out, ' ');
            if (selected) {
                sgr_bg(out, a->theme.accent_bg);
                sgr_fg(out, a->theme.selection_fg);
            } else {
                sgr_bg(out, a->theme.panel);
                sgr_fg(out, a->theme.fg);
            }
            draw_text(out, label, strlen(label), content - 9, false);
            {
                int used = utf8_text_width(label, strlen(label));
                if (used < content - 9)
                draw_spaces(out, content - 9 - used);
            }
            sgr_fg(out, selected ? a->theme.selection_fg : a->theme.dim);
            draw_text(out, key, strlen(key), 9, false);
            {
                int used = utf8_text_width(key, strlen(key));
                if (used < 9)
                draw_spaces(out, 9 - used);
            }
            sgr_reset(out);
            sgr_bg(out, a->theme.panel);
            sgr_fg(out, a->theme.border);
            str_putc(out, ' ');
            str_puts(out, "\xe2\x94\x82");
        }
        sgr_reset(out);
    }
    a->show_cursor = false;
}

/* ------------------------------------------------------------------ */
/* Completion popup                                                    */
/* ------------------------------------------------------------------ */

static void draw_completion(App *a, Str *out)
{
    const Theme *t = &a->theme;
    int x;
    int y;
    int w;
    int h;
    int first;
    int rows;
    int inner;
    int i;

    if (!app_completion_geometry(a, &x, &y, &w, &h, &first, &rows))
    return;
    inner = w - 2;
    for (i = 0; i < h; i++) {
        sgr_move(out, y + i, x);
        sgr_bg(out, t->panel);
        sgr_fg(out, t->border);
        if (i == 0 || i == h - 1) {
            int j;
            str_puts(out, i == 0 ? "\xe2\x94\x8c" : "\xe2\x94\x94");
            for (j = 0; j < inner; j++)
            str_puts(out, "\xe2\x94\x80");
            str_puts(out, i == 0 ? "\xe2\x94\x90" : "\xe2\x94\x98");
            sgr_reset(out);
            continue;
        }
        {
            int idx = first + (i - 1);
            int avail = inner - 2;
            int name_w = a->comp_name_w;
            bool selected = idx >= 0 && (size_t)idx < a->comp_count &&
            idx == a->comp_sel;
            str_puts(out, "\xe2\x94\x82");
            if (selected) {
                sgr_bg(out, t->accent_bg);
                sgr_fg(out, t->selection_fg);
            } else {
                sgr_bg(out, t->panel);
                sgr_fg(out, t->fg);
            }
            str_putc(out, ' ');
            if (idx >= 0 && (size_t)idx < a->comp_count) {
                CompleteItem *it = &a->comp_items[idx];
                if (name_w > avail)
                name_w = avail;
                draw_text(out, it->name, strlen(it->name), name_w, true);
                if (a->comp_detail_w > 0 && avail > name_w) {
                    int gap = 2;
                    int detail_w;
                    if (gap > avail - name_w)
                    gap = avail - name_w;
                    draw_spaces(out, gap);
                    detail_w = avail - name_w - gap;
                    sgr_fg(out, selected ? t->selection_fg : t->dim);
                    draw_text(out, it->detail, strlen(it->detail), detail_w,
                    true);
                } else if (avail > name_w)
                {
                    draw_spaces(out, avail - name_w);
                }
            } else {
                draw_spaces(out, avail);
            }
            str_putc(out, ' ');
            sgr_reset(out);
            sgr_bg(out, t->panel);
            sgr_fg(out, t->border);
            str_puts(out, "\xe2\x94\x82");
            sgr_reset(out);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Help overlay                                                        */
/* ------------------------------------------------------------------ */

#define SI_HELP_COLS 4
#define SI_HELP_ROWS 11

static const char *const help_lines[] = {
    "F1  Help",          "F2  Outline",       "F3  Find next",
    "F4  Find prev",     "F5  Reindex",       "F6  Format",
    "F7  Files",         "F8  Highlight",     "F9  Next file",
    "F10 Back",          "F12 Definition",    "Ctrl+A Select all",
    "Ctrl+C Copy",       "Ctrl+D Delete",     "Ctrl+E End line",
    "Ctrl+F Find",       "Ctrl+F3 Flow",      "Ctrl+F4 Editor",
    "Ctrl+F5 Compile",   "Ctrl+F10 Fwd",      "Ctrl+G Goto line",
    "Ctrl+H Help",       "Ctrl+K Kill line",  "Ctrl+N New proj",
    "Ctrl+O Open proj",  "Ctrl+P Symbols",    "Ctrl+Q Quit",
    "Ctrl+R Flow/Build", "Ctrl+S Save",       "Ctrl+T Cycle focus",
    "Ctrl+U Kill start", "Ctrl+V Paste",      "Ctrl+Y Redo",
    "Ctrl+Z Undo",       "Alt/Opt+M Menu",    "Alt/Opt+R Rebuild",
    "Enter Confirm",     "Esc Cancel",        "PgUp/PgDn Scroll",
    "Tab/Shift+Tab",     "Ctrl+Alt+F Filter"
};

int app_help_line_count(void)
{
    return (int)SI_ARRAY_LEN(help_lines);
}

const char *app_help_line(int index)
{
    if (index < 0 || (size_t)index >= SI_ARRAY_LEN(help_lines))
    return "";
    return help_lines[index];
}

static void draw_help(App *a, Str *out)
{
    int max_col_w = (a->cols - 5) / SI_HELP_COLS;
    int col_w = SI_MIN(22, max_col_w);
    int boxw;
    int boxh = SI_HELP_ROWS + 4;
    int x;
    int y;
    int c;
    int r;
    int total = app_help_line_count();

    if (a->cols < 60 || a->rows < boxh + 2)
    return;
    if (col_w < 12)
    col_w = 12;
    boxw = 1 + SI_HELP_COLS * col_w + SI_HELP_COLS;
    if (boxw > a->cols - 2)
    return;
    x = (a->cols - boxw) / 2;
    y = (a->rows - boxh) / 2;

    draw_window_frame(a, out, x, y, boxw, boxh, "SI-C HELP", true);
    sgr_move(out, y + 2, x + 1);
    sgr_bg(out, a->theme.panel);
    sgr_fg(out, a->theme.border);
    for (c = 0; c < boxw - 2; c++)
    str_puts(out, "\xe2\x94\x80");
    sgr_reset(out);
    for (r = 0; r < SI_HELP_ROWS; r++) {
        sgr_move(out, y + 3 + r, x + 1);
        for (c = 0; c < SI_HELP_COLS; c++) {
            int li = r * SI_HELP_COLS + c;
            int cell = col_w - 1;
            const char *line = li < total ? help_lines[li] : "";
            sgr_bg(out, a->theme.face);
            sgr_fg(out, a->theme.fg);
            str_putc(out, ' ');
            draw_text(out, line, strlen(line), cell, true);
            if (c < SI_HELP_COLS - 1) {
                sgr_bg(out, a->theme.face);
                sgr_fg(out, a->theme.shadow);
                str_puts(out, "\xe2\x94\x82");
            }
        }
        sgr_reset(out);
    }
    a->show_cursor = false;
}

/* ------------------------------------------------------------------ */
/* Frame                                                               */
/* ------------------------------------------------------------------ */

static void draw_splash(App *a, Str *out, int row)
{
    static const char *const lines[] = {
        "SI-C  Source Insight style C/C++ browser",
        "",
        "Ctrl+O open project   Ctrl+N new project   F1 help",
        "F2 outline   Ctrl+F3 call flow   F7 project files   F12 definition",
        "Ctrl+P symbol search   Ctrl+G go to line   Ctrl+F find"
    };
    int start = a->content_height / 2 - 2;
    int li = row - start;
    sgr_bg(out, a->theme.panel);
    sgr_fg(out, li >= 0 && li < (int)SI_ARRAY_LEN(lines)
    ? (li == 0 ? a->theme.fg : a->theme.dim)
    : a->theme.dim);
    if (li >= 0 && li < (int)SI_ARRAY_LEN(lines)) {
        if (li == 0)
        sgr_bold(out);
        draw_center(out, lines[li], a->cw);
    } else {
        draw_spaces(out, a->cw);
    }
    sgr_reset(out);
}

static void draw_divider(App *a, Str *out, int width, const char *label,
bool focused)
{
    const Theme *t = &a->theme;
    int used = utf8_text_width(label, strlen(label));
    int i;
    if (used > width)
    used = width;
    sgr_bg(out, t->panel);
    sgr_fg(out, focused ? t->accent_bg : t->dim);
    if (focused)
    sgr_bold(out);
    draw_text(out, label, strlen(label), used, false);
    sgr_fg(out, focused ? t->accent_bg : t->border);
    for (i = used; i < width; i++)
    str_puts(out, "\xe2\x94\x80");
    sgr_reset(out);
}

static void draw_info_header(App *a, Str *out, const char *label,
const char *value)
{
    const Theme *t = &a->theme;
    int label_w = 16;
    bool defined = strcmp(label, "DEFINED") == 0;
    int used;
    sgr_bg(out, t->panel);
    sgr_fg(out, a->focus == FOCUS_INFO ? t->selection_fg : t->dim);
    draw_spaces(out, 1);
    draw_text(out, label, strlen(label), label_w, true);
    if (defined) {
        sgr_find_highlight_bg(out);
        sgr_find_highlight_fg(out);
    } else {
        sgr_fg(out, t->fg);
    }
    {
        int val_w = (int)utf8_text_width(value, strlen(value));
        int max_w = a->cw - label_w - 2;
        if (val_w > max_w)
        val_w = max_w;
        draw_text(out, value, strlen(value), max_w, false);
        used = 1 + label_w + val_w;
    }
    if (used < a->cw) {
        sgr_bg(out, t->panel);
        draw_spaces(out, a->cw - used);
    }
    sgr_reset(out);
}

static void draw_def_row(App *a, Str *out, int row)
{
    const Theme *t = &a->theme;
    int idx = a->defs_scroll + row;

    if (idx < 0 || (size_t)idx >= a->defs_count) {
        sgr_bg(out, t->panel);
        draw_spaces(out, a->cw);
        sgr_reset(out);
        return;
    }
    {
        Symbol *s = &a->project.syms[a->defs_items[idx]];
        bool selected = idx == a->defs_sel;
        char head[512];

        snprintf(head, sizeof(head), "%c %s:%d  %s",
        selected ? '>' : ' ',
        a->project.files[s->file_index].rel, s->line,
        s->signature ? s->signature : s->name);
        sgr_bg(out, selected ? t->accent_bg : t->panel);
        sgr_fg(out, selected ? t->selection_fg : t->fg);
        if (selected)
        sgr_bold(out);
        draw_text(out, head, strlen(head), a->cw, true);
        sgr_reset(out);
    }
}

static void draw_info(App *a, Str *out, int row)
{
    const Theme *t = &a->theme;
    Buffer *ib = a->info_buffer ? a->info_buffer : app_buffer(a);
    int line_count = ib ? (int)buf_line_count(ib) : 0;
    int list_rows;
    int preview_row;
    int code_row;
    int line;
    int digits = 1;
    int n = line_count;
    int gutter;
    int text_w;

    /* app.c keeps defs_scroll/defs_sel in range on every key path; drawing
    * only needs the shared row count so the preview starts at the same row. */
    list_rows = app_defs_list_rows(a);
    preview_row = row - list_rows;
    code_row = preview_row - 2;
    line = a->info_code_start + a->info_scroll + code_row;

    if (a->defs_active && row < list_rows) {
        draw_def_row(a, out, row);
        return;
    }
    if (a->info_valid && preview_row == 0) {
        draw_info_header(a, out, a->info_kind[0] ? a->info_kind : "SYMBOL",
        a->info_word);
        return;
    }
    if (a->info_valid && preview_row == 1) {
        draw_info_header(a, out, "DEFINED", a->info_where);
        return;
    }
    while (n >= 10) {
        n /= 10;
        digits++;
    }
    if (digits < 3)
    digits = 3;
    gutter = digits;
    text_w = a->cw - gutter - 3;
    if (!a->info_valid || !ib || a->info_code_start <= 0) {
        sgr_bg(out, t->panel);
        if (preview_row == 0) {
            sgr_fg(out, t->dim);
            draw_spaces(out, 1);
            draw_text(out, "CLICK A FUNCTION OR VARIABLE TO SEE ITS CODE",
            strlen("CLICK A FUNCTION OR VARIABLE TO SEE ITS CODE"),
            a->cw - 1, true);
        } else {
            draw_spaces(out, a->cw);
        }
        sgr_reset(out);
        return;
    }
    if (code_row < 0 || line < 1 || line > line_count ||
    line > a->info_def_end)
    {
        sgr_bg(out, t->panel);
        draw_spaces(out, a->cw);
        sgr_reset(out);
        return;
    }
    sgr_bg(out, t->panel);
    sgr_fg(out, line == a->info_def_line ? t->accent_bg : t->dim);
    {
        char num[32];
        snprintf(num, sizeof(num), "%*d", gutter, line);
        draw_text(out, num, strlen(num), gutter, true);
    }
    sgr_reset(out);
    sgr_bg(out, t->panel);
    sgr_fg(out, t->border);
    str_puts(out, " \xe2\x94\x82 ");
    sgr_reset(out);
    if (line <= a->info_def_end) {
        draw_code_range(a, out, ib, line - 1, text_w, 0, false, true,
        a->info_def_file, line == a->info_def_line, false);
    } else {
        sgr_bg(out, t->panel);
        draw_spaces(out, text_w);
        sgr_reset(out);
    }
}

static void draw_content(App *a, Str *out)
{
    int row;
    Buffer *b = app_buffer(a);
    char dlabel[160];
    bool left_active = a->focus != FOCUS_PROJECT &&
    a->focus != FOCUS_CONTEXT;
    bool right_active = a->focus != FOCUS_OUTLINE;

    a->fold_guide_active = false;
    a->fold_guide_start = 0;
    a->fold_guide_end = 0;
    a->fold_chain_active = false;
    a->fold_chain_start = 0;
    a->fold_chain_end = 0;
    if (b) {
        int cursor_line;
        int start = 0;
        int end = 0;
        bool folded = false;

        buffer_folds_ensure(b);
        cursor_line = buf_line_of_offset(b, (size_t)b->cursor);
        if (buffer_fold_containing(b, cursor_line, &start, &end, &folded) &&
            !folded)
        {
            a->fold_guide_active = true;
            a->fold_guide_start = start;
            a->fold_guide_end = end;
        }
        if (buffer_fold_chain(b, cursor_line, &start, &end)) {
            a->fold_chain_active = true;
            a->fold_chain_start = start;
            a->fold_chain_end = end;
        }
    }

    for (row = 0; row < a->content_height; row++) {
        sgr_move(out, a->content_top + row, 0);
        if (a->lw > 0) {
            draw_outline_row(a, out, row);
            sep_cell(out, a, left_active);
        } else {
            /* Maximized editor keeps a tmux-style left border. */
            sep_cell(out, a, true);
            sgr_move(out, a->content_top + row, 1);
        }

        if (row < a->top_h) {
            if (!b) {
                draw_splash(a, out, row);
            } else {
                int line = buffer_visible_line_at(b, b->scroll_line, row);
                draw_editor_row(a, out, row, line);
            }
        } else if (row == a->top_h)
        {
            if (a->defs_active)
            snprintf(dlabel, sizeof(dlabel),
            " \xe2\x86\x95 DEFINITIONS  %s (%lu) ",
            a->defs_word, (unsigned long)a->defs_count);
            else if (a->info_valid && a->info_word[0])
            snprintf(dlabel, sizeof(dlabel), " \xe2\x86\x95 CODE  %s  %s ",
            a->info_word, a->info_where);
            else
            snprintf(dlabel, sizeof(dlabel), " \xe2\x86\x95 SYMBOL INFO ");
            draw_divider(a, out, a->cw, dlabel,
            a->focus == FOCUS_EDITOR ||
            a->focus == FOCUS_INFO);
        } else {
            draw_info(a, out, row - a->top_h - 1);
        }

        if (a->rw > 0) {
            sep_cell(out, a, right_active);
            if (a->view.kind == VIEW_CONTEXT &&
            a->focus == FOCUS_CONTEXT && a->rw >= 16)
            {
                /* Expanded graph paints this whole column below. */
                sgr_bg(out, a->theme.panel);
                draw_spaces(out, a->rw);
                sgr_reset(out);
            } else if (row < a->right_top_h)
            {
                if (row == 0)
                draw_file_filter(a, out);
                else
                draw_file_row(a, out, row - 1);
            } else if (row == a->right_top_h)
            {
                if (a->view.title[0])
                snprintf(dlabel, sizeof(dlabel), " \xe2\x86\x95 %s ",
                a->view.title);
                else
                snprintf(dlabel, sizeof(dlabel), " \xe2\x86\x95 CALL FLOW ");
                draw_divider(a, out, a->rw, dlabel,
                a->focus == FOCUS_PROJECT ||
                a->focus == FOCUS_CONTEXT);
            } else if (a->view.kind == VIEW_CONTEXT && a->rw >= 16)
            {
                /* The graph renderer paints the whole pane below. */
                sgr_bg(out, a->theme.panel);
                draw_spaces(out, a->rw);
                sgr_reset(out);
            } else {
                draw_right_row(a, out, row - a->right_top_h - 1);
            }
        }
    }

    if (a->project.root && !project_relations_ready(&a->project) &&
    a->rw >= 16 &&
    !(a->view.kind == VIEW_CONTEXT && a->context_need_relations))
    {
        /* No call/var graph yet: keep the CALL FLOW pane explanatory even
        * before the user clicks a function. */
        draw_relations_missing(a, out, a->right_split_row + 1,
        a->right_bottom_h);
    }

    if (a->view.kind == VIEW_CONTEXT && a->rw >= 16) {
        if (a->focus == FOCUS_CONTEXT) {
            /* Focused CALL FLOW uses the full right column, giving the
            * tree room for several caller levels. */
            char label[160];
            sgr_move(out, a->content_top,
            a->lw + 1 + a->cw + 1);
            snprintf(label, sizeof(label), " \xe2\x86\x95 %s ",
            a->view.title[0] ? a->view.title : "CALL FLOW");
            draw_divider(a, out, a->rw, label, true);
            draw_call_flow_pane(a, out, a->content_top + 1,
            a->content_height - 1);
        } else {
            draw_call_flow_pane(a, out, a->right_split_row + 1,
            a->right_bottom_h);
        }
    }

    /* A portable splitter handle: terminals do not allow us to change the
    * OS mouse cursor shape, so draw an arrow at the hovered splitter. */
    if (a->hover_mode >= 1 && a->hover_mode <= 4) {
        int hx = a->hover_x;
        int hy = a->hover_y;
        const char *arrow = "\xe2\x86\x95";
        if (a->hover_mode == 1)
        hx = a->lw;
        else if (a->hover_mode == 2)
        hx = a->lw + 1 + a->cw;
        else if (a->hover_mode == 3)
        hy = a->split_row;
        else
        hy = a->right_split_row;
        if (a->hover_mode <= 2)
        arrow = "\xe2\x86\x94";
        if (hy >= a->content_top &&
        hy < a->content_top + a->content_height && hx >= 0 &&
        hx < a->cols)
        {
            sgr_move(out, hy, hx);
            sgr_bg(out, a->theme.accent_bg);
            sgr_fg(out, a->theme.selection_fg);
            sgr_bold(out);
            str_puts(out, arrow);
            sgr_reset(out);
        }
    }
}

/*
 * Code-area indentation guides: every enclosing scope (function, for, if,
 * while, #if, ...) draws one vertical line at its header indent.  This shows
 * all nesting levels at once without widening the gutter.
 */
static void draw_code_guides(App *a, Str *out)
{
    Buffer *b = app_buffer(a);
    const Theme *t = &a->theme;
    int base_x = a->lw + 1 + a->gutter_w + 5;
    int row;

    if (!b || a->too_small || a->has_selection)
        return;
    buffer_folds_ensure(b);
    for (row = 0; row < a->top_h; row++) {
        int line = buffer_visible_line_at(b, b->scroll_line, row);
        FoldGuide guides[32];
        size_t n;
        size_t indent_bytes;
        int indent;
        int bg;
        size_t i;

        if (line < 0 || line >= (int)buf_line_count(b))
            break;
        indent_bytes = buf_leading_indent(b, line);
        indent = buf_visual_col(b,
                                buf_line_start(b, line) + indent_bytes);
        n = buffer_fold_guides(b, line, guides, SI_ARRAY_LEN(guides));
        bg = line == buf_line_of_offset(b, (size_t)b->cursor)
        ? t->current : t->panel;
        for (i = 0; i < n; i++) {
            int col = guides[i].col;
            int x;

            if (col < 0) {
                /* Top-level scope: use the gap before the first code cell. */
                x = base_x - 1;
            } else {
                if (col >= indent || col < b->scroll_col)
                    continue;
                x = base_x + col - b->scroll_col;
            }
            if (x < base_x - 1 || x >= a->lw + 1 + a->cw)
                continue;
            sgr_move(out, a->content_top + row, x);
            sgr_bg(out, bg);
            sgr_fg(out, t->dim);
            if (guides[i].kind == FOLD_GUIDE_TOP)
                str_puts(out, "\xe2\x94\x8c");
            else if (guides[i].kind == FOLD_GUIDE_BOTTOM)
                str_puts(out, "\xe2\x94\x94");
            else
                str_puts(out, "\xe2\x94\x82");
        }
    }
    sgr_reset(out);
}

static void draw_outer_borders(App *a, Str *out)
{
    const Theme *t = &a->theme;
    int row;
    bool left_active = a->maximized || a->focus == FOCUS_OUTLINE;
    bool right_active = a->maximized ||
    a->focus == FOCUS_PROJECT ||
    a->focus == FOCUS_CONTEXT;

    if (a->too_small)
    return;
    for (row = a->content_top - 1;
    row < a->content_top + a->content_height; row++)
    {
        sgr_move(out, row, 0);
        sgr_bg(out, t->panel);
        sgr_fg(out, left_active ? t->accent_bg : t->dim);
        str_puts(out, "\xe2\x94\x82");
        sgr_move(out, row, a->cols - 1);
        sgr_bg(out, t->panel);
        sgr_fg(out, right_active ? t->accent_bg : t->dim);
        str_puts(out, "\xe2\x94\x82");
    }
    sgr_reset(out);
}

static void draw_minimized(App *a, Str *out)
{
    const Theme *t = &a->theme;
    int w = SI_MIN(54, a->cols - 4);
    int h = 7;
    int x = (a->cols - w) / 2;
    int y = (a->rows - h) / 2;
    int row;

    for (row = 0; row < a->rows; row++) {
        sgr_move(out, row, 0);
        fill_cells(out, t->bg, a->cols);
    }
    draw_title(a, out);
    if (w >= 30 && h < a->rows) {
        draw_window_frame(a, out, x, y, w, h, "SI-C - MINIMIZED", true);
        dialog_text_row(a, out, x + 2, y + 2, w - 4, "Window minimized.",
        t->fg);
        dialog_text_row(a, out, x + 2, y + 3, w - 4,
        "Click anywhere or press any key to restore.",
        t->dim);
        dialog_text_row(a, out, x + 2, y + 5, w - 4,
        "The editor and project are still open.", t->dim);
    }
    sgr_reset(out);
    a->show_cursor = false;
}

static void draw_too_small(App *a, Str *out)
{
    int row;
    char msg[128];
    for (row = 0; row < a->rows; row++) {
        sgr_move(out, row, 0);
        sgr_bg(out, a->theme.bg);
        sgr_fg(out, row == a->rows / 2 ? a->theme.fg : a->theme.dim);
        if (row == a->rows / 2) {
            snprintf(msg, sizeof(msg),
            "Terminal too small: %dx%d (need at least 60x12)",
            a->cols, a->rows);
            sgr_bold(out);
            draw_center(out, msg, a->cols);
        } else {
            draw_spaces(out, a->cols);
        }
        sgr_reset(out);
    }
    a->show_cursor = false;
}

/* ------------------------------------------------------------------ */
/* Compile output window                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    size_t start;
    size_t len;
} CompileRow;

static void compile_rows_push(CompileRow **rows, size_t *count, size_t *cap,
size_t start, size_t len)
{
    if (*count >= 200000)
    return;
    if (*count == *cap) {
        *cap = *cap ? *cap * 2 : 256;
        *rows = xrealloc(*rows, *cap * sizeof(**rows));
    }
    (*rows)[*count].start = start;
    (*rows)[*count].len = len;
    (*count)++;
}

static void compile_rows_build(const Str *log, int width,
CompileRow **rows_out, size_t *count_out)
{
    CompileRow *rows = NULL;
    size_t count = 0;
    size_t cap = 0;
    size_t pos = 0;

    if (width < 1)
    width = 1;
    if (!log || !log->data || log->len == 0) {
        compile_rows_push(&rows, &count, &cap, 0, 0);
        *rows_out = rows;
        *count_out = count;
        return;
    }
    for (;;) {
        size_t end = pos;
        size_t row_start;
        size_t i;
        int col = 0;

        while (end < log->len && log->data[end] != '\n')
        end++;
        row_start = pos;
        i = pos;
        while (i < end) {
            uint32_t cp;
            int n = utf8_decode(log->data + i, end - i, &cp);
            int w = n > 0 ? utf8_cp_width(cp) : 1;
            if (n <= 0) {
                n = 1;
                w = 1;
            }
            if (w < 0)
            w = 0;
            if (col > 0 && col + w > width) {
                compile_rows_push(&rows, &count, &cap, row_start,
                i - row_start);
                row_start = i;
                col = 0;
            }
            col += w;
            i += (size_t)n;
        }
        compile_rows_push(&rows, &count, &cap, row_start, end - row_start);
        if (end >= log->len)
        break;
        pos = end + 1;
        if (pos == log->len) {
            compile_rows_push(&rows, &count, &cap, pos, 0);
            break;
        }
    }
    *rows_out = rows;
    *count_out = count;
}

static int compile_status_color(const App *a)
{
    const Theme *t = &a->theme;
    if (a->compile_running)
    return t->syn[HL_NUMBER];
    if (a->compile_cancelled)
    return t->dim;
    if (a->compile_ok)
    return t->syn[HL_STRING];
    return t->syn[HL_GLOBAL];
}

static void draw_compile(App *a, Str *out)
{
    const Theme *t = &a->theme;
    int boxw;
    int boxh;
    int x;
    int y;
    int text_w;
    int out_rows;
    int i;
    CompileRow *rows = NULL;
    size_t count = 0;
    int max_scroll;

    if (a->cols < 30 || a->rows < 8)
    return;
    boxw = SI_MIN(110, a->cols - 4);
    boxh = SI_MIN(30, a->rows - 4);
    if (boxw < 40)
    boxw = a->cols - 2;
    if (boxh < 8)
    boxh = a->rows - 2;
    if (boxw < 20 || boxh < 6)
    return;
    x = (a->cols - boxw) / 2;
    y = (a->rows - boxh) / 2;
    text_w = boxw - 4;
    out_rows = boxh - 5;
    if (out_rows < 1)
    out_rows = 1;

    compile_rows_build(&a->compile_log, text_w, &rows, &count);
    max_scroll = count > (size_t)out_rows ? (int)(count - (size_t)out_rows)
    : 0;
    if (a->compile_follow)
    a->compile_scroll = max_scroll;
    if (a->compile_scroll < 0)
    a->compile_scroll = 0;
    if (a->compile_scroll > max_scroll)
    a->compile_scroll = max_scroll;

    a->compile_popup_x = x;
    a->compile_popup_y = y;
    a->compile_popup_w = boxw;
    a->compile_popup_h = boxh;
    a->compile_visible_rows = out_rows;

    draw_window_frame(a, out, x, y, boxw, boxh, "COMPILE PROJECT", true);
    if (boxw >= 52) {
        char tag[80];
        int used;
        snprintf(tag, sizeof(tag), "[%s]",
        a->compile_status[0] ? a->compile_status : "FAILED");
        used = utf8_text_width(tag, strlen(tag));
        sgr_move(out, y + 1, x + boxw - 2 - used - 1);
        sgr_bg(out, t->panel);
        sgr_fg(out, compile_status_color(a));
        sgr_bold(out);
        draw_text(out, tag, strlen(tag), used, false);
        sgr_reset(out);
    }
    {
        char cmd[1400];
        snprintf(cmd, sizeof(cmd), "$ %s", a->compile_cmd);
        dialog_text_row(a, out, x + 2, y + 2, text_w, cmd, t->dim);
    }
    for (i = 3; i < boxh - 2; i++) {
        int idx = a->compile_scroll + (i - 3);
        sgr_move(out, y + i, x + 2);
        sgr_bg(out, t->face);
        if (idx >= 0 && (size_t)idx < count) {
            CompileRow *r = &rows[idx];
            const char *p = a->compile_log.data
            ? a->compile_log.data + r->start
            : "";
            sgr_fg(out, t->fg);
            draw_text(out, p, r->len, text_w, true);
        } else {
            fill_cells(out, t->face, text_w);
        }
        sgr_reset(out);
    }
    {
        char foot[256];
        if (a->compile_running) {
            snprintf(foot, sizeof(foot),
            "Esc cancel   Up/Down PgUp/PgDn scroll   working...");
        } else if (a->compile_exit >= 0)
        {
            snprintf(foot, sizeof(foot),
            "Enter/Esc close   Up/Down PgUp/PgDn scroll   exit %d",
            a->compile_exit);
        } else {
            snprintf(foot, sizeof(foot),
            "Enter/Esc close   Up/Down PgUp/PgDn scroll");
        }
        dialog_text_row(a, out, x + 2, y + boxh - 2, text_w, foot, t->dim);
    }
    free(rows);
    a->show_cursor = false;
}

void app_render(App *a)
{
    Str out;
    str_init(&out);
    g_colors = a->theme.colors > 0 ? a->theme.colors : 256;
    a->show_cursor = false;

    /* Begin a synchronized terminal update and hide the cursor while the
    * frame is being painted.  Without this, the real terminal cursor is
    * visible and jumps through every sgr_move() while the frame is written. */
    str_puts(&out, "\x1b[?2026h");
    str_puts(&out, "\x1b[?25l");

    if (a->too_small) {
        draw_too_small(a, &out);
    } else if (a->minimized)
    {
        draw_minimized(a, &out);
    } else {
        sgr_move(&out, 0, 0);
        draw_title(a, &out);
        draw_menubar(a, &out);
        draw_header(a, &out);
        draw_content(a, &out);
        draw_code_guides(a, &out);
        draw_outer_borders(a, &out);
        draw_hint(a, &out);
        draw_status(a, &out);
        if (a->comp_active)
        draw_completion(a, &out);
        if (a->project_picker_active && !a->dir_active &&
        !a->menu_active &&
        a->prompt == PROMPT_NONE && !a->help &&
        !a->relation_building && !a->relation_ready_prompt &&
        !a->relations_large_prompt && !a->context_menu_active)
        {
            draw_project_picker(a, &out);
        }
        if (a->prompt == PROMPT_FIND ||
        a->prompt == PROMPT_GREP ||
        a->prompt == PROMPT_SYMBOL)
        {
            draw_search_prompt(a, &out);
        } else if (a->prompt != PROMPT_NONE &&
        a->prompt != PROMPT_PROJECT_NAME)
        {
            draw_prompt_modal(a, &out);
        }
        if (a->prompt == PROMPT_PROJECT_NAME)
        draw_project_name_prompt(a, &out);
        if (a->menu_active)
        draw_menu(a, &out);
        if (a->dir_active)
        draw_dir_picker(a, &out);
        if (a->context_menu_active)
        draw_context_menu(a, &out);
        if (a->relations_large_prompt)
        draw_large_project_prompt(a, &out);
        if (a->relation_building || a->relation_ready_prompt)
        draw_relation_modal(a, &out);
        if (a->help)
        draw_help(a, &out);
    }
    if (a->compile_active && !a->minimized)
    draw_compile(a, &out);

    {
        bool cursor_visible = a->show_cursor && !a->help &&
        !a->minimized &&
        !a->menu_active &&
        !a->dir_active && !a->relation_building &&
        !a->relation_ready_prompt &&
        !a->relations_large_prompt &&
        !a->context_menu_active &&
        !a->project_picker_active &&
        !a->compile_active;
        if (cursor_visible)
        str_printf(&out, "\x1b[%d;%dH", a->cursor_y + 1,
        a->cursor_x + 1);

        /* End synchronized update, then reveal the cursor at its cell. */
        str_puts(&out, "\x1b[?2026l");
        if (cursor_visible)
        str_puts(&out, "\x1b[?25h");
        else
        str_puts(&out, "\x1b[?25l");
    }

    term_write(out.data, out.len);
    str_free(&out);
}
