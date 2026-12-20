/*
 * Headless UI smoke test.  It drives App directly (no terminal raw mode) and
 * renders ANSI frames to stdout, so the rendering and key paths can be
 * exercised in CI.  Run:  ./ui_smoke tests/fixtures/demo > frame.ansi
 */
#include "si.h"
#include "app.h"

#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

static int failures;
static int checks;

static void check(bool cond, const char *what)
{
    checks++;
    if (!cond) {
        failures++;
        fprintf(stderr, "FAIL: %s\n", what);
    }
}

static void key(App *a, int code, const char *text)
{
    app_handle_key_event(a, code, text);
    app_layout(a);
    app_ensure_visible(a);
    if (a->focus == FOCUS_EDITOR)
        app_update_info(a);
    app_render(a);
}

static void type_text(App *a, const char *s)
{
    while (*s) {
        char one[2];
        one[0] = *s++;
        one[1] = '\0';
        key(a, KEY_CHAR, one);
    }
}

static LocalVar *find_local(App *a, const char *name)
{
    size_t i;
    for (i = 0; i < a->nlocals; i++) {
        if (strcmp(a->locals[i].name, name) == 0)
            return &a->locals[i];
    }
    return NULL;
}

static bool completion_has(App *a, const char *name)
{
    size_t i;
    for (i = 0; i < a->comp_count; i++) {
        if (strcmp(a->comp_items[i].name, name) == 0)
            return true;
    }
    return false;
}

static void move_after_anchor(App *a, const char *anchor)
{
    Buffer *b = app_buffer(a);
    BufMatch m;
    bool found = buf_find(b, anchor, 0, true, false, &m);
    check(found, anchor);
    if (!found)
        return;
    b->cursor = (int)(m.pos + strlen(anchor));
    b->goal_col = buf_visual_col(b, (size_t)b->cursor);
    buf_insert_at(b, (size_t)b->cursor, "\n", 1);
    b->cursor++;
    b->goal_col = 0;
    app_update_info(a);
    app_completion_reset(a);
}

