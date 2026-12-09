# 项目文件面板模糊过滤 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 在 PROJECT FILES 面板上方增加输入框，键入即按文件名的子序列模糊过滤列表。

**Architecture:** 在 `App` 中维护过滤字符串和过滤后的项目文件下标映射 `file_view`；`file_sel` 继续表示项目文件下标，渲染、导航和鼠标通过 `file_view` 换算。过滤和输入按键集中在 `app.c`，输入框、命中高亮和计数标题在 `render.c`。

**Tech Stack:** C11、POSIX、项目现有 `Str` / `utf8_*` / `Project` 结构，无第三方依赖。

**Spec:** `docs/superpowers/specs/2026-12-08-project-file-filter-design.md`

---

## File Structure

- `src/app.h`：新增 `App` 字段。
- `src/app.c`：过滤状态、匹配/重建、选择修正、按键/鼠标、项目加载生命周期、退出清理。
- `src/render.c`：过滤输入框、过滤列表绘制、命中高亮、标题计数、提示栏。
- `tests/ui_smoke.c`：更新的鼠标行号假设 + 新增过滤交互测试 + 清理 `file_view`。
- `README.md`：F7 / PROJECT FILES 的过滤说明。
- `docs/si-c-architecture.html`：按项目约定由 `python3 docs/build_doc.py` 重新生成。

---

### Task 1: 先写失败的 UI 冒烟测试

**Files:**
- Modify: `tests/ui_smoke.c`（初始化、右侧鼠标测试、新增过滤测试、退出清理）

- [ ] **Step 1: 在测试初始化处初始化过滤视图**

在 `tests/ui_smoke.c` 中，`a.project = p;` 与 `app_rebuild_globals(&a);` 之后、
`app_layout(&a);` 之后，加入：

```c
    app_file_filter_reset(&a);
```

位置应为现有的：

```c
    app_layout(&a);
    check(a.rows >= 20 && a.cols >= 80, "fallback terminal size");
```

改成：

```c
    app_layout(&a);
    app_file_filter_reset(&a);
    check(a.rows >= 20 && a.cols >= 80, "fallback terminal size");
```

- [ ] **Step 2: 更新右侧文件列表的鼠标测试行号**

`row 0` 现在是过滤输入框，文件从 `row 1` 开始。把现有测试块：

```c
    /* Right-top file list: first click activates, second click opens. */
    {
        int rx = a.lw + a.cw + 4;
        app_handle_mouse_event(&a, rx, a.content_top + 1, 0, false);
        check(a.focus == FOCUS_PROJECT, "mouse activates project files");
        app_handle_mouse_event(&a, rx, a.content_top + 1, 0, false);
        check(strcmp(app_buffer(&a)->name, "util.c") == 0,
              "second click opens second file");
        app_handle_mouse_event(&a, rx, a.content_top, 0, false);
        app_handle_mouse_event(&a, rx, a.content_top, 0, false);
        check(strcmp(app_buffer(&a)->name, "main.c") == 0,
              "second click opens first file");
    }
```

替换为：

```c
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
```

- [ ] **Step 3: 新增过滤交互测试块**

紧跟上面的鼠标测试块之后加入：

```c
    /* PROJECT FILES fuzzy filter: typing, Backspace, Esc, Enter. */
    {
        int mi = project_find_file_by_rel(&a.project, "main.c");
        int ui = project_find_file_by_rel(&a.project, "util.c");
        int hi = project_find_file_by_rel(&a.project, "util.h");
        int rx = a.lw + a.cw + 4;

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
    }
```

- [ ] **Step 4: 退出清理释放 `file_view`**

在测试末尾 `free(a.bufs);` 附近加入：

```c
    free(a.file_view);
```

- [ ] **Step 5: 运行测试，确认红**

Run:

```sh
make ui_smoke && ./ui_smoke tests/fixtures/demo > /dev/null
```