int main(int argc, char **argv)
{
    const char *root = argc > 1 ? argv[1] : "tests/fixtures/demo";
    Project p;
    App a;
    char *err = NULL;
    Buffer *b;
    size_t len_before;
    int fi;
    int i;
#ifndef _WIN32
    char ui_state_tmpl[] = "/tmp/si-ui-state-XXXXXX";
    char *old_home = NULL;
    char *test_home = NULL;
#endif

    if (!project_load(&p, root, NULL, NULL, &err)) {
        fprintf(stderr, "project load failed: %s\n", err ? err : "?");
        free(err);
        return 1;
    }
    memset(&a, 0, sizeof(a));
    strlist_init(&a.recent_projects);
    strlist_init(&a.build_defines);
    strlist_init(&a.build_weak_defines);
    strlist_init(&a.build_undefs);
    strlist_init(&a.build_unknowns);
    state_positions_init(&a.positions);
    a.project = p;
    app_rebuild_globals(&a);
    {
        const char *ptext =
            "#ifdef GREETING\n"
            "int macro_on;\n"
            "#else\n"
            "int macro_off;\n"
            "#endif\n";
        Buffer *tb = buf_create("<macro-test>", ptext, strlen(ptext));
        HlSpan sp[32];
        int n = syntax_line_spans(&tb->syn, tb, 1, sp,
                                  (int)SI_ARRAY_LEN(sp));
        check(n > 0 && sp[0].kind != HL_INACTIVE,
              "project macros feed conditional highlighting");
        buf_free(tb);
    }
    a.active = -1;
    a.prompt = PROMPT_NONE;
    a.focus = FOCUS_EDITOR;
    app_use_theme(&a, NULL);
    check(strcmp(a.theme.name, "win95") == 0, "win95 is the default theme");
    check(a.theme.syn[HL_INACTIVE] != a.theme.syn[HL_NORMAL],
          "inactive code has its own syntax color");
    app_use_theme(&a, "dark");
    check(strcmp(a.theme.name, "dark") == 0, "dark theme remains available");
    app_render(&a);
    app_use_theme(&a, "light");
    check(strcmp(a.theme.name, "light") == 0, "light theme remains available");
    app_render(&a);
    app_use_theme(&a, "win95");
    app_layout(&a);
    app_file_filter_reset(&a);
    check(a.rows >= 20 && a.cols >= 80, "fallback terminal size");
    check(a.content_top == 3,
          "content starts below the title, menu, and pane title rows");
    check(a.content_height == a.rows - 5,
          "tmux layout keeps the hint and status rows");

    fi = project_find_file_by_rel(&a.project, "main.c");
    check(fi >= 0, "main.c in project");
    if (fi < 0)
        return 1;
#ifndef _WIN32
    old_home = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    test_home = mkdtemp(ui_state_tmpl);
    check(test_home != NULL, "ui state temp home");
    if (test_home)
        setenv("HOME", test_home, 1);
#endif
    app_open_file_index(&a, fi, 1, 0, false);
    b = app_buffer(&a);
    check(b != NULL, "buffer opened");
    check(a.outline.count > 0, "file outline populated");
    /* The cursor and mouse origin must both start at the first code cell. */
    {
        int text_x;
        int vcol = 4;

        b->scroll_line = 0;
        b->scroll_col = 0;
        b->cursor = (int)buf_line_start(b, 0) + vcol;
        b->goal_col = vcol;
        app_layout(&a);
        text_x = a.lw + 1 + a.gutter_w + 5;
        app_render(&a);
        check(a.show_cursor, "editor shows its cursor");
        check(a.cursor_x == text_x + vcol && a.cursor_y == a.content_top,
              "editor cursor sits after the typed character");
        b->cursor = (int)buf_line_start(b, 0);
        app_layout(&a);
        app_render(&a);
        app_handle_mouse_event(&a, text_x, a.content_top, 0, false);
        app_layout(&a);
        check(b->cursor == (int)buf_line_start(b, 0),
              "mouse click on the first text cell maps to column zero");
    }
    {
        BufMatch cm;
        check(buf_find(b, "int result = 0, other;", 0, true, false, &cm),
              "find multi declarator locals");
        b->cursor = (int)cm.pos;
        app_update_info(&a);
        check(find_local(&a, "result") != NULL, "local result");
        check(find_local(&a, "other") != NULL, "local other");
        check(find_local(&a, "local_p") != NULL, "local local_p");
        check(find_local(&a, "local_q") != NULL, "local local_q");
        check(buf_find(b, "node.pos.y", 0, true, false, &cm),
              "find completion return");
        b->cursor = (int)cm.pos;
        app_update_info(&a);
        check(a.info_valid && strstr(a.info_type, "CompletionNode") != NULL,
              "info resolves CompletionNode local");
    }
    /* Before relation tables exist, CALL FLOW must show Alt+R guidance. */
    {
        BufMatch hm;
        check(buf_find(b, "helper", 0, true, false, &hm),
              "find helper before relations");
        b->cursor = (int)hm.pos;
        app_show_context(&a);
        check(a.context_need_relations,
              "call flow asks for Alt+R without relations");
        app_render(&a);
    }
    {
        a.relations_pending = false;
        key(&a, 18, NULL);
        check(a.relations_pending,
              "Ctrl+R queues relations when CALL FLOW needs them");
        a.relations_pending = false;
    }
    {
        a.relations_large_prompt = true;
        a.relations_pending = false;
        key(&a, KEY_ALT_CHAR, "r");
        check(!a.relations_large_prompt,
              "large project prompt accepts Alt+R");
        check(a.relations_pending,
              "Alt+R queues the relation rebuild");
        a.relations_pending = false;
    }
    {
        a.relations_large_prompt = true;
        a.relations_pending = false;
        key(&a, KEY_ENTER, NULL);
        check(!a.relations_large_prompt,
              "large project prompt accepts Enter");
        check(a.relations_pending,
              "Enter queues the relation rebuild");
        a.relations_pending = false;
    }
    {
        a.relations_large_prompt = true;
        a.relations_pending = false;
        key(&a, KEY_ESC, NULL);
        check(!a.relations_large_prompt && !a.relations_pending,
              "Esc skips relations without queuing a build");
    }
    {
        char *rerr = NULL;
        check(project_build_relations(&a.project, NULL, NULL, &rerr),
              "UI builds relation tables");
        free(rerr);
    }
    app_render(&a);

    /* Code folding: marker click, hidden lines, and cursor skipping. */
    {
        BufMatch alt;
        BufMatch body;
        BufMatch other;
        int start_line;
        int body_line;
        int other_line;
        int fold_start = 0;
        int fold_end = 0;
        int marker_x = a.lw + 1 + a.gutter_w + 1;
        int y;
        bool folded = false;

        check(buf_find(b, "static int branch_alt", 0, true, false, &alt),
              "find first preprocessor branch function");
        check(buf_find(b, "if (callback_target(1))", 0, true, false, &body),
              "find code inside the branch function");
        start_line = buf_line_of_offset(b, alt.pos);
        body_line = buf_line_of_offset(b, body.pos);
        b->cursor = (int)buf_line_start(b, start_line);
        b->goal_col = 0;
        app_ensure_visible(&a);
        app_render(&a);
        check(buffer_fold_range(b, start_line, &fold_start, &fold_end, &folded) &&
                  !folded,
              "branch function is foldable");
        b->cursor = (int)buf_line_start(b, body_line);
        b->goal_col = 0;
        app_ensure_visible(&a);
        app_render(&a);
        check(a.fold_guide_active && a.fold_guide_end == fold_end,
              "guide line covers the enclosing block");
        b->cursor = (int)buf_line_start(b, start_line);
        b->goal_col = 0;
        app_ensure_visible(&a);
        app_render(&a);
        check(a.fold_guide_active && a.fold_guide_start == start_line,
              "guide line appears for the block header");
        check(buffer_line_visible(b, body_line),
              "branch body is visible before folding");
        y = a.content_top + buffer_visible_index(b, start_line) -
            buffer_visible_index(b, b->scroll_line);
        check(y >= a.content_top && y < a.content_top + a.top_h,
              "fold marker row is on screen");
        app_handle_mouse_event(&a, marker_x, y, 0, false);
        app_render(&a);
        check(buffer_fold_range(b, start_line, NULL, NULL, &folded) && folded,
              "clicking the gutter marker folds the block");
        check(!buffer_line_visible(b, body_line),
              "folded branch body is hidden");
        check(strstr(a.status, "Folded") != NULL,
              "folding reports the block");
        check(!a.fold_guide_active,
              "folded block does not draw the guide line");

        key(&a, KEY_DOWN, NULL);
        {
            int cursor_line = buf_line_of_offset(b, (size_t)b->cursor);
            check(cursor_line > start_line,
                  "down moves past the folded range");
            check(buffer_line_visible(b, cursor_line),
                  "cursor never lands on a hidden line");
        }

        b->cursor = (int)buf_line_start(b, start_line);
        b->goal_col = 0;
        app_ensure_visible(&a);
        app_render(&a);
        y = a.content_top + buffer_visible_index(b, start_line) -
            buffer_visible_index(b, b->scroll_line);
        app_handle_mouse_event(&a, marker_x, y, 0, false);
        app_render(&a);
        check(buffer_fold_range(b, start_line, NULL, NULL, &folded) &&
                  !folded,
              "clicking + unfolds the block");
        check(buffer_line_visible(b, body_line),
              "unfolded branch body is visible again");
        check(a.fold_guide_active && a.fold_guide_start == start_line,
              "unfolded block shows the guide line again");

        check(buf_find(b, "static int branch_main", 0, true, false, &other),
              "find second preprocessor branch function");
        other_line = buf_line_of_offset(b, other.pos);
        check(buffer_fold_range(b, other_line, NULL, NULL, &folded),
              "second #else branch is foldable too");
        check(buffer_fold_range(b, start_line, NULL, NULL, &folded),
              "first branch stays foldable after the shared close");

        /* if / else-if / else draws both the full chain and the nearest branch. */
        {
            const char *tmp = "tests/fixtures/demo/chain_tmp.c";
            const char *src =
                "int chain_demo(void)\n"
                "{\n"
                "    if (a) {\n"
                "        x();\n"
                "    } else if (b) {\n"
                "        y();\n"
                "    } else {\n"
                "        z();\n"
                "    }\n"
                "    return 0;\n"
                "}\n";
            char *werr = NULL;
            BufMatch ym;

            remove(tmp);
            check(file_write_atomic(tmp, src, strlen(src), &werr),
                  "write if-chain fixture");
            free(werr);
            app_open_path(&a, "chain_tmp.c", 1, false);
            b = app_buffer(&a);
            check(b && buf_find(b, "y();", 0, true, false, &ym),
                  "find else-if body");
            b->cursor = (int)buf_line_start(b,
                                            buf_line_of_offset(b, ym.pos));
            b->goal_col = 0;
            app_ensure_visible(&a);
            app_render(&a);
            check(a.fold_chain_active && a.fold_chain_start == 2 &&
                      a.fold_chain_end == 8,
                  "full if/else chain guide");
            check(a.fold_guide_active && a.fold_guide_start == 4 &&
                      a.fold_guide_end == 6,
                  "nearest else-if branch guide");
            remove(tmp);
        }
        app_open_file_index(&a, fi, 1, 0, false);
        b = app_buffer(&a);
    }

    /* Hovering a splitter arms the resize indicator before any drag. */
    app_handle_mouse_event(&a, a.lw, a.content_top + 4, 35, false);
    check(a.hover_mode == 1, "hover shows left/right splitter");
    app_handle_mouse_event(&a, a.lw + 3, a.split_row, 35, false);
    check(a.hover_mode == 3, "hover shows up/down splitter");
    app_handle_mouse_event(&a, a.lw + 3, a.split_row + 1, 35, false);
    check(a.hover_mode == 0, "hover clears off splitter");
    app_handle_mouse_event(&a, a.lw + a.cw + 3, a.right_split_row, 35,
                           false);
    check(a.hover_mode == 4, "hover shows call-flow splitter");
    app_render(&a);

    /* Drag the vertical/horizontal splitters. */
    {
        int old_lw = a.lw;
        int old_rw = a.rw;
        int old_top = a.top_h;
        int old_rtop = a.right_top_h;
        int rx;
        app_handle_mouse_event(&a, a.lw, a.content_top + 4, 0, false);
        app_handle_mouse_event(&a, a.lw + 4, a.content_top + 4, 32, false);
        app_handle_mouse_event(&a, a.lw + 4, a.content_top + 4, 0, true);
        check(a.lw != old_lw, "left splitter drag resizes columns");

        app_handle_mouse_event(&a, a.lw + 5, a.split_row, 0, false);
        app_handle_mouse_event(&a, a.lw + 5, a.split_row + 2, 32, false);
        app_handle_mouse_event(&a, a.lw + 5, a.split_row + 2, 0, true);
        check(a.top_h != old_top, "center splitter drag resizes rows");

        {
            int rsep = a.lw + 1 + a.cw;
            app_handle_mouse_event(&a, rsep, a.content_top + 4, 0, false);
            app_handle_mouse_event(&a, rsep - 4, a.content_top + 4, 32,
                                   false);
            app_handle_mouse_event(&a, rsep - 4, a.content_top + 4, 0, true);
            check(a.rw != old_rw, "right splitter drag resizes columns");
        }

        rx = a.lw + a.cw + 2;
        app_handle_mouse_event(&a, rx, a.right_split_row, 0, false);
        app_handle_mouse_event(&a, rx, a.right_split_row + 2, 32, false);
        app_handle_mouse_event(&a, rx, a.right_split_row + 2, 0, true);
        check(a.right_top_h != old_rtop, "right splitter drag resizes rows");
    }

    /* Clicking the left pane activates the outline. */
    app_handle_mouse_event(&a, 3, a.content_top, 0, false);
    check(a.focus == FOCUS_OUTLINE, "mouse activates outline");

    /* Right-top file list: row 0 is the filter, files start at row 1. */
    {
        int rx = a.lw + a.cw + 4;
        app_handle_mouse_event(&a, rx, a.content_top, 0, false);
        check(a.focus == FOCUS_PROJECT,
              "mouse focuses the file filter row");
        app_handle_mouse_event(&a, rx, a.content_top + 2, 0, false);
        check(a.focus == FOCUS_PROJECT, "mouse activates project files");
        app_handle_mouse_event(&a, rx, a.content_top + 2, 0, false);
        check(strcmp(app_buffer(&a)->name, "util.c") == 0,
              "second click opens second file");
        app_handle_mouse_event(&a, rx, a.content_top + 1, 0, false);
        app_handle_mouse_event(&a, rx, a.content_top + 1, 0, false);
        check(strcmp(app_buffer(&a)->name, "main.c") == 0,
              "second click opens first file");
    }

    /* PROJECT FILES fuzzy filter: typing, Backspace, Esc, Enter. */
    {
        int mi = project_find_file_by_rel(&a.project, "main.c");
        int ui = project_find_file_by_rel(&a.project, "util.c");
        int hi = project_find_file_by_rel(&a.project, "util.h");
        int rx = a.lw + a.cw + 4;

        key(&a, KEY_F7, NULL);
        check(a.focus == FOCUS_PROJECT, "filter test starts on project files");
        key(&a, KEY_CHAR, "m");
        key(&a, KEY_CHAR, "n");
        check(a.file_filter_len == 2, "typing fills the file filter");
        check(a.file_view_count == 1, "subsequence mn keeps main.c only");
        check(a.file_view[0] == mi, "subsequence matches main.c");
        check(a.file_sel == mi, "filter selects main.c");

        key(&a, KEY_ESC, NULL);
        check(a.file_filter_len == 0, "Esc clears the file filter first");
        check(a.focus == FOCUS_PROJECT,
              "first Esc stays on project files");
        check(a.file_view_count == a.project.file_count,
              "clearing restores every project file");

        key(&a, KEY_CHAR, "U");
        key(&a, KEY_CHAR, "C");
        check(a.file_view_count == 1 && a.file_view[0] == ui,
              "filter is case-insensitive and matches util.c");

        key(&a, KEY_BACKSPACE, NULL);
        check(a.file_filter_len == 1, "Backspace removes one filter char");
        check(a.file_view_count == 2, "u matches util.c and util.h");
        check(a.file_view[0] == ui && a.file_view[1] == hi,
              "filtered files keep project order");

        app_handle_mouse_event(&a, rx, a.content_top + 2, 0, false);
        check(a.file_sel == hi, "mouse maps second filtered row to util.h");
        app_handle_mouse_event(&a, rx, a.content_top + 1, 0, false);
        check(a.file_sel == ui, "mouse maps first filtered row to util.c");

        key(&a, KEY_ENTER, NULL);
        check(app_active_file_index(&a) == ui,
              "Enter opens the filtered selection");

        key(&a, KEY_F7, NULL);
        key(&a, KEY_ESC, NULL);
        check(a.file_filter_len == 0, "Esc clears the restored filter");
        key(&a, KEY_CHAR, "z");
        key(&a, KEY_CHAR, "z");
        key(&a, KEY_CHAR, "z");
        check(a.file_view_count == 0, "no match produces an empty view");
        key(&a, KEY_ENTER, NULL);
        check(strcmp(a.status, "No matching files") == 0,
              "Enter reports no matching files");
        key(&a, KEY_ESC, NULL);
        check(a.file_filter_len == 0, "Esc clears the zzz filter");
        key(&a, KEY_ESC, NULL);
        check(a.focus == FOCUS_EDITOR, "second Esc returns to editor");

        key(&a, KEY_F7, NULL);
        a.file_sel = ui;
        a.file_scroll = 1;
        key(&a, KEY_CHAR, "c");
        check(a.file_sel == mi,
              "typing restarts the filtered list at the first match");
        check(a.file_scroll == 0, "typing scrolls the file list back to top");
        key(&a, KEY_ESC, NULL);
        check(a.file_filter_len == 0, "Esc clears the c filter");
        key(&a, KEY_ESC, NULL);
        app_open_file_index(&a, mi, 1, 0, false);
    }

    /* F2 and Ctrl+F4 focus the outline/editor. */
    key(&a, KEY_F2, NULL);
    check(a.focus == FOCUS_OUTLINE, "F2 focuses outline");
    key(&a, KEY_CTRL_F4, NULL);
    check(a.focus == FOCUS_EDITOR, "Ctrl+F4 focuses editor");

    {
        BufMatch m;
        int after;
        check(buf_find(b, "return", 0, true, false, &m),
              "find return for F3/F4");
        b->cursor = (int)m.pos;
        snprintf(a.last_find, sizeof(a.last_find), "return");
        key(&a, KEY_F3, NULL);
        check(b->cursor > (int)m.pos, "F3 finds next occurrence");
        after = b->cursor;
        key(&a, KEY_F4, NULL);
        check(b->cursor < after, "F4 finds previous occurrence");
        a.last_find[0] = '\0';
        after = b->cursor;
        key(&a, KEY_F3, NULL);
        check(b->cursor == after, "F3 without previous search does nothing");
    }

    app_handle_mouse_event(&a, a.lw + 3,
                           a.content_top + a.top_h + 1, 0, false);
    check(a.focus == FOCUS_INFO, "mouse activates symbol info");
    key(&a, KEY_CTRL_F4, NULL);

    /* Bottom info pane resolves globals and locals. */
    {
        BufMatch m;
        check(buf_find(b, "global_counter", 0, true, false, &m),
              "find global");
        b->cursor = (int)m.pos;
        app_update_info(&a);
        check(a.info_valid && strstr(a.info_type, "int") != NULL,
              "global type resolved");
        check(strstr(a.info_where, "main.c:23") != NULL,
              "global location resolved");

        check(buf_find(b, "util_global++", 0, true, false, &m),
              "find external global use");
        b->cursor = (int)m.pos;
        app_update_info(&a);
        check(strstr(a.info_kind, "GLOBAL VARIABLE") != NULL,
              "external global kind");
        check(strstr(a.info_where, "util.c:3") != NULL,
              "external global definition file");
        check(a.info_buffer != NULL,
              "external global code buffer opened");
        {
            int hi = project_find_file_by_rel(&a.project, "util.h");
            int mi = project_find_file_by_rel(&a.project, "main.c");
            check(hi >= 0 && mi >= 0, "global test files indexed");
            app_open_file_index(&a, hi, 1, 0, false);
            b = app_buffer(&a);
            check(b && buf_find(b, "util_global", 0, true, false, &m),
                  "find current-file extern declaration");
            b->cursor = (int)m.pos;
            app_update_info(&a);
            check(strstr(a.info_where, "util.h:") != NULL,
                  "current file declaration wins for globals");
            app_open_file_index(&a, mi, 1, 0, false);
            b = app_buffer(&a);
        }
        {
            int ui = project_find_file_by_rel(&a.project, "util.c");
            int mi = project_find_file_by_rel(&a.project, "main.c");
            app_open_file_index(&a, ui, 1, 0, false);
            b = app_buffer(&a);
            check(b && buf_find(b, "global_counter", 0, true, false, &m),
                  "find duplicate global in util.c");
            b->cursor = (int)m.pos;
            app_update_info(&a);
            check(strstr(a.info_where, "util.c:") != NULL,
                  "duplicate global uses current file definition");
            app_open_file_index(&a, mi, 1, 0, false);
            b = app_buffer(&a);
        }
        app_render(&a);

        check(buf_find(b, "Point p", 0, true, false, &m),
              "find local declaration");
        b->cursor = (int)m.pos + 6;
        app_update_info(&a);
        check(a.info_valid && strcmp(a.info_type, "Point") == 0,
              "local type resolved");
        app_render(&a);

        check(buf_find(b, "value + 1", 0, true, false, &m),
              "find parameter use");
        b->cursor = (int)m.pos;
        app_update_info(&a);
        check(a.info_valid && strstr(a.info_type, "int") != NULL,
              "parameter type resolved");

        check(buf_find(b, "int shadow_value = 2", 0, true, false, &m),
              "find shadowing local");
        b->cursor = (int)m.pos + 4;
        app_update_info(&a);
        {
            int ln = buf_line_of_offset(b, (size_t)b->cursor) + 1;
            check(app_local_in_scope(&a, ln, "shadow_value", 12),
                  "local shadows global");
            check(strstr(a.info_type, "int") != NULL,
                  "shadowing local type");
            check(strstr(a.info_where, "main.c:28") != NULL,
                  "shadowing local location");
            app_ensure_visible(&a);
            app_render(&a);
        }
        check(buf_find(b, "int shadow_value = 1", 0, true, false, &m),
              "find shadowed global");
        {
            int ln = buf_line_of_offset(b, (size_t)m.pos) + 1;
            check(!app_local_in_scope(&a, ln, "shadow_value", 12),
                  "file-scope name is not local");
        }
    }

    /* Select "    P" on line 18 by dragging in the editor. */
    int select_y = 0;
    {
        int text_x;
        b->scroll_col = 0;
        buf_set_cursor(b, (int)buf_line_start(b, 17));
        app_ensure_visible(&a);
        /* Put line 18 two rows above the editor/CODE splitter. */
        b->scroll_line = 17 - (a.top_h - 2);
        if (b->scroll_line < 0)
            b->scroll_line = 0;
        text_x = a.lw + 1 + a.gutter_w + 5;
        select_y = a.content_top + a.top_h - 2;
        app_handle_mouse_event(&a, text_x, select_y, 0, false);
        app_handle_mouse_event(&a, text_x + 5, select_y, 32, false);
        app_handle_mouse_event(&a, text_x + 5, select_y, 0, true);
    }
    check(a.has_selection, "mouse drag creates selection");
    {
        int cx = a.lw + 1 + a.gutter_w + 5;
        int cy = select_y;
        app_handle_mouse_event(&a, cx, cy, 2, false);
        check(a.context_menu_active && a.context_menu_copy,
              "right-click shows Copy for selection");
        app_render(&a);
        app_handle_mouse_event(&a, cx + 2, cy + 1, 0, false);
        check(a.context_menu_active && a.clipboard_len == 0,
              "context menu Copy press does not execute");
        app_handle_mouse_event(&a, cx + 2, cy + 1, 0, true);
        check(!a.context_menu_active && a.clipboard_len == 5,
              "context menu Copy works on release");
    }
    app_handle_key_event(&a, 3, NULL); /* Ctrl+C */
    check(a.clipboard_len == 5, "selection copied");
    check(a.clipboard && memcmp(a.clipboard, "    P", 5) == 0,
          "clipboard content");
    {
        size_t old_len = app_buffer(&a)->len;
        free(a.clipboard);
        a.clipboard = xstrdup("Z");
        a.clipboard_len = 1;
        app_handle_key_event(&a, 22, NULL); /* Ctrl+V */
        check(app_buffer(&a)->len == old_len - 4,
              "paste replaces selection");
        check(!a.has_selection, "paste clears selection");
        app_handle_key_event(&a, 26, NULL); /* Ctrl+Z */
        check(!buf_is_dirty(app_buffer(&a)), "paste undone");
    }
    {
        size_t old_len = app_buffer(&a)->len;
        free(a.clipboard);
        a.clipboard = xstrdup("Z");
        a.clipboard_len = 1;
        app_handle_key_event(&a, KEY_RIGHT, NULL); /* clear selection */
        check(!a.has_selection, "arrow clears selection");
        app_handle_key_event(&a, 22, NULL); /* Ctrl+V */
        check(app_buffer(&a)->len == old_len + 1, "paste inserts at cursor");
        app_handle_key_event(&a, 26, NULL); /* Ctrl+Z */
        check(!buf_is_dirty(app_buffer(&a)), "paste insert undone");
    }
    {
        int cx = a.lw + 1 + a.gutter_w + 5;
        int cy = select_y;
        app_handle_mouse_event(&a, cx, cy, 2, false);
        check(a.context_menu_active && a.context_menu_paste,
              "right-click enables Paste from clipboard");
        app_render(&a);
        app_handle_key_event(&a, KEY_ESC, NULL);
        check(!a.context_menu_active, "context menu closes with Esc");
    }

    {
        BufMatch mm;
        check(buf_find(b, "p.x", 0, true, false, &mm),
              "find struct member use");
        b->cursor = (int)mm.pos + 2;
        app_update_info(&a);
        check(strcmp(a.info_kind, "STRUCT MEMBER") == 0,
              "struct member symbol info");
        check(strstr(a.info_where, "main.c:7") != NULL,
              "struct member definition location");
        check(strchr(a.info_where, '/') != NULL ||
                  strchr(a.info_where, '\\') != NULL,
              "symbol info uses a full path");
        check(a.file_sel == a.info_def_file,
              "project file list selects definition file");
        app_show_context(&a);
        check(a.view.kind == VIEW_CONTEXT &&
                  strstr(a.view.title, "CALL FLOW") != NULL,
              "struct member call flow");
        app_render(&a);
        {
            int cx = a.lw + 2;
            int cy = a.content_top + a.top_h + 1;
            app_handle_mouse_event(&a, cx, cy, 0, false);
            app_handle_mouse_event(&a, cx, cy, 0, false);
            check(a.focus == FOCUS_EDITOR,
                  "double-click SYMBOL INFO edits definition");
        }
    }
    {
        BufMatch lm;
        check(buf_find(b, "int value", 0, true, false, &lm),
              "find local variable for call flow");
        b->cursor = (int)lm.pos + 4;
        app_show_context(&a);
        check(a.view.kind == VIEW_CONTEXT &&
                  strstr(a.view.title, "value") != NULL,
              "local variable call flow built");
        app_render(&a);
    }
    {
        BufMatch m;
        check(buf_find(b, "helper", 0, true, false, &m),
              "find helper for context");
        b->cursor = (int)m.pos;
        app_update_info(&a);
        app_layout(&a);
        check(a.info_def_end - a.info_def_line >= 3,
              "function info keeps full definition range");
        {
            int keep_h = a.bottom_h;
            app_update_info(&a);
            app_layout(&a);
            check(a.bottom_h == keep_h,
                  "long definition respects user CODE pane height");
        }
        a.focus = FOCUS_EDITOR;
        app_sync_callflow(&a);
        check(a.view.kind == VIEW_CONTEXT, "context follows cursor");
        check(strstr(a.view.title, "helper") != NULL,
              "context title has symbol");
        check(a.view.count > 1, "context has caller route");
        app_render(&a); /* exercise the CALL FLOW graph renderer */
    }
    /* Type definitions preview their full declaration body. */
    {
        BufMatch m;
        int keep_rows = a.force_rows;
        int keep_cols = a.force_cols;
        check(buf_find(b, "class Thing", 0, true, false, &m),
              "find class Thing for type preview");
        b->cursor = (int)m.pos + 6; /* on "Thing" */
        app_update_info(&a);
        check(a.info_valid && strcmp(a.info_kind, "TYPE") == 0,
              "class Thing resolves as TYPE");
        check(a.info_code_start == 118 && a.info_def_end == 131,
              "type preview spans the full class definition");
        a.force_rows = 40;
        a.force_cols = 100;
        app_layout(&a);
        a.focus = FOCUS_INFO;
        key(&a, KEY_END, NULL);
        {
            int visible = SI_MAX(1, a.bottom_h - 2);
            int expected = a.info_def_end - a.info_code_start + 1 - visible;
            if (expected < 0)
                expected = 0;
            check(a.info_scroll == expected,
                  "type preview scrolls across the full definition");
        }
        a.focus = FOCUS_EDITOR;
        a.force_rows = keep_rows;
        a.force_cols = keep_cols;
        app_layout(&a);
    }
    {
        BufMatch m;
        check(buf_find(b, "CompletionAnon", 0, true, false, &m),
              "find anonymous typedef for preview");
        b->cursor = (int)m.pos + 3;
        app_update_info(&a);
        check(a.info_valid && strcmp(a.info_kind, "TYPE") == 0,
              "anonymous typedef resolves as TYPE");
        check(a.info_code_start == 53 && a.info_def_end == 55,
              "typedef preview starts at the typedef line");
    }
    {
        BufMatch m2;
        check(buf_find(b, "add(", 0, true, false, &m2),
              "find add for multi-caller graph");
        b->cursor = (int)m2.pos;
        app_show_context(&a);
        check(a.view.count > 2, "context has multiple caller nodes");
        a.focus = FOCUS_CONTEXT;
        app_render(&a); /* expanded CALL FLOW graph */
        check(a.focus == FOCUS_CONTEXT, "expanded call flow stays focused");
        {
            size_t bi;
            int clicked = 0;
            for (bi = 0; bi < a.call_box_count; bi++) {
                const CallFlowBox *box = &a.call_boxes[bi];
                const char *label = a.view.items[box->item].label;
                if (strstr(label, "main") != NULL) {
                    int cx = a.call_box_x + box->col + 2;
                    int cy = a.call_box_top + box->row -
                             a.call_box_scroll + 1;
                    app_handle_mouse_event(&a, cx, cy, 0, false);
                    clicked = 1;
                    break;
                }
            }
            check(clicked && a.focus == FOCUS_EDITOR,
                  "clicking a call-flow box jumps to call site");
        }
    }
    {
        BufMatch rm;
        size_t vi;
        bool saw_ref = false;
        bool saw_signal = false;
        check(buf_find(b, "signal(SIGINT, callback_target)", 0, true,
                       false, &rm),
              "find signal registration");
        b->cursor = (int)(rm.pos + strlen("signal(SIGINT, "));
        app_update_info(&a);
        app_show_context(&a);
        check(a.view.kind == VIEW_CONTEXT &&
                  strstr(a.view.title, "callback_target") != NULL,
              "registered callback call flow");
        for (vi = 0; vi < a.view.count; vi++) {
            const char *label = a.view.items[vi].label;
            if (strstr(label, "[ref]") != NULL)
                saw_ref = true;
            if (strstr(label, "callback_signal_demo") != NULL)
                saw_signal = true;
        }
        check(saw_ref, "call flow marks registered callback as [ref]");
        check(saw_signal, "call flow shows registering function");
        app_render(&a); /* exercise reference caller rendering */
    }
    {
        BufMatch hm;
        size_t vi;
        bool saw_ref = false;
        bool saw_table = false;
        bool found = buf_find(b, "demo_handler_alpha", 0, true, false, &hm);
        /* Skip the prototype and the table entry to reach the definition. */
        found = found && buf_find(b, "demo_handler_alpha", hm.pos + hm.len,
                                   true, false, &hm);
        found = found && buf_find(b, "demo_handler_alpha", hm.pos + hm.len,
                                   true, false, &hm);
        check(found, "find file-scope table handler definition");
        if (found) {
            b->cursor = (int)hm.pos + 3;
            app_update_info(&a);
            app_show_context(&a);
            check(a.view.kind == VIEW_CONTEXT &&
                      strstr(a.view.title, "demo_handler_alpha") != NULL,
                  "file-scope table handler call flow");
            for (vi = 0; vi < a.view.count; vi++) {
                const char *label = a.view.items[vi].label;
                if (strstr(label, "[ref]") != NULL)
                    saw_ref = true;
                if (strstr(label, "demo_table") != NULL)
                    saw_table = true;
            }
            check(saw_ref, "file-scope table edge is marked [ref]");
            check(saw_table, "file-scope table edge names the table");
            app_render(&a); /* exercise file-scope reference rendering */
        }
    }
    {
        BufMatch im;
        size_t vi;
        bool saw_indirect = false;
        bool saw_dispatch = false;
        bool found = buf_find(b, "demo_dispatch_target", 0, true, false,
                              &im);
        /* Skip the prototype and the table registration. */
        found = found && buf_find(b, "demo_dispatch_target", im.pos + im.len,
                                   true, false, &im);
        found = found && buf_find(b, "demo_dispatch_target", im.pos + im.len,
                                   true, false, &im);
        check(found, "find indirect dispatch target definition");
        if (found) {
            b->cursor = (int)im.pos + 3;
            app_update_info(&a);
            app_show_context(&a);
            check(a.view.kind == VIEW_CONTEXT &&
                      strstr(a.view.title, "demo_dispatch_target") != NULL,
                  "indirect dispatch target call flow");
            for (vi = 0; vi < a.view.count; vi++) {
                const char *label = a.view.items[vi].label;
                if (strstr(label, "[indirect]") != NULL)
                    saw_indirect = true;
                if (strstr(label, "demo_dispatch_call") != NULL)
                    saw_dispatch = true;
            }
            check(saw_indirect, "member call edge is marked [indirect]");
            check(saw_dispatch, "member call edge names the dispatcher");
            app_render(&a); /* exercise indirect caller rendering */
        }
    }

    len_before = b->len;
    check(app_help_line_count() == 41, "help has 41 entries");
    check(strcmp(app_help_line(0), "F1  Help") == 0,
          "help starts with F1");
    check(strcmp(app_help_line(2), "F3  Find next") == 0,
          "help lists F3 in order");
    check(strcmp(app_help_line(3), "F4  Find prev") == 0,
          "help lists F4 in order");
    check(strcmp(app_help_line(9), "F10 Back") == 0,
          "help first column ends with F10");
    check(strcmp(app_help_line(10), "F12 Definition") == 0,
          "help continues with F12");
    check(strcmp(app_help_line(40), "Ctrl+Alt+F Filter") == 0,
          "help lists the file filter shortcut");

    key(&a, KEY_F1, NULL);
    check(a.help, "help opened");
    app_render(&a);
    key(&a, KEY_CHAR, "x");
    check(!a.help, "help closed");
    check(b->len == len_before, "help key not inserted");

    key(&a, KEY_CTRL_F3, NULL);
    check(a.focus == FOCUS_CONTEXT, "Ctrl+F3 focuses call flow");
    key(&a, KEY_DOWN, NULL);
    key(&a, KEY_ENTER, NULL);
    check(a.focus == FOCUS_EDITOR, "call-flow enter returns to editor");

    key(&a, 16, NULL); /* Ctrl+P */
    check(a.prompt == PROMPT_SYMBOL, "symbol prompt");
    type_text(&a, "main");
    check(a.view.count >= 1, "symbol search result");
    key(&a, KEY_ENTER, NULL);
    if (a.focus == FOCUS_CONTEXT)
        key(&a, KEY_ENTER, NULL);
    check(strcmp(app_buffer(&a)->name, "main.c") == 0, "jumped to main.c");

    key(&a, KEY_F12, NULL);
    check(strcmp(app_buffer(&a)->name, "main.c") == 0, "go to definition");
    key(&a, KEY_SHIFT_F12, NULL);
    check(a.view.kind == VIEW_REFS, "references view");
    check(a.view.count >= 1, "references found");

    key(&a, KEY_ALT_CHAR, "g"); /* Alt+G: project text search */
    type_text(&a, "GREETING");
    key(&a, KEY_ENTER, NULL);
    check(a.view.kind == VIEW_TEXT, "text search view");
    check(a.view.count >= 2, "text search results");

    key(&a, 7, NULL); /* Ctrl+G: go to line */
    check(a.prompt == PROMPT_GOTO, "Ctrl+G opens line prompt");
    app_render(&a);
    check(a.show_cursor, "go-to-line prompt shows a cursor");
    type_text(&a, "x9");
    check(strcmp(a.prompt_text, "9") == 0,
          "go-to-line input accepts digits only");
    key(&a, KEY_ENTER, NULL);
    check(a.prompt == PROMPT_NONE &&
              buf_line_of_offset(app_buffer(&a),
                                 (size_t)app_buffer(&a)->cursor) + 1 == 9,
          "Ctrl+G jumps to requested line");

    key(&a, 6, NULL); /* Ctrl+F: find prompt / next */
    type_text(&a, "return");
    key(&a, KEY_ENTER, NULL);
    check(a.find_len == 6, "find highlighted");
    key(&a, 6, NULL); /* Ctrl+F again reopens the prompt */
    check(a.prompt == PROMPT_FIND && a.prompt_len == 0,
          "Ctrl+F reopens an empty find prompt");
    type_text(&a, "value");
    key(&a, KEY_ENTER, NULL);
    check(a.find_len == 5 && strcmp(a.last_find, "value") == 0,
          "second Ctrl+F searches a new keyword");
    {
        BufMatch vm;
        int line;
        int col;
        int mx;
        int my;
        check(buf_find(app_buffer(&a), "value", 0, true, false, &vm),
              "find variable for highlight");
        app_buffer(&a)->cursor = (int)vm.pos;
        line = buf_line_of_offset(app_buffer(&a),
                                  (size_t)app_buffer(&a)->cursor);
        col = buf_visual_col(app_buffer(&a),
                             (size_t)app_buffer(&a)->cursor);
        mx = a.lw + 1 + a.gutter_w + 5 + col -
             app_buffer(&a)->scroll_col;
        my = a.content_top + line - app_buffer(&a)->scroll_line;
        app_handle_mouse_event(&a, mx, my, 35, false);
    }
    key(&a, KEY_F8, NULL);
    check(a.highlight_active &&
              strcmp(a.highlight_word, "value") == 0,
          "F8 highlights word under mouse");
    app_render(&a);
    key(&a, KEY_F8, NULL);
    check(!a.highlight_active, "F8 clears variable highlight");
    {
        int line = buf_line_of_offset(app_buffer(&a),
                                      (size_t)app_buffer(&a)->cursor);
        check(line >= 0, "find line valid");
    }

    /* Wheel scrolling in the editor snaps the cursor to the target line's
     * start and suppresses the live symbol/CALL FLOW refresh. */
    {
        Buffer *wb = app_buffer(&a);
        BufMatch wm;
        int old_cursor = wb->cursor;
        int old_goal = wb->goal_col;
        int old_scroll_col = wb->scroll_col;
        int old_info_line = a.info_line;
        int start_line;
        int target_line;
        int mx;
        int my;

        check(buf_find(wb, "printf", 0, true, false, &wm),
              "find token for wheel scroll");
        wb->cursor = (int)wm.pos + 2; /* inside the identifier */
        wb->goal_col = buf_visual_col(wb, (size_t)wb->cursor);
        wb->scroll_col = 3;
        mx = a.lw + 1 + a.gutter_w + 5;
        my = a.content_top +
             buf_line_of_offset(wb, (size_t)wb->cursor) - wb->scroll_line;
        start_line = buf_line_of_offset(wb, (size_t)wm.pos);
        target_line = start_line + 3;
        if (target_line >= (int)buf_line_count(wb))
            target_line = (int)buf_line_count(wb) - 1;
        app_handle_mouse_event(&a, mx, my, 65, false); /* wheel down */
        check(buf_line_of_offset(wb, (size_t)wb->cursor) == target_line,
              "wheel scroll moves three lines");
        check(wb->cursor == (int)buf_line_start(wb, target_line),
              "wheel scroll returns cursor to line start");
        check(wb->goal_col == 0, "wheel scroll resets goal column");
        check(wb->scroll_col == 0, "wheel scroll shows the line start");
        check(a.suppress_live_info,
              "wheel scroll suppresses live symbol refresh");
        a.info_line = -7;
        a.info_word[0] = '\0';
        app_update_info(&a);
        check(a.info_line == -7, "wheel scroll skips symbol info refresh");
        a.info_line = old_info_line;
        a.suppress_live_info = false;
        wb->cursor = old_cursor;
        wb->goal_col = old_goal;
        wb->scroll_col = old_scroll_col;
    }

    type_text(&a, "// smoke");
    key(&a, KEY_ENTER, NULL);
    check(buf_is_dirty(app_buffer(&a)), "edit marks dirty");
    for (i = 0; i < 20 && buf_is_dirty(app_buffer(&a)); i++)
        key(&a, 26, NULL); /* Ctrl+Z */
    check(!buf_is_dirty(app_buffer(&a)), "undo returns to saved state");

    /* Duplicate function names: choose a definition, then jump to a call
     * site (not the caller's first line). */
    {
        Buffer *mb;
        BufMatch m;
        int chosen;
        int chosen_file;
        int chosen_line;
        int caller_line;
        int caller_file;
        size_t view_count;
        app_open_path(&a, "main.c", 1, false);
        mb = app_buffer(&a);
        check(mb && strcmp(mb->name, "main.c") == 0, "main reopened");
        check(buf_find(mb, "static int usage", 0, true, false, &m),
              "find duplicate usage definition");
        mb->cursor = (int)m.pos + 11;
        app_update_info(&a);
        check(a.defs_active && a.defs_count >= 2,
              "moving onto duplicate definitions opens candidate list");
        app_show_context(&a);
        check(a.defs_active && a.defs_count >= 2,
              "all definitions open candidate list");
        check(strstr(a.project.files[a.project.syms[a.defs_items[0]]
                                         .file_index].rel, "main.c") != NULL &&
                  strstr(a.project.files[a.project.syms[a.defs_items[1]]
                                         .file_index].rel, "util.c") != NULL,
              "candidate list starts with current-file definition");
        chosen = a.context_sym;
        chosen_file = a.project.syms[chosen].file_index;
        chosen_line = a.project.syms[chosen].line;
        check(chosen == a.defs_items[0],
              "call flow root is current-file definition");
        check(a.view.count > 1 && a.view.items[0].line == chosen_line,
              "call flow root is current-file definition");
        a.focus = FOCUS_CONTEXT;
        {
            size_t vi;
            caller_file = -1;
            caller_line = 0;
            for (vi = 1; vi < a.view.count; vi++) {
                if (a.view.items[vi].file_index >= 0) {
                    caller_file = a.view.items[vi].file_index;
                    caller_line = a.view.items[vi].line;
                    break;
                }
            }
        }
        check(caller_file >= 0, "call flow has a caller node");
        view_count = a.view.count;
        key(&a, KEY_DOWN, NULL);
        key(&a, KEY_ENTER, NULL);
        check(strcmp(app_buffer(&a)->path,
                     a.project.files[caller_file].path) == 0,
              "call-flow jump opens caller file");
        check(buf_line_of_offset(app_buffer(&a),
                                 (size_t)app_buffer(&a)->cursor) + 1 ==
                  caller_line,
              "call-flow jump lands on call site");
        check(a.view.kind == VIEW_CONTEXT && a.view.count == view_count,
              "call-flow view is kept after jump");
        (void)chosen_file;
    }
    {
        const char *tmp = "tests/fixtures/demo/choice_tmp.c";
        const char *src = "int choice_tmp(void) { return usage(1); }\n";
        char *werr = NULL;
        BufMatch um;
        memset(&um, 0, sizeof(um));
        check(file_write_atomic(tmp, src, strlen(src), &werr),
              "write definition-list fixture");
        free(werr);
        app_open_path(&a, "choice_tmp.c", 1, false);
        b = app_buffer(&a);
        check(b && buf_find(b, "usage", 0, true, false, &um),
              "find cross-file usage");
        b->cursor = (int)um.pos;
        check(app_active_file_index(&a) < 0,
              "external candidate file has no project index");
        app_update_info(&a);
        check(a.defs_active && a.defs_count >= 2,
              "multiple other-file definitions open candidate list");
        app_show_context(&a);
        check(a.info_def_file >= 0 &&
                  a.context_sym == a.defs_items[a.defs_sel],
              "first definition candidate previews info and call flow");
        {
            int expect = a.bottom_h / 2;
            if (expect < 1)
                expect = 1;
            if ((size_t)expect > a.defs_count)
                expect = (int)a.defs_count;
            check(app_defs_list_rows(&a) == expect,
                  "definition list uses half of the CODE pane");
        }
        {
            int keep_rows = a.force_rows;
            int keep_cols = a.force_cols;
            int keep_sel = a.defs_sel;
            int keep_scroll = a.defs_scroll;
            int hidden_sel = (int)a.defs_count - 1;
            int rows;
            int max_scroll;
            a.defs_sel = hidden_sel;
            a.defs_scroll = 100000;
            a.force_rows = 40;
            a.force_cols = 120;
            app_layout(&a);
            rows = app_defs_list_rows(&a);
            max_scroll = (int)a.defs_count - rows;
            if (max_scroll < 0)
                max_scroll = 0;
            check(max_scroll == 0 && a.defs_scroll == 0,
                  "layout clamps definition list scroll to zero");
            a.defs_sel = hidden_sel;
            a.defs_scroll = 0;
            a.force_rows = 10;
            a.force_cols = 50;
            app_layout(&a);
            check(a.bottom_h == 0,
                  "definition list is hidden in a small terminal");
            check(a.defs_scroll == 0 && a.defs_sel == hidden_sel,
                  "hidden definition list keeps its scroll position");
            a.focus = FOCUS_INFO;
            a.defs_sel = 0;
            key(&a, KEY_UP, NULL);
            check(a.defs_sel == 0,
                  "hidden definition list clamps negative selection");
            a.defs_sel = hidden_sel;
            key(&a, KEY_DOWN, NULL);
            check(a.defs_sel == hidden_sel,
                  "hidden definition list clamps overflowing selection");
            a.defs_sel = keep_sel;
            a.defs_scroll = keep_scroll;
            a.force_rows = keep_rows;
            a.force_cols = keep_cols;
            app_layout(&a);
        }
        {
            int before_len = (int)b->len;
            int before_line = buf_line_of_offset(b, (size_t)b->cursor);
            a.focus = FOCUS_EDITOR;
            key(&a, KEY_TAB, NULL);
            check(a.focus == FOCUS_INFO,
                  "tab focuses definition candidate list");
            check((int)b->len == before_len,
                  "tab does not insert text when candidate list is active");
            key(&a, KEY_DOWN, NULL);
            check(a.defs_sel == 1,
                  "down moves definition candidate selection");
            check(a.pending_info_sym == a.defs_items[1],
                  "candidate selection updates pending info");
            check(a.context_sym == a.defs_items[1],
                  "candidate selection updates call flow");
            key(&a, KEY_ENTER, NULL);
            check(buf_line_of_offset(b, (size_t)b->cursor) == before_line,
                  "enter only previews the selected definition");
            {
                int keep_rows = a.force_rows;
                int keep_cols = a.force_cols;
                int mx;
                int my;
                a.force_rows = 40;
                a.force_cols = 120;
                app_layout(&a);
                app_render(&a);
                key(&a, KEY_HOME, NULL);
                check(a.defs_sel == 0, "home selects first definition");
                check(a.defs_count >= 2 && app_defs_list_rows(&a) >= 2,
                      "mouse test has at least two visible candidate rows");
                mx = a.lw + 3;
                my = a.content_top + a.top_h + 2;
                a.focus = FOCUS_EDITOR;
                app_handle_mouse_event(&a, mx, my, 0, false);
                check(a.focus == FOCUS_INFO,
                      "mouse click focuses definition candidate list");
                check(a.defs_sel == 1,
                      "mouse click selects second definition candidate");
                check(a.pending_info_sym == a.defs_items[1],
                      "mouse click refreshes candidate preview");
                check(a.context_sym == a.defs_items[1],
                      "mouse click refreshes candidate call flow");
                app_handle_mouse_event(&a, mx, my, 64, false);
                check(a.defs_sel == 0,
                      "wheel moves definition candidate selection");
                check(a.pending_info_sym == a.defs_items[0],
                      "wheel refreshes candidate preview");
                check(a.context_sym == a.defs_items[0],
                      "wheel refreshes candidate call flow");
                {
                    int keep_sel = a.defs_sel;
                    a.compile_active = true;
                    a.compile_running = false;
                    a.compile_ok = true;
                    a.compile_exit = 0;
                    a.compile_follow = false;
                    a.compile_log.len = 0;
                    app_layout(&a);
                    app_render(&a);
                    key(&a, KEY_ESC, NULL);
                    check(!a.compile_active,
                          "esc closes compile window before candidate list");
                    check(a.defs_active && a.defs_sel == keep_sel,
                          "compile key does not move candidate selection");
                }
                a.force_rows = keep_rows;
                a.force_cols = keep_cols;
                app_layout(&a);
            }
            {
                int keep_rows = a.force_rows;
                int keep_cols = a.force_cols;
                a.force_rows = 40;
                a.force_cols = 65;
                app_layout(&a);
                app_show_context(&a);
                check(a.rw == 0 && a.bottom_h > 0,
                      "narrow layout hides only the context pane");
                check(a.defs_active && app_defs_list_rows(&a) >= 1,
                      "definition candidates survive a narrow terminal");
                a.force_rows = keep_rows;
                a.force_cols = keep_cols;
                app_layout(&a);
            }
            key(&a, KEY_ESC, NULL);
            check(!a.defs_active && a.focus == FOCUS_EDITOR,
                  "esc closes definition candidate list");
            app_update_info(&a);
            check(!a.defs_active,
                  "refresh after esc keeps candidate list closed");
            a.info_line = -1;
            a.info_word[0] = '\0';
            app_update_info(&a);
            check(a.defs_active && strcmp(a.defs_word, "usage") == 0,
                  "definition list reopens for stale candidate test");
            a.focus = FOCUS_INFO;
            {
                BufMatch other;
                memset(&other, 0, sizeof(other));
                check(buf_find(b, "choice_tmp", 0, true, false, &other),
                      "find replacement word for stale candidates");
                /* Move the cursor directly so the main-loop live info
                 * refresh is skipped; only the key path is simulated. */
                b->cursor = (int)other.pos;
                check(a.defs_active &&
                          strcmp(a.defs_word, "usage") == 0,
                      "stale candidate list keeps the old word");
                key(&a, KEY_DOWN, NULL);
                check(!a.defs_active ||
                          strcmp(a.defs_word, "choice_tmp") == 0,
                      "stale candidate list is dropped on selection");
                check(strcmp(a.info_word, "choice_tmp") == 0,
                      "stale candidate selection refreshes preview");
                check(a.context_sym < 0 ||
                          strcmp(a.live_context_word, "choice_tmp") == 0,
                      "stale candidate selection refreshes call flow");
            }
        }
        remove(tmp);
    }

    /* Completion: identifier candidates, accept, Esc, literals. */
    {
        int cfi = project_find_file_by_rel(&a.project, "main.c");
        check(cfi >= 0, "completion main.c");
        if (cfi >= 0) {
            const char *anchor =
                "node.pos.x = result + other + local_p.x + local_q->x;";
            char *orig;
            size_t orig_len;
            int orig_cursor;
            int orig_scroll_line;
            int orig_scroll_col;
            app_open_file_index(&a, cfi, 1, 0, false);
            b = app_buffer(&a);
            orig = xstrndup(b->data, b->len);
            orig_len = b->len;
            orig_cursor = b->cursor;
            orig_scroll_line = b->scroll_line;
            orig_scroll_col = b->scroll_col;

            move_after_anchor(&a, "thing.value = 1;");
            type_text(&a, "thing.");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "value") &&
                  completion_has(&a, "base_value") &&
                  completion_has(&a, "method") &&
                  completion_has(&a, "base_method") &&
                  completion_has(&a, "count") &&
                  completion_has(&a, "Inner") &&
                  completion_has(&a, "use_this"),
                  "C++ class members include methods, static, nested, base");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "thing.value = 1;");
            type_text(&a, "thing.method.");
            check(!a.comp_active, "method has no member chain");

            move_after_anchor(&a, "return this->value;");
            type_text(&a, "this->");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "value") &&
                  completion_has(&a, "method") &&
                  completion_has(&a, "base_value"),
                  "this-> lists current class and base members");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "return value;");
            type_text(&a, "val");
            check(a.comp_active && !a.comp_member &&
                  completion_has(&a, "value"),
                  "bare identifiers include current class data members");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "return value;");
            type_text(&a, "rea");
            check(a.comp_active && !a.comp_member &&
                  completion_has(&a, "read_value"),
                  "bare identifiers include current class methods");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "thing.value = 1;");
            type_text(&a, "Thing::");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "count") &&
                  completion_has(&a, "static_method") &&
                  completion_has(&a, "method") &&
                  completion_has(&a, "Inner") &&
                  !completion_has(&a, "value") &&
                  !completion_has(&a, "base_value"),
                  "Thing:: lists static data, methods and nested types");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "thing.value = 1;");
            type_text(&a, "Thing::Inner::");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "inner_count") &&
                  completion_has(&a, "inner_method") &&
                  !completion_has(&a, "z"),
                  "Thing::Inner:: lists nested static and method members");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "thing.value = 1;");
            type_text(&a, "demo_ns::NsThing::");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "ns_count") &&
                  completion_has(&a, "ns_method") &&
                  !completion_has(&a, "ns_value"),
                  "namespace-qualified type lists scope members");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "made.value = 2;");
            type_text(&a, "made.");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "value") &&
                  completion_has(&a, "method"),
                  "auto = Type() infers local type");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "made.value = 2;");
            type_text(&a, "ptr->");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "value"),
                  "auto* initializer infers pointee type");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "made.value = 2;");
            type_text(&a, "ref.");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "value"),
                  "auto& initializer infers referenced type");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "made.value = 2;");
            type_text(&a, "copy.");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "value"),
                  "auto copy infers source variable type");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "made2.value = 3;");
            type_text(&a, "made2.");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "value") &&
                  completion_has(&a, "method"),
                  "auto method call infers return type");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "made3->value = 4;");
            type_text(&a, "made3->");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "value"),
                  "auto pointer method call infers pointee type");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "made4.value = 5;");
            type_text(&a, "made4.");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "value") &&
                  completion_has(&a, "method"),
                  "auto free function call infers return type");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "box.item = 1;");
            type_text(&a, "box.");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "item") &&
                  completion_has(&a, "put") &&
                  completion_has(&a, "box_count"),
                  "template instantiation lists class members");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "alias.value = 2;");
            type_text(&a, "alias.");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "value") &&
                  completion_has(&a, "method"),
                  "using alias lists target class members");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, "cthing.value = 6;");
            type_text(&a, "cthing.");
            check(a.comp_active && a.comp_member &&
                  completion_has(&a, "value") &&
                  completion_has(&a, "method"),
                  "constexpr local lists class members");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, anchor);
            key(&a, KEY_ESC, NULL);
            check(a.comp_suppress, "Esc arms suppression without popup");
            type_text(&a, "r");
            check(!a.comp_active, "Esc suppresses next word");
            type_text(&a, "e");
            check(!a.comp_active, "Esc keeps suppressing the word");
            type_text(&a, " ");
            type_text(&a, "re");
            check(a.comp_active, "space clears Esc suppression");
            key(&a, KEY_ESC, NULL);

            {
                BufMatch pm;
                check(buf_find(b, "x + result", 0, true, false, &pm),
                      "find preprocessor continuation");
                b->cursor = (int)(pm.pos + strlen("x + result"));
                b->goal_col = buf_visual_col(b, (size_t)b->cursor);
                app_update_info(&a);
                type_text(&a, " re");
                check(!a.comp_active,
                      "preprocessor continuation suppresses completion");
            }

            move_after_anchor(&a, anchor);
            type_text(&a, "node.point_arr.");
            check(!a.comp_active, "array member has no chain completion");

            move_after_anchor(&a, anchor);
            type_text(&a, "local_arr.");
            check(!a.comp_active, "local array has no member completion");

            move_after_anchor(&a, anchor);
            type_text(&a, "completion_points.");
            check(!a.comp_active,
                  "global array has no member completion");

            move_after_anchor(&a, anchor);
            type_text(&a, "res");
            check(a.comp_active, "completion opens for res");
            check(a.comp_count >= 1, "completion has candidates");
            check(a.comp_items[0].group == COMPLETE_GROUP_LOCAL &&
                  strcmp(a.comp_items[0].name, "result") == 0,
                  "local result comes first");
            key(&a, KEY_TAB, NULL);
            check(!a.comp_active, "tab closes completion");
            check(b->cursor >= 6 &&
                  memcmp(b->data + b->cursor - 6, "result", 6) == 0,
                  "tab inserts result");

            move_after_anchor(&a, anchor);
            type_text(&a, "oth");
            check(a.comp_active && a.comp_count >= 1 &&
                  strcmp(a.comp_items[0].name, "other") == 0,
                  "completion finds other");
            key(&a, KEY_ENTER, NULL);
            check(!a.comp_active, "enter closes completion");

            move_after_anchor(&a, anchor);
            type_text(&a, "hel");
            check(a.comp_active && a.comp_count == 1 &&
                  strcmp(a.comp_items[0].name, "helper") == 0,
                  "unique helper still listed");
            key(&a, KEY_ENTER, NULL);

            move_after_anchor(&a, anchor);
            type_text(&a, "GRE");
            check(a.comp_active && completion_has(&a, "GREETING"),
                  "macro completion");
            key(&a, KEY_TAB, NULL);

            move_after_anchor(&a, anchor);
            type_text(&a, "completion_");
            check(a.comp_active, "project symbol completion");
            check(completion_has(&a, "completion_demo"),
                  "function completion");
            check(completion_has(&a, "completion_origin"),
                  "global completion");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, anchor);
            type_text(&a, "po");
            check(!a.comp_active, "completion is case sensitive");

            move_after_anchor(&a, anchor);
            type_text(&a, "// re");
            check(!a.comp_active, "no completion in comment");

            move_after_anchor(&a, anchor);
            type_text(&a, "\"re\"");
            check(!a.comp_active, "no completion in string");

            move_after_anchor(&a, anchor);
            type_text(&a, "re");
            check(a.comp_active, "completion before Esc");
            key(&a, KEY_ESC, NULL);
            check(!a.comp_active, "Esc closes completion");
            type_text(&a, "s");
            check(!a.comp_active, "Esc suppresses same word");
            type_text(&a, " ");
            type_text(&a, "re");
            check(a.comp_active, "space resets suppression");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, anchor);
            type_text(&a, "helper");
            check(!a.comp_active, "full unique candidate hides list");

            {
                BufMatch m;
                check(buf_find(b, "result", 0, true, false, &m),
                      "find result for mid-word accept");
                b->cursor = (int)m.pos + 3;
                b->goal_col = buf_visual_col(b, (size_t)b->cursor);
                app_update_info(&a);
                app_completion_update(&a);
                check(a.comp_active, "mid-word completion opens");
                app_completion_accept(&a);
                check(b->cursor == (int)m.pos + 6,
                      "mid-word accept moves cursor to word end");
                check(!buf_find(b, "resultult", 0, true, false, &m),
                      "mid-word accept has no duplicate suffix");
                app_update_info(&a);
            }

            move_after_anchor(&a, anchor);
            type_text(&a, "co");
            check(a.comp_active && a.comp_count >= 2, "co has candidates");
            {
                int cur = b->cursor;
                char chosen[256];
                key(&a, KEY_DOWN, NULL);
                check(a.comp_sel == 1, "down moves completion selection");
                check(b->cursor == cur, "down does not move editor cursor");
                snprintf(chosen, sizeof(chosen), "%s",
                         a.comp_items[1].name);
                key(&a, KEY_TAB, NULL);
                check(!a.comp_active, "tab accepts selected item");
                check(b->cursor >= (int)strlen(chosen) &&
                      memcmp(b->data + b->cursor - strlen(chosen), chosen,
                             strlen(chosen)) == 0,
                      "selected item inserted");
            }

            move_after_anchor(&a, anchor);
            type_text(&a, "co");
            key(&a, KEY_END, NULL);
            check(a.comp_sel == (int)a.comp_count - 1, "End selects last");
            key(&a, KEY_HOME, NULL);
            check(a.comp_sel == 0, "Home selects first");
            key(&a, KEY_PGDN, NULL);
            check(a.comp_sel > 0, "PgDn moves selection");
            key(&a, KEY_ESC, NULL);
            check(!a.comp_active, "Esc closes after navigation");

            move_after_anchor(&a, "util_global++; return add(p.x, p.y);");
            type_text(&a, "Point");
            check(!a.comp_active, "full Point hides list");
            check(a.comp_suppress, "Point suppression armed");
            check(!a.defs_active,
                  "auto definition list defers to completion");
            key(&a, KEY_F12, NULL);
            check(a.focus == FOCUS_CONTEXT && a.view.count >= 2,
                  "F12 still resolves definitions");
            key(&a, KEY_CTRL_F4, NULL);
            check(!a.comp_active, "F12 does not leave completion open");

            move_after_anchor(&a, "util_global++; return add(p.x, p.y);");
            type_text(&a, "Poin");
            check(a.comp_active, "Poin completion active");
            key(&a, KEY_TAB, NULL);
            check(!a.comp_active, "tab accepts Poin");
            check(!a.defs_active, "accepted duplicate stays non-modal");

            move_after_anchor(&a, anchor);
            type_text(&a, "re");
            check(a.comp_active, "completion before Ctrl+F");
            a.last_find[0] = '\0';
            key(&a, 6, NULL); /* Ctrl+F */
            check(!a.comp_active && a.prompt == PROMPT_FIND,
                  "Ctrl+F closes completion and opens find");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, anchor);
            type_text(&a, "re");
            check(a.comp_active, "completion before Alt+M");
            key(&a, KEY_ALT_CHAR, "m");
            check(!a.comp_active && a.menu_active,
                  "Alt+M closes completion and opens menu");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, anchor);
            type_text(&a, "node.al");
            check(a.comp_active && a.comp_count == 1 &&
                  strcmp(a.comp_items[0].name, "alpha") == 0,
                  "member prefix filters");

            move_after_anchor(&a, anchor);
            type_text(&a, "node.");
            check(a.comp_active && a.comp_member && a.comp_count == 5 &&
                  completion_has(&a, "pos") &&
                  completion_has(&a, "next") &&
                  completion_has(&a, "alpha") &&
                  completion_has(&a, "beta") &&
                  completion_has(&a, "point_arr"),
                  "node has five members");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, anchor);
            type_text(&a, "node.pos.");
            check(a.comp_active && a.comp_member && a.comp_count == 2 &&
                  completion_has(&a, "x") && completion_has(&a, "y"),
                  "chained value member list");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, anchor);
            type_text(&a, "node.next->pos.");
            check(a.comp_active && a.comp_member && a.comp_count == 2 &&
                  completion_has(&a, "x") && completion_has(&a, "y"),
                  "chained pointer member list");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, anchor);
            type_text(&a, "local_q->");
            check(a.comp_active && a.comp_member && a.comp_count == 2 &&
                  completion_has(&a, "x") && completion_has(&a, "y"),
                  "local pointer member list");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, anchor);
            type_text(&a, "unknown_value.");
            check(!a.comp_active, "unknown receiver has no members");

            move_after_anchor(&a, anchor);
            type_text(&a, "completion_arr[0].");
            check(!a.comp_active, "indexed expression has no members");

            move_after_anchor(&a,
                              "util_global++; return add(p.x, p.y);");
            type_text(&a, "p.");
            check(a.comp_active && a.comp_member, "p. opens member list");
            check(a.comp_count == 2 && completion_has(&a, "x") &&
                  completion_has(&a, "y"), "Point has x/y members");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a,
                              "util_global++; return add(p.x, p.y);");
            type_text(&a, "p.");
            check(a.comp_active, "p. reopens member list");
            key(&a, KEY_DOWN, NULL);
            key(&a, KEY_TAB, NULL);
            check(b->cursor >= 1 && b->data[b->cursor - 1] == 'y',
                  "member accept inserts y");

            move_after_anchor(&a,
                              "util_global++; return add(p.x, p.y);");
            type_text(&a, "completion_origin.");
            check(a.comp_active && a.comp_member && a.comp_count == 2,
                  "global struct member list");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a,
                              "util_global++; return add(p.x, p.y);");
            type_text(&a, "completion_world.");
            check(a.comp_active && a.comp_member && a.comp_count == 2,
                  "global typedef value member list");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a,
                              "util_global++; return add(p.x, p.y);");
            type_text(&a, "completion_ptr->");
            check(a.comp_active && a.comp_member && a.comp_count == 2,
                  "global pointer member list");
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, anchor);
            type_text(&a, "co");
            check(a.comp_active, "popup active for geometry");
            app_render(&a);
            check(a.comp_popup_w > 0 && a.comp_popup_h > 0,
                  "completion popup has geometry");
            check(a.comp_popup_y >= a.content_top,
                  "popup inside content");
            check(a.comp_popup_y + a.comp_popup_h <=
                      a.content_top + a.content_height,
                  "popup avoids hint/status");
            check(a.comp_popup_rows >= 1, "popup has visible rows");
            {
                int before = (int)a.comp_count;
                int old_rows = a.force_rows;
                int old_cols = a.force_cols;
                a.force_rows = 14;
                a.force_cols = 80;
                app_layout(&a);
                app_render(&a);
                check(a.comp_active && (int)a.comp_count == before,
                      "small screen keeps all candidates");
                check(a.comp_popup_w > 0 && a.comp_popup_rows < before,
                      "small screen scrolls instead of truncating");
                a.force_rows = old_rows;
                a.force_cols = old_cols;
                app_layout(&a);
                app_render(&a);
            }
            app_handle_mouse_event(&a, a.comp_popup_x + 2,
                                   a.comp_popup_y + 1, 35, false);
            check(a.comp_active, "mouse motion keeps completion popup");
            app_handle_mouse_event(&a, 0, 1, 65, false);
            check(!a.comp_active, "wheel outside closes completion popup");
            move_after_anchor(&a, anchor);
            type_text(&a, "co");
            app_render(&a);
            {
                int mx = a.comp_popup_x + 2;
                int my = a.comp_popup_y + 1;
                int cur = b->cursor;
                char first[256];
                snprintf(first, sizeof(first), "%s", a.comp_items[0].name);
                app_handle_mouse_event(&a, mx, my, 0, false);
                check(a.comp_active && a.comp_sel == 0,
                      "single click only selects");
                check(b->cursor == cur, "single click does not insert");
                app_handle_mouse_event(&a, mx, my, 0, false);
                check(!a.comp_active, "double click accepts");
                check(b->cursor >= (int)strlen(first) &&
                      memcmp(b->data + b->cursor - strlen(first), first,
                             strlen(first)) == 0,
                      "double click inserts selected item");
            }

            move_after_anchor(&a, anchor);
            type_text(&a, "co");
            app_render(&a);
            {
                int mx = a.comp_popup_x + 2;
                int my = a.comp_popup_y + 1;
                app_handle_mouse_event(&a, mx, my, 65, false);
                check(a.comp_active && a.comp_sel > 0,
                      "wheel moves completion selection");
            }
            key(&a, KEY_ESC, NULL);

            move_after_anchor(&a, anchor);
            type_text(&a, "co");
            app_render(&a);
            app_handle_mouse_event(&a, 0, 1, 0, false);
            check(!a.comp_active, "outside click closes popup");

            {
                int ufi = project_find_file_by_rel(&a.project, "util.c");
                check(ufi >= 0, "find util.c for static test");
                if (ufi >= 0) {
                    Buffer *ub;
                    char *uorig;
                    size_t ulen;
                    int ucur;
                    int usl;
                    int usc;
                    app_open_file_index(&a, ufi, 1, 0, false);
                    ub = app_buffer(&a);
                    uorig = xstrndup(ub->data, ub->len);
                    ulen = ub->len;
                    ucur = ub->cursor;
                    usl = ub->scroll_line;
                    usc = ub->scroll_col;
                    move_after_anchor(&a, "static UtilBox shared_point;");
                    type_text(&a, "shared_point.");
                    check(a.comp_active && a.comp_count == 1 &&
                          strcmp(a.comp_items[0].name, "w") == 0,
                          "current-file static global wins type lookup");
                    key(&a, KEY_ESC, NULL);
                    app_completion_reset(&a);
                    buf_delete_range(ub, 0, ub->len);
                    buf_insert_at(ub, 0, uorig, ulen);
                    ub->cursor = ucur;
                    ub->goal_col = buf_visual_col(ub, (size_t)ub->cursor);
                    ub->scroll_line = usl;
                    ub->scroll_col = usc;
                    ub->saved_state = ub->state_id;
                    free(uorig);
                    a.locals_buf = -1;
                    app_update_info(&a);
                    app_open_file_index(&a, cfi, 1, 0, false);
                    b = app_buffer(&a);
                }
            }

            app_completion_reset(&a);
            buf_delete_range(b, 0, b->len);
            buf_insert_at(b, 0, orig, orig_len);
            b->cursor = orig_cursor;
            b->goal_col = buf_visual_col(b, (size_t)b->cursor);
            b->scroll_line = orig_scroll_line;
            b->scroll_col = orig_scroll_col;
            b->saved_state = b->state_id;
            free(orig);
            a.locals_buf = -1;
            app_update_info(&a);
        }
    }

    /* Menu, project switching, and the ANSI formatter. */
    check(APP_MENU_GROUPS == 5, "menu has five groups");
    check(strcmp(app_menu_group_name(2), "Compile") == 0,
          "Compile menu group is present");
    check(strcmp(app_menu_item_label(2, 0), "Compile Project") == 0,
          "Compile menu has Compile Project");
    check(strcmp(app_menu_item_key(2, 0), "Ctrl+F5") == 0,
          "Compile Project shows Ctrl+F5");
    check(app_menu_group_size(2) == 1,
          "Compile menu only has Compile Project");
    check(app_menu_group_size(4) == 2 &&
              strcmp(app_menu_item_label(4, 1), "Quit") == 0,
          "Help menu keeps Quit");
    check(app_menu_group_size(0) == 5 &&
              strcmp(app_menu_item_label(0, 4), "Build Relations") == 0,
          "Project menu exposes Build Relations");
    {
        a.menu_active = true;
        a.menu_group = 0;
        a.menu_sel = 4;
        a.relations_pending = false;
        key(&a, KEY_ENTER, NULL);
        check(!a.menu_active && a.relations_pending,
              "Project > Build Relations queues the rebuild");
        a.relations_pending = false;
    }
    key(&a, KEY_ALT_CHAR, "m");
    check(a.menu_active, "Alt+M opens menu");
    app_render(&a);
    key(&a, KEY_ESC, NULL);
    check(!a.menu_active, "Esc closes menu");
    app_handle_mouse_event(&a, 1, 1, 0, false);
    check(!a.menu_active, "menu label press only shows the pressed state");
    app_handle_mouse_event(&a, 1, 1, 0, true);
    check(a.menu_active, "top-left menu label opens dropdown on release");
    app_render(&a);
    key(&a, KEY_ESC, NULL);

    /* Menu items execute on release, not on press. */
    {
        int mxs[APP_MENU_GROUPS];
        int mws[APP_MENU_GROUPS];
        app_menu_tab_layout(&a, mxs, mws);
        a.menu_active = true;
        a.menu_group = 3; /* Format */
        a.menu_sel = 0;
        app_handle_mouse_event(&a, mxs[3] + 2, 3, 0, false);
        check(a.prompt == PROMPT_NONE, "menu item press does not execute");
        app_handle_mouse_event(&a, mxs[3] + 2, 3, 0, true);
        check(a.prompt == PROMPT_FORMAT, "menu item executes on release");
    }

    /* The format dialog's Cancel button also executes on release. */
    {
        int boxw = SI_MIN(64, a.cols - 4);
        int boxh = 10;
        int bx = (a.cols - boxw) / 2;
        int by = (a.rows - boxh) / 2;
        int cancel_x = bx + 50;
        int cancel_y = by + 5;
        app_handle_mouse_event(&a, cancel_x, cancel_y, 0, false);
        check(a.prompt == PROMPT_FORMAT,
              "format Cancel press only shows the pressed state");
        app_handle_mouse_event(&a, cancel_x, cancel_y, 0, true);
        check(a.prompt == PROMPT_NONE, "format Cancel executes on release");
    }

    key(&a, 14, NULL); /* Ctrl+N */
    check(a.dir_active && a.dir_for_new, "Ctrl+N opens new-project folder picker");
    key(&a, KEY_ESC, NULL);
    key(&a, 15, NULL); /* Ctrl+O */
    check(a.dir_active && !a.dir_for_new, "Ctrl+O opens project folder picker");
    key(&a, KEY_ESC, NULL);
    /* An empty-workspace picker starts at "." and must still go up. */
    {
        char *saved_root = a.project.root;
        char *parent;

        a.project.root = NULL;
        key(&a, 15, NULL); /* Ctrl+O */
        check(a.dir_active && !a.dir_for_new,
              "Ctrl+O opens empty-workspace folder picker");
        check(a.dir_path[0] == '/', "folder picker resolves an absolute path");
        parent = path_dirname(a.dir_path);
        key(&a, KEY_DOWN, NULL);
        check(a.dir_sel == 1, "folder picker selects the parent entry");
        key(&a, KEY_ENTER, NULL);
        check(strcmp(a.dir_path, parent) == 0,
              "parent entry navigates to the previous directory");
        free(parent);
        key(&a, KEY_ESC, NULL);
        a.project.root = saved_root;
    }
    key(&a, KEY_F6, NULL);
    check(a.prompt == PROMPT_FORMAT, "F6 format code");
    key(&a, KEY_ESC, NULL);
    key(&a, 8, NULL); /* Ctrl+H */
    check(a.help, "Ctrl+H help");
    key(&a, KEY_ESC, NULL);
    a.focus = FOCUS_EDITOR;
    key(&a, KEY_CTRL_ALT_F, NULL);
    check(a.focus == FOCUS_PROJECT,
          "Ctrl+Alt+F focuses the file filter");
    key(&a, KEY_F7, NULL);
    check(a.focus == FOCUS_PROJECT, "F7 focuses project files");
    {
        Buffer *ab = app_buffer(&a);
        size_t full_len = ab->len;
        key(&a, 1, NULL); /* Ctrl+A */
        check(a.focus == FOCUS_EDITOR, "Ctrl+A focuses editor");
        check(a.has_selection && a.sel_buf == a.active &&
              a.sel_anchor == 0 && a.sel_cursor == (int)full_len,
              "Ctrl+A selects all");
        check(strstr(a.status, "Selected whole file") != NULL,
              "select all status message");
        app_render(&a); /* full-selection background across the editor */
        key(&a, 3, NULL); /* Ctrl+C */
        check(a.clipboard_len == full_len, "select all copies whole file");
        check(a.clipboard &&
              memcmp(a.clipboard, ab->data, full_len) == 0,
              "clipboard holds whole file");
    }

    key(&a, KEY_ALT_CHAR, "m");
    key(&a, KEY_ENTER, NULL); /* Open Project Directory... */
    check(a.dir_active && !a.dir_for_new, "menu opens project folder picker");
    key(&a, KEY_ENTER, NULL); /* [ Use this folder ] */
    check(!a.dir_active && app_buffer(&a) != NULL,
          "project reloaded from menu");
    {
        Buffer *hb = app_buffer(&a);
        free(a.home.path);
        a.home.path = xstrdup(hb->path);
        a.home.cursor = hb->cursor;
        a.home.scroll_line = hb->scroll_line;
        a.home.scroll_col = hb->scroll_col;
        a.home_valid = true;
        app_open_path(&a, "util.c", 1, true);
        check(strcmp(app_buffer(&a)->name, "util.c") == 0,
              "navigated away from home");
        key(&a, KEY_F10, NULL);
        check(strcmp(app_buffer(&a)->name, "main.c") == 0,
              "F10 goes back");
        key(&a, KEY_CTRL_F10, NULL);
        check(strcmp(app_buffer(&a)->name, "util.c") == 0,
              "Ctrl+F10 goes forward");
        key(&a, KEY_CTRL_F10, NULL);
        check(strcmp(app_buffer(&a)->name, "main.c") == 0,
              "forward falls back to first location");
    }

    key(&a, KEY_ALT_CHAR, "m");
    key(&a, KEY_DOWN, NULL);
    key(&a, KEY_ENTER, NULL); /* New Project... */
    check(a.dir_active && a.dir_for_new,
          "menu opens new-project folder picker");
    key(&a, KEY_ESC, NULL);

    {
        char tmp[1024];
        static const char ugly[] =
            "#define M(x) do { \\\n"
            "    x; \\\n"
            "} while (0)\n"
            "int f()\n"
            "{\n"
            "if(1){\n"
            "return 1;\n"
            "}\n"
            "}\n";
        char *werr = NULL;
        Buffer *fb;
        snprintf(tmp, sizeof(tmp), "%s/fmt_tmp.c",
                 a.project.root ? a.project.root : ".");
        check(file_write_atomic(tmp, ugly, sizeof(ugly) - 1, &werr),
              "write format fixture");
        free(werr);
        app_open_path(&a, tmp, 1, false);
        fb = app_buffer(&a);
        check(fb != NULL, "open format fixture");
        key(&a, KEY_F6, NULL);
        check(a.prompt == PROMPT_FORMAT, "F6 opens format choice");
        key(&a, KEY_CHAR, "c");
        check(strstr(fb->data, "    if(1){") != NULL,
              "formatter indents nested block");
        check(strstr(fb->data, "#define M(x)") != NULL,
              "formatter preserves macro line");
        key(&a, 19, NULL); /* Ctrl+S: make the buffer clean */
        check(!buf_is_dirty(fb), "formatted buffer saved");
        remove(tmp);
    }

    /* Compile window: the fixture mixes C and C++ syntax, so cc reports
     * errors; this exercises the real child process and output capture. */
    key(&a, KEY_CTRL_F5, NULL);
    check(a.compile_active, "Ctrl+F5 opens compile window");
    check(!a.compile_running, "compile process has finished");
    check(!a.compile_ok && a.compile_exit != 0,
          "fixture compile reports failure");
    check(a.compile_log.data && strstr(a.compile_log.data, "error") != NULL,
          "compile window captures compiler errors");
    app_render(&a);
    check(a.compile_popup_w > 0 && a.compile_popup_h > 0,
          "compile window has geometry");
    check(a.compile_popup_x == (a.cols - a.compile_popup_w) / 2 &&
          a.compile_popup_y == (a.rows - a.compile_popup_h) / 2,
          "compile window is centered");
    check(a.compile_popup_x >= 0 &&
          a.compile_popup_x + a.compile_popup_w <= a.cols &&
          a.compile_popup_y >= 0 &&
          a.compile_popup_y + a.compile_popup_h <= a.rows,
          "compile window stays on screen");
    check(a.compile_visible_rows > 0, "compile window shows output rows");
    str_clear(&a.compile_log);
    {
        int li;
        for (li = 0; li < 200; li++)
            str_printf(&a.compile_log, "compile output line %d\n", li);
    }
    a.compile_follow = true;
    a.compile_scroll = 0;
    app_render(&a);
    key(&a, KEY_HOME, NULL);
    check(a.compile_scroll == 0, "Home returns to compile output start");
    key(&a, KEY_PGDN, NULL);
    check(a.compile_scroll > 0, "PgDn scrolls compile output");
    key(&a, KEY_END, NULL);
    check(a.compile_scroll > 0, "End jumps to compile output end");
    key(&a, KEY_ESC, NULL);
    check(!a.compile_active, "Esc closes finished compile window");
    remove("tests/fixtures/demo/build/demo");
    remove("tests/fixtures/demo/build/obj/main.c.o");
    remove("tests/fixtures/demo/build/obj/util.c.o");
    remove("tests/fixtures/demo/build/obj");
    remove("tests/fixtures/demo/build");