Expected: 编译失败，错误类似
`error: ‘App’ has no member named ‘file_filter’`
或 `implicit declaration of function 'app_file_filter_reset'`。
这一步的失败是预期的，不提交。

---

### Task 2: 过滤状态、匹配、选择与按键

**Files:**
- Modify: `src/app.h`（`App` 字段）
- Modify: `src/app.c`（匹配/重建、选择修正、按键/鼠标、生命周期、清理）

- [ ] **Step 1: 在 `src/app.h` 的 `App` 中加入字段**

在 `int file_sel; int file_scroll;` 之后加入：

```c
    char file_filter[128];
    int file_filter_len;
    int *file_view;
    size_t file_view_count;
    size_t file_view_cap;
```

在 `app.h` 的公开函数声明区（`void app_layout(App *a);` 附近）加入：

```c
void app_file_filter_reset(App *a);
```

- [ ] **Step 2: 用新的选择/过滤实现替换 `file_selection_fix`**

在 `src/app.c` 中，把整个 `static void file_selection_fix(App *a)` 函数替换为下面这一组
函数（放在原 `file_selection_fix` 的位置）：

```c
static int file_list_rows(App *a)
{
    return SI_MAX(1, a->right_top_h - 1);
}

static int file_view_position(App *a, int fi)
{
    size_t i;

    for (i = 0; i < a->file_view_count; i++) {
        if (a->file_view[i] == fi)
            return (int)i;
    }
    return -1;
}

static void file_selection_fix(App *a)
{
    int pos;
    int rows = file_list_rows(a);

    if (a->file_view_count == 0) {
        a->file_scroll = 0;
        return;
    }
    pos = file_view_position(a, a->file_sel);
    if (pos < 0) {
        size_t i;
        int fallback = 0;

        for (i = 0; i < a->file_view_count; i++) {
            fallback = (int)i;
            if (a->file_view[i] >= a->file_sel)
                break;
        }
        pos = fallback;
        a->file_sel = a->file_view[pos];
    }
    if (a->file_scroll < 0)
        a->file_scroll = 0;
    if (a->file_scroll > (int)a->file_view_count - 1)
        a->file_scroll = (int)a->file_view_count - 1;
    if (pos < a->file_scroll)
        a->file_scroll = pos;
    if (pos >= a->file_scroll + rows)
        a->file_scroll = pos - rows + 1;
}

static int file_selected_position(App *a)
{
    int pos = file_view_position(a, a->file_sel);

    return pos < 0 ? 0 : pos;
}

static void file_select_position(App *a, int pos)
{
    if (a->file_view_count == 0)
        return;
    if (pos < 0)
        pos = 0;
    if ((size_t)pos >= a->file_view_count)
        pos = (int)a->file_view_count - 1;
    a->file_sel = a->file_view[pos];
    file_selection_fix(a);
}

static bool file_filter_char_eq(unsigned char a, unsigned char b)
{
    if (a >= 'A' && a <= 'Z')
        a = (unsigned char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z')
        b = (unsigned char)(b - 'A' + 'a');
    return a == b;
}

static const char *file_basename(const char *rel)
{
    const char *p = strrchr(rel, '/');

    return p ? p + 1 : rel;
}

static bool file_name_matches(const char *name, const char *filter)
{
    size_t j = 0;

    while (*filter) {
        unsigned char fc = (unsigned char)*filter++;

        while (name[j] && !file_filter_char_eq((unsigned char)name[j], fc))
            j++;
        if (!name[j])
            return false;
        j++;
    }
    return true;
}

static void app_file_filter_rebuild(App *a)
{
    size_t i;
    size_t n = 0;

    if (a->file_view_cap < a->project.file_count) {
        size_t cap = a->project.file_count < 64 ? 64 : a->project.file_count;
        int *view = realloc(a->file_view, cap * sizeof(int));

        if (!view) {
            a->file_view_count = 0;
            file_selection_fix(a);
            return;
        }
        a->file_view = view;
        a->file_view_cap = cap;
    }
    for (i = 0; i < a->project.file_count; i++) {
        if (file_name_matches(file_basename(a->project.files[i].rel),
                              a->file_filter))
            a->file_view[n++] = (int)i;
    }
    a->file_view_count = n;
    file_selection_fix(a);
}

void app_file_filter_reset(App *a)
{
    a->file_filter[0] = '\0';
    a->file_filter_len = 0;
    app_file_filter_rebuild(a);
}

static void app_file_filter_report(App *a)
{
    if (a->file_filter_len == 0) {
        app_set_status(a, "File filter cleared");
        return;
    }
    if (a->file_view_count == 0) {
        app_set_status(a, "No files match \"%s\"", a->file_filter);
        return;
    }
    app_set_status(a, "%lu of %lu files match \"%s\"",
                   (unsigned long)a->file_view_count,
                   (unsigned long)a->project.file_count, a->file_filter);
}

static void app_file_filter_append(App *a, const char *text, int len)
{
    int room = (int)sizeof(a->file_filter) - 1 - a->file_filter_len;

    if (len <= 0 || len > room)
        return;
    memcpy(a->file_filter + a->file_filter_len, text, (size_t)len);
    a->file_filter_len += len;
    a->file_filter[a->file_filter_len] = '\0';
    app_file_filter_rebuild(a);
    app_file_filter_report(a);
}

static void app_file_filter_backspace(App *a)
{
    size_t prev;

    if (a->file_filter_len <= 0)
        return;
    prev = utf8_prev(a->file_filter, (size_t)a->file_filter_len);
    a->file_filter_len = (int)prev;
    a->file_filter[a->file_filter_len] = '\0';
    app_file_filter_rebuild(a);
    app_file_filter_report(a);
}

static void app_file_filter_clear(App *a)
{
    app_file_filter_reset(a);
    app_set_status(a, "File filter cleared");
}
```

- [ ] **Step 3: 替换 `app_handle_file_key`**

用下面的实现替换 `static void app_handle_file_key(App *a, KeyEvent *ev)` 整个函数：

```c
static void app_handle_file_key(App *a, KeyEvent *ev)
{
    int pos;

    switch (ev->code) {
    case KEY_UP:
        file_select_position(a, file_selected_position(a) - 1);
        break;
    case KEY_DOWN:
        file_select_position(a, file_selected_position(a) + 1);
        break;
    case KEY_PGUP:
        file_select_position(a, file_selected_position(a) -
                                SI_MAX(1, file_list_rows(a) - 1));
        break;
    case KEY_PGDN:
        file_select_position(a, file_selected_position(a) +
                                SI_MAX(1, file_list_rows(a) - 1));
        break;
    case KEY_HOME:
        file_select_position(a, 0);
        break;
    case KEY_END:
        file_select_position(a, (int)a->file_view_count - 1);
        break;
    case KEY_ENTER:
        if (a->file_view_count == 0) {
            app_set_status(a, a->file_filter_len > 0
                                   ? "No matching files"
                                   : "No source file selected");
        } else {
            pos = file_view_position(a, a->file_sel);
            if (pos < 0)
                pos = 0;
            app_open_file_index(a, a->file_view[pos], 1, 0, true);
        }
        break;
    case KEY_BACKSPACE:
        app_file_filter_backspace(a);
        break;
    case KEY_ESC:
        a->focus = FOCUS_EDITOR;
        break;
    default:
        if (ev->code == KEY_CHAR && ev->len > 0)
            app_file_filter_append(a, ev->text, ev->len);
        break;
    }
    file_selection_fix(a);
}
```

- [ ] **Step 4: 全局 `Esc` 先清空过滤**

在 `app_handle_key()` 中找到：

```c
    if (ev->code == KEY_ESC) {
        if (a->focus == FOCUS_EDITOR)
            completion_suppress_at_cursor(a);
        a->focus = FOCUS_EDITOR;
        return;
    }
```