#ifndef _WIN32
    {
        const char *old_path = getenv("PATH");
        char *saved = old_path ? xstrdup(old_path) : NULL;
        setenv("PATH", "/nonexistent-si-c", 1);
        key(&a, KEY_CTRL_F5, NULL);
        check(a.compile_active && !a.compile_running,
              "missing compiler stops before running");
        check(a.compile_log.data &&
              strstr(a.compile_log.data, "compiler not found") != NULL,
              "missing compiler is reported");
        check(!a.compile_ok, "missing compiler is a failure");
        key(&a, KEY_ESC, NULL);
        check(!a.compile_active, "missing compiler window closes");
        if (saved)
            setenv("PATH", saved, 1);
        else
            unsetenv("PATH");
        free(saved);
    }
#endif

    /* Relation tables modal: Enter is the OK confirmation. */
    {
        char *rerr = NULL;
        check(project_build_relations(&a.project, NULL, NULL, &rerr),
              "UI relation tables build");
        a.relation_edges = project_call_edge_count(&a.project);
        a.relation_vars = project_var_use_count(&a.project);
        a.relation_ready_prompt = true;
        app_render(&a);
        key(&a, KEY_ENTER, NULL);
        check(!a.relation_ready_prompt, "relation OK confirmation");
        free(rerr);
    }

    /* Per-project position restore. */
    {
        const char *saved_path = a.project.files[fi].path;
        char *missing = path_join(a.project.root, "missing_saved_file.c");
        int other = project_find_file_by_rel(&a.project, "util.h");

        state_position_set(&a.positions, a.project.root, saved_path, 3);
        if (other >= 0)
            app_open_file_index(&a, other, 1, 0, false);
        else
            app_open_file_index(&a, fi, 1, 0, false);
        check(app_restore_project_position(&a, a.project.root),
              "project position restores saved file");
        check(app_buffer(&a) && app_buffer(&a)->path &&
                  strcmp(app_buffer(&a)->path, saved_path) == 0,
              "project position switches to saved file");
        check(app_buffer(&a) && app_buffer(&a)->cursor == 3,
              "project position restores cursor");
        check(app_active_file_index(&a) == fi,
              "project position restores file index");
        state_position_set(&a.positions, a.project.root, missing, 3);
        check(!app_restore_project_position(&a, a.project.root),
              "missing saved file is ignored");
        check(app_active_file_index(&a) == fi,
              "missing saved file keeps current buffer");
        state_position_set(&a.positions, a.project.root, saved_path, 3);
        free(missing);
    }

    /* New-project flow and format-all. */
    {
        const char *project_dir = "tests/fixtures/demo/newproj_tmp";
        char path[1024];
        remove("tests/fixtures/demo/newproj_tmp/main.c");
        key(&a, 14, NULL); /* Ctrl+N */
        check(a.dir_active && a.dir_for_new, "new project folder picker");
        key(&a, KEY_ENTER, NULL); /* use current folder as parent */
        check(a.prompt == PROMPT_PROJECT_NAME, "new project name prompt");
        app_render(&a);
        check(a.show_cursor && a.cursor_y > a.rows / 3 &&
                  a.cursor_y < a.rows * 2 / 3,
              "new project prompt is centered");
        type_text(&a, "newproj_tmp");
        key(&a, KEY_ENTER, NULL);
        snprintf(path, sizeof(path), "%s/main.c", project_dir);
        check(path_exists(path), "new project creates main.c");
        check(strstr(app_buffer(&a)->path, "newproj_tmp") != NULL,
              "new project opened");
        key(&a, KEY_F6, NULL);
        key(&a, KEY_CHAR, "a");
        check(!a.prompt, "format-all completed");
        remove("tests/fixtures/demo/.si-index");
        remove(path);
        {
            char cache[1024];
            snprintf(cache, sizeof(cache), "%s/.si-index", project_dir);
            remove(cache);
        }
#ifdef _WIN32
        _rmdir(project_dir);
#else
        rmdir(project_dir);
#endif
    }

    key(&a, KEY_CHAR, "x");
    check(buf_is_dirty(app_buffer(&a)), "dirty buffer for quit prompt");
    key(&a, 17, NULL); /* Ctrl+Q */
    check(a.prompt == PROMPT_QUIT, "Ctrl+Q asks before discarding");
    app_render(&a);
    key(&a, KEY_CHAR, "c"); /* cancel */
    check(a.prompt == PROMPT_NONE && !a.quit,
          "quit confirmation can be cancelled");
    key(&a, 26, NULL); /* undo inserted x */
    key(&a, 17, NULL); /* Ctrl+Q */
    check(a.quit, "quit after clean buffer");

    /* Recent-project picker: selection, Esc, empty state, outside click. */
    a.force_rows = 24;
    a.force_cols = 80;
    app_layout(&a);
    strlist_push(&a.recent_projects, root);
    app_project_picker_open(&a);
    check(a.project_picker_active, "recent project picker opens");
    check(a.project_sel == 0, "recent project picker selects first");
    app_render(&a);
    key(&a, KEY_ESC, NULL);
    check(!a.project_picker_active, "recent project picker closes");
    check(a.project.root != NULL, "project remains after picker closes");

    strlist_free(&a.recent_projects);
    strlist_init(&a.recent_projects);
    app_project_picker_open(&a);
    key(&a, KEY_ENTER, NULL);
    check(a.project_picker_active, "empty picker stays open");
    check(strstr(a.status, "No recent project selected") != NULL,
          "empty picker reports no selection");
    app_handle_mouse_event(&a, 0, 0, 0, false);
    check(!a.project_picker_active, "empty picker closes on outside click");

    {
        App empty;
        memset(&empty, 0, sizeof(empty));
        strlist_init(&empty.recent_projects);
        empty.active = -1;
        empty.prompt = PROMPT_NONE;
        empty.focus = FOCUS_EDITOR;
        app_use_theme(&empty, "dark");
        empty.force_rows = 24;
        empty.force_cols = 80;
        app_layout(&empty);
        check(empty.project.root == NULL, "empty app has no project");
        app_project_picker_open(&empty);
        app_render(&empty);
        check(empty.project_picker_active, "empty app picker opens");
        key(&empty, KEY_ESC, NULL);
        check(!empty.project_picker_active, "empty app picker closes");
        app_render(&empty);

        key(&empty, KEY_CTRL_F5, NULL);
        check(empty.compile_active && !empty.compile_running,
              "Ctrl+F5 without project opens result window");
        check(!empty.compile_ok, "compile without project fails");
        check(empty.compile_log.data &&
              strstr(empty.compile_log.data, "No project") != NULL,
              "compile error explains missing project");
        app_render(&empty);
        check(empty.compile_popup_w > 0 && empty.compile_popup_h > 0 &&
              empty.compile_popup_x ==
                  (empty.cols - empty.compile_popup_w) / 2 &&
              empty.compile_popup_y ==
                  (empty.rows - empty.compile_popup_h) / 2,
              "compile error window is centered");
        key(&empty, KEY_ENTER, NULL);
        check(!empty.compile_active, "Enter closes compile error window");

        app_handle_mouse_event(&empty, empty.cols - 3, 0, 0, false);
        check(empty.press_kind == PRESS_TITLE_BUTTON && !empty.quit,
              "title close press only shows the pressed state");
        app_handle_mouse_event(&empty, empty.cols - 3, 0, 0, true);
        check(empty.quit, "title close executes on release");
        empty.quit = false;

        app_handle_mouse_event(&empty, empty.cols - 11, 0, 0, false);
        app_handle_mouse_event(&empty, empty.cols - 11, 0, 0, true);
        check(empty.minimized, "minimize button minimizes the window");
        app_render(&empty);
        app_handle_key_event(&empty, KEY_ESC, NULL);
        check(!empty.minimized, "any key restores the minimized window");
        app_layout(&empty);

        app_handle_mouse_event(&empty, empty.cols - 7, 0, 0, false);
        app_handle_mouse_event(&empty, empty.cols - 7, 0, 0, true);
        check(empty.maximized, "maximize button maximizes the editor");
        check(empty.lw == 0 && empty.rw == 0,
              "maximized editor hides the side panes");
        check(empty.top_h == empty.content_height,
              "maximized editor hides the CODE pane");
        app_render(&empty);
        app_handle_mouse_event(&empty, empty.cols - 7, 0, 0, false);
        app_handle_mouse_event(&empty, empty.cols - 7, 0, 0, true);
        check(!empty.maximized && empty.lw > 0 && empty.rw > 0,
              "restore button brings the panes back");

        key(&empty, KEY_ALT_CHAR, "m");
        key(&empty, KEY_RIGHT, NULL);
        key(&empty, KEY_RIGHT, NULL);
        check(empty.menu_active &&
              strcmp(app_menu_group_name(empty.menu_group), "Compile") == 0,
              "right arrow reaches Compile menu");
        check(app_menu_group_size(empty.menu_group) == 1,
              "Compile menu has no Quit item");
        key(&empty, KEY_RIGHT, NULL);
        key(&empty, KEY_RIGHT, NULL);
        check(strcmp(app_menu_group_name(empty.menu_group), "Help") == 0,
              "right arrow reaches Help menu");
        key(&empty, KEY_DOWN, NULL);
        check(empty.menu_sel == 1, "Help menu Quit is second item");
        key(&empty, KEY_ENTER, NULL);
        check(empty.quit, "Help menu Quit still works");
        empty.quit = false;

        str_free(&empty.compile_log);
        app_view_clear(&empty.view);
        free(empty.view.items);
        free(empty.call_boxes);
        app_view_clear(&empty.outline);
        free(empty.outline.items);
        buf_free(empty.info_buffer);
        strlist_free(&empty.recent_projects);
    }