替换为：

```c
    if (ev->code == KEY_ESC) {
        if (a->focus == FOCUS_PROJECT && a->file_filter_len > 0) {
            app_file_filter_clear(a);
            return;
        }
        if (a->focus == FOCUS_EDITOR)
            completion_suppress_at_cursor(a);
        a->focus = FOCUS_EDITOR;
        return;
    }
```

- [ ] **Step 5: 更新 `focus_project` 提示**

把：

```c
    app_set_status(a, "Project files: Up/Down select, Enter opens");
```

替换为：

```c
    app_set_status(a,
                   "Project files: type to filter, Up/Down select, Enter opens");
```

- [ ] **Step 6: 更新鼠标文件行映射**

在 `app_handle_mouse()` 的右上面板分支中，把：

```c
        if (row < a->right_top_h) {
            int idx = a->file_scroll + row;
            if (idx >= 0 && (size_t)idx < a->project.file_count) {
                bool same = a->focus == FOCUS_PROJECT &&
                            a->file_sel == idx;
                a->file_sel = idx;
                a->focus = FOCUS_PROJECT;
                file_selection_fix(a);
                if (same)
                    app_open_file_index(a, idx, 1, 0, true);
                else
                    app_set_status(a, "File selected: Enter opens");
            }
        } else if (row > a->right_top_h) {
```

替换为：

```c
        if (row < a->right_top_h) {
            if (row == 0) {
                a->focus = FOCUS_PROJECT;
                app_set_status(a,
                    "File filter: type to narrow, Enter opens");
            } else {
                int vr = a->file_scroll + row - 1;
                if (vr >= 0 && (size_t)vr < a->file_view_count) {
                    int idx = a->file_view[vr];
                    bool same = a->focus == FOCUS_PROJECT &&
                                a->file_sel == idx;
                    a->file_sel = idx;
                    a->focus = FOCUS_PROJECT;
                    file_selection_fix(a);
                    if (same)
                        app_open_file_index(a, idx, 1, 0, true);
                    else
                        app_set_status(a,
                            "File selected: Enter opens, type to filter");
                }
            }
        } else if (row > a->right_top_h) {
```

- [ ] **Step 7: 滚轮改用过滤视图位置**

把滚轮分支中的：

```c
        } else if (a->rw > 0 && x > right_x) {
            if (row < a->right_top_h) {
                a->file_sel += delta;
                a->focus = FOCUS_PROJECT;
                file_selection_fix(a);
            } else if (row > a->right_top_h) {
```

替换为：

```c
        } else if (a->rw > 0 && x > right_x) {
            if (row < a->right_top_h) {
                file_select_position(a, file_selected_position(a) + delta);
                a->focus = FOCUS_PROJECT;
            } else if (row > a->right_top_h) {
```

- [ ] **Step 8: 项目加载 / 重载后重建过滤视图**

在 `app_reload_project()` 中 `app_rebuild_globals(a);` 之后的 `app_layout(a);` 后加入：

```c
    app_file_filter_reset(a);
```

在 `app_project_load_cached()` 中 `a->project = np;` 之后、`app_layout(a);` 之后加入：

```c
    app_file_filter_reset(a);
```

在 `ui_run()` 中启动加载项目后的 `app_layout(&a);` 之后加入：

```c
        app_file_filter_reset(&a);
```

- [ ] **Step 9: 退出时释放过滤视图**

在 `ui_run()` 退出清理的 `free(a.bufs);` 附近加入：

```c
    free(a.file_view);
```

- [ ] **Step 10: 运行测试，确认变绿**

Run:

```sh
make ui_smoke && ./ui_smoke tests/fixtures/demo > /dev/null
```

Expected: `ui_smoke` 输出类似
`ui_smoke: 407 checks, 0 failures`（数量随新增检查增加；关键看 `0 failures`），
退出码 0。

- [ ] **Step 11: 提交**

```sh
git add src/app.h src/app.c tests/ui_smoke.c
git commit -m "feat: add project file fuzzy filter state and input"
```

---

### Task 3: 渲染过滤输入框、过滤列表和命中高亮

**Files:**
- Modify: `src/render.c`

- [ ] **Step 1: 增加高亮颜色取值辅助**

在 `sgr_find_highlight_fg()` 之后加入：

```c
static int find_highlight_bg_color(void)
{
    return g_colors >= 256 ? 226 : 11;
}

static int find_highlight_fg_color(void)
{
    return g_colors >= 256 ? 16 : 0;
}
```

- [ ] **Step 2: 增加文件名匹配位置和高亮绘制辅助**

在 `draw_file_row` 之前加入：

```c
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
```

- [ ] **Step 3: 增加过滤输入框绘制**

在 `draw_file_row` 之前加入：

```c
static void draw_file_filter(App *a, Str *out)
{
    const Theme *t = &a->theme;
    bool active = a->focus == FOCUS_PROJECT;
    int width = a->rw;
    int used;
    int avail;

    sgr_bg(out, active ? t->panel_alt : t->panel);
    sgr_fg(out, active ? t->fg : t->dim);
    if (active)
        sgr_bold(out);
    used = draw_text(out, " Filter: ", 9, width, false);
    avail = width - used;
    if (avail > 0) {
        if (a->file_filter_len > 0) {
            sgr_fg(out, t->fg);
            used += draw_text(out, a->file_filter,
                              (size_t)a->file_filter_len, avail, false);
        } else {
            sgr_fg(out, t->dim);
            used += draw_text(out, "type to filter", 14, avail, false);
        }
    }
    if (active && used < width) {
        sgr_bg(out, t->accent_bg);
        sgr_fg(out, t->selection_fg);
        str_putc(out, ' ');
        used++;
    }
    if (used < width) {
        sgr_bg(out, active ? t->panel_alt : t->panel);
        draw_spaces(out, width - used);
    }
    sgr_reset(out);
}
```

- [ ] **Step 4: 替换 `draw_file_row`**

用下面实现替换整个 `static void draw_file_row(App *a, Str *out, int row)`：

```c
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
    char shortpath[1024];
    char label[1200];
    const char *base;
    int base_off;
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
    path_shorten(path, a->rw - 3, shortpath, sizeof(shortpath));
    base = strrchr(shortpath, '/');
    base = base ? base + 1 : shortpath;
    base_off = 2 + (int)(base - shortpath);
    snprintf(label, sizeof(label), "%c %s%s", idx == active_fi ? '>' : ' ',
             shortpath, b && buf_is_dirty(b) ? "*" : "");
    draw_file_text(out, label, strlen(label), a->rw, true, base_off,
                   a->file_filter, bg, fg);
    sgr_reset(out);
}
```

- [ ] **Step 5: 在 `draw_content` 中把第 0 行画成输入框**

把：

```c
            } else if (row < a->right_top_h) {
                draw_file_row(a, out, row);
            } else if (row == a->right_top_h) {
```

替换为：

```c
            } else if (row < a->right_top_h) {
                if (row == 0)
                    draw_file_filter(a, out);
                else
                    draw_file_row(a, out, row - 1);
            } else if (row == a->right_top_h) {
```

- [ ] **Step 6: 标题显示过滤计数**

把 `draw_header()` 中的：

```c
        } else {
            snprintf(title, sizeof(title), " PROJECT FILES (%lu) ",
                     (unsigned long)a->project.file_count);
        }
```

替换为：

```c
        } else if (a->file_filter_len > 0) {
            snprintf(title, sizeof(title), " PROJECT FILES (%lu/%lu) ",
                     (unsigned long)a->file_view_count,
                     (unsigned long)a->project.file_count);
        } else {
            snprintf(title, sizeof(title), " PROJECT FILES (%lu) ",
                     (unsigned long)a->project.file_count);
        }
```