#ifndef _WIN32
    {
        char tmpl[] = "/tmp/si-compile-ui-XXXXXX";
        char *dir = mkdtemp(tmpl);
        check(dir != NULL, "compile success temp dir");
        if (dir) {
            static const char program[] = "int main(void) { return 0; }\n";
            char *main_path = path_join(dir, "main.c");
            char *obj_path = path_join(dir, "build/obj/main.c.o");
            char *obj_dir = path_join(dir, "build/obj");
            char *build_dir = path_join(dir, "build");
            char out_rel[512];
            char *out_path;
            char *werr = NULL;
            App ca;

            snprintf(out_rel, sizeof(out_rel), "build/%s",
                     path_basename(dir));
            out_path = path_join(dir, out_rel);
            check(file_write_atomic(main_path, program,
                                    sizeof(program) - 1, &werr),
                  "compile success source written");
            free(werr);

            memset(&ca, 0, sizeof(ca));
            strlist_init(&ca.recent_projects);
            ca.active = -1;
            ca.prompt = PROMPT_NONE;
            ca.focus = FOCUS_EDITOR;
            app_use_theme(&ca, "dark");
            ca.force_rows = 30;
            ca.force_cols = 100;
            ca.project.root = xstrdup(dir);
            ca.project.files = xcalloc(1, sizeof(ProjectFile));
            ca.project.file_count = 1;
            ca.project.files[0].rel = xstrdup("main.c");
            ca.project.files[0].path = xstrdup(main_path);
            ca.project.files[0].name = xstrdup("main.c");
            app_layout(&ca);

            app_handle_key_event(&ca, KEY_CTRL_F5, NULL);
            check(ca.compile_active && !ca.compile_running,
                  "successful compile leaves window open");
            check(ca.compile_ok && ca.compile_exit == 0,
                  "simple project compiles successfully");
            check(ca.compile_log.data &&
                  strstr(ca.compile_log.data, "SUCCESS") != NULL,
                  "compile window reports success");
            check(path_exists(out_path), "compiled binary is written");
            app_handle_key_event(&ca, KEY_ENTER, NULL);
            check(!ca.compile_active, "Enter closes successful compile");

            remove(out_path);
            remove(obj_path);
            rmdir(obj_dir);
            rmdir(build_dir);
            remove(main_path);
            {
                char *cache = path_join(dir, ".si-index");

                remove(cache);
                free(cache);
            }
            rmdir(dir);
            free(out_path);
            free(obj_dir);
            free(build_dir);
            free(main_path);
            free(obj_path);
            app_view_clear(&ca.view);
            free(ca.view.items);
            free(ca.call_boxes);
            app_view_clear(&ca.outline);
            free(ca.outline.items);
            buf_free(ca.info_buffer);
            str_free(&ca.compile_log);
            strlist_free(&ca.recent_projects);
            free(ca.project.files[0].rel);
            free(ca.project.files[0].path);
            free(ca.project.files[0].name);
            free(ca.project.files);
            free(ca.project.root);
        }
    }