- [ ] **Step 7: 更新 PROJECT 面板提示**

在 `draw_hint()` 中把：

```c
    else if (a->focus == FOCUS_PROJECT)
        hint = " PROJECT  Up/Down select  Enter opens  Tab focus  Esc editor  F1 help ";
```

替换为：

```c
    else if (a->focus == FOCUS_PROJECT)
        hint = " PROJECT  type to filter  Up/Down select  Enter opens  Esc clear/editor ";
```

- [ ] **Step 8: 运行 UI 测试**

Run:

```sh
make clean && make -j && make ui_smoke && ./ui_smoke tests/fixtures/demo > /dev/null
```

Expected: 构建无新增警告；`ui_smoke` 退出码 0，汇总为 `0 failures`。

- [ ] **Step 9: 提交**

```sh
git add src/render.c
git commit -m "feat: render project file filter input and match highlight"
```

---

### Task 4: 文档、完整测试与收尾

**Files:**
- Modify: `README.md`
- Regenerate: `docs/si-c-architecture.html`

- [ ] **Step 1: 更新 README 的 F7 说明**

把：

```markdown
| `F7` | Focus the PROJECT FILES list in the top right |
```

替换为：

```markdown
| `F7` | Focus the PROJECT FILES filter/list in the top right |
```

- [ ] **Step 2: 在 Panels and navigation 表后补充过滤说明**

在 `### Panels and navigation` 表格结束、`### Search and jump` 之前加入：

```markdown
When the PROJECT FILES pane is focused, typing filters the list by file name
using subsequence matching (for example `abc` matches `axbnc.c`). `Backspace`
edits the filter, `Esc` clears it, and a second `Esc` returns to the editor.
```

- [ ] **Step 3: 重新生成架构文档**

Run:

```sh
python3 docs/build_doc.py
```

Expected: 成功退出；`docs/si-c-architecture.html` 如无函数签名变化可能不变。

- [ ] **Step 4: 运行完整测试**

Run:

```sh
make clean && make -j && make test
```

Expected: `test_core`、`test_keys`、`ui_smoke` 全部通过；
Linux 上 `test_core` 和 `test_keys` 检查数不变，`ui_smoke` 检查数增加且
`failures` 为 0。允许保留仓库已有的 `-Wformat-truncation` 警告，但不要新增。

- [ ] **Step 5: 提交**

```sh
git add README.md docs/si-c-architecture.html
git commit -m "docs: describe project file fuzzy filtering"
```

---

## Self-Review

**Spec coverage:**

- 输入框在文件窗口上方 → Task 3 Step 5，文件行从 `row 1` 开始。
- 每输入一个字符过滤 → Task 2 Step 2/3（`app_file_filter_append` + `rebuild`）。
- 仅文件名子序列匹配、ASCII 大小写不敏感 → Task 2 Step 2（`file_basename`、`file_name_matches`）。
- 保持原顺序 → `app_file_filter_rebuild` 按 `project.files` 顺序填充。
- 命中字符高亮 → Task 3 Step 2/4（`file_match_marks` + `draw_file_text`）。
- 标题计数 → Task 3 Step 6。
- Esc 两级行为 → Task 2 Step 4。
- 鼠标点击输入框 / 过滤后的文件行 → Task 2 Step 6，Task 1 Step 3。
- 项目加载/重载清理过滤 → Task 2 Step 8。
- 释放 `file_view` → Task 2 Step 9，Task 1 Step 4。
- README 文档 → Task 4。

**Placeholder scan:** 无 `TBD` / `TODO` / “类似 Task N”；每个代码步骤都给出了完整代码。

**Type consistency:** `file_filter` / `file_filter_len` / `file_view` /
`file_view_count` / `file_view_cap` 在 `app.h`、`app.c`、`render.c`、测试中名称一致；
`app_file_filter_reset` 在 `app.h` 中是公开声明，测试与加载路径都使用同一签名。