#endif

    a.force_rows = 24;
    a.force_cols = 80;
    app_layout(&a);
    check(!a.too_small && a.rw > 0, "80x24 keeps all panes");
    app_render(&a);

    a.force_rows = 12;
    a.force_cols = 60;
    app_layout(&a);
    check(!a.too_small && a.rw == 0, "60x12 hides symbol pane");
    app_render(&a);

    a.force_rows = 10;
    a.force_cols = 50;
    app_layout(&a);
    check(a.too_small, "50x10 reports too small");
    app_render(&a);

    fprintf(stderr, "UI smoke: %d checks, %d failures\n", checks, failures);
    app_view_clear(&a.view);
    free(a.view.items);
    free(a.call_boxes);
    app_view_clear(&a.outline);
    free(a.outline.items);
    buf_free(a.info_buffer);
    free(a.defs_items);
    {
        size_t di;
        for (di = 0; di < a.dir_count; di++)
            free(a.dir_items[di]);
        free(a.dir_items);
    }
    for (i = 0; i < a.nbuf; i++)
        buf_free(a.bufs[i]);
    free(a.bufs);
    free(a.file_view);
    for (i = 0; i < (int)a.nback; i++)
        free(a.back[i].path);
    for (i = 0; i < (int)a.nfwd; i++)
        free(a.fwd[i].path);
    free(a.back);
    free(a.fwd);
    free(a.home.path);
    str_free(&a.compile_log);
    strlist_free(&a.build_defines);
    strlist_free(&a.build_weak_defines);
    strlist_free(&a.build_undefs);
    strlist_free(&a.build_unknowns);
    syntax_set_build_macros(NULL, NULL, NULL, NULL);
    state_positions_free(&a.positions);
    strlist_free(&a.recent_projects);
    strlist_free(&a.globals);
    strlist_free(&a.types);
    strlist_free(&a.macros);
    for (i = 0; i < (int)a.nlocals; i++) {
        free(a.locals[i].name);
        free(a.locals[i].type);
    }
    free(a.locals);
    free(a.clipboard);
    project_free(&a.project);
#ifndef _WIN32
    if (test_home) {
        char *state_file = state_path();
        remove(state_file);
        free(state_file);
        rmdir(test_home);
    }
    if (old_home)
        setenv("HOME", old_home, 1);
    else
        unsetenv("HOME");
    free(old_home);
#endif
    return failures ? 1 : 0;
}
