# 多定义候选 CODE 面板列表 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [x]`) syntax for tracking.

**Goal:** 把同名多定义的模态选择窗口改成 CODE 面板里的非模态候选列表，并让预览和 CALL FLOW 跟随选择。

**Architecture:** 复用 `app_pick_symbol()` 产出的候选索引，用 `defs_*` 非模态状态替代 `chooser_*`；`app_update_info()` / `app_show_context()` 不再打开弹窗，而是填充列表并继续使用现有 `info_*` 预览。`render.c:draw_info()` 在列表激活时上半部画候选、下半部画已有代码预览；无列表时行为保持不变。

**Tech Stack:** C11 + POSIX；测试使用 `tests/ui_smoke.c` 和 `make test`。

---

## File Structure

- `src/app.h`
  - 删除 `ChooserItem` 和 `chooser_*` 字段。
  - 新增 `defs_*` 字段和 `app_defs_list_rows()` 声明。
- `src/app.c`
  - 删除 `symbol_code_snippet()`、`app_chooser_*()`。
  - 新增 `app_defs_open/close/fix/select()`，集成到 `app_update_info()` / `app_show_context()`。
  - 调整 `app_handle_key()` 的 Tab/Esc/FOCUS_INFO 分支和 `app_handle_mouse()` 的点击/滚轮。
  - 在打开/切换文件、重载/切换项目时关闭列表。
- `src/render.c`
  - 删除 `draw_chooser()` 和 `chooser_active` 遮挡判断。
  - 新增 `draw_def_row()`，改造 `draw_info()`、CODE 面板标题和提示行。
- `tests/ui_smoke.c`
  - 把 chooser 断言换成 `defs_*` 断言。
  - 覆盖 Tab 聚焦、上下切换预览、Enter 只预览、Esc 关闭、鼠标选择、编译窗口优先。
- `README.md`
  - 更新 CALL FLOW、CODE 面板、键盘表和限制说明。

不改 `src/index.c`、`src/index.h`，不改变 `.si-index` 格式。

---

### Task 1: 非模态候选状态与键盘流程

**Files:**
- Modify: `src/app.h`
- Modify: `src/app.c`
- Modify: `src/render.c`
- Test: `tests/ui_smoke.c`

- [x] **Step 1: 先在 `app.h` 里加 `defs_*` 字段和声明（暂时保留 chooser 字段，保证测试能编译）**

在 `App` 结构体的 `chooser_*` 字段后面加入：

```c
    bool defs_active;
    int *defs_items;
    size_t defs_count;
    char defs_word[128];
    int defs_sel;
    int defs_scroll;
```

在 `void app_update_info(App *a);` 之后加入：

```c
int app_defs_list_rows(App *a);
```

- [x] **Step 2: 改写 `tests/ui_smoke.c` 的多定义断言**

把当前文件优先的断言：

```c
        check(!a.chooser_active,
              "current file definition wins without chooser");
```

改成：

```c
        check(!a.defs_active,
              "current file definition wins without candidate list");
```

把跨文件多定义块：

```c
        check(file_write_atomic(tmp, src, strlen(src), &werr),
              "write chooser fixture");
...
        check(app_active_file_index(&a) < 0,
              "external chooser file has no project index");
        app_show_context(&a);
        check(a.chooser_active && a.chooser_count >= 2,
              "multiple other-file definitions open chooser");
        key(&a, KEY_DOWN, NULL);
        key(&a, KEY_ENTER, NULL);
        check(!a.chooser_active &&
                  a.context_sym >= 0 &&
                  a.info_def_file >= 0,
              "chooser selects both info and call flow");
        remove(tmp);
```

改成：

```c
        check(file_write_atomic(tmp, src, strlen(src), &werr),
              "write definition-list fixture");
...
        check(app_active_file_index(&a) < 0,
              "external candidate file has no project index");
        b->cursor = (int)um.pos;
        app_update_info(&a);
        check(a.defs_active && a.defs_count >= 2,
              "multiple other-file definitions open candidate list");
        app_show_context(&a);
        check(a.info_def_file >= 0 &&
                  a.context_sym == a.defs_items[a.defs_sel],
              "first definition candidate previews info and call flow");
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
            key(&a, KEY_ESC, NULL);
            check(!a.defs_active && a.focus == FOCUS_EDITOR,
                  "esc closes definition candidate list");
        }
        remove(tmp);
```

把补全块里的：

```c
            check(!a.chooser_active, "auto chooser defers to completion");
            key(&a, KEY_F12, NULL);
            check(a.chooser_active ||
                  (a.focus == FOCUS_CONTEXT && a.view.count >= 2),
                  "F12 still resolves definitions");
            if (a.chooser_active)
                key(&a, KEY_ESC, NULL);
            else
                key(&a, KEY_CTRL_F4, NULL);
```

改成：

```c
            check(!a.defs_active,
                  "auto definition list defers to completion");
            key(&a, KEY_F12, NULL);
            check(a.focus == FOCUS_CONTEXT && a.view.count >= 2,
                  "F12 still resolves definitions");
            key(&a, KEY_CTRL_F4, NULL);
```

把：

```c
            check(!a.chooser_active, "accepted duplicate stays non-modal");
```

改成：

```c
            check(!a.defs_active, "accepted duplicate stays non-modal");
```

把测试末尾的：

```c
    {
        size_t ci;
        for (ci = 0; ci < a.chooser_count; ci++)
            free(a.chooser_items[ci].code);
        free(a.chooser_items);
    }
```

改成：

```c
    free(a.defs_items);
```

- [x] **Step 3: 运行测试，确认新断言失败**

Run:

```sh
make clean && make ui_smoke && ./ui_smoke tests/fixtures/demo > /dev/null
```

Expected: 进程非零退出，stderr 出现类似：

```text
FAIL: multiple other-file definitions open candidate list
FAIL: tab focuses definition candidate list
FAIL: down moves definition candidate selection
```

- [x] **Step 4: 在 `app.h` 里删除旧的 chooser 状态**

删除：

```c
typedef struct {
    int sym_index;
    char *code;
} ChooserItem;
```

删除 `App` 里的：

```c
    bool chooser_active;
    ChooserItem *chooser_items;
    size_t chooser_count;
    char chooser_word[128];
    int chooser_sel;
    int chooser_scroll;
```

确认 `defs_*` 字段和 `int app_defs_list_rows(App *a);` 还在。

- [x] **Step 5: 在 `app.c` 顶部替换前向声明**

把：

```c
static void app_chooser_open(App *a, const IntList *defs, const char *word);
```

改成：

```c
static void app_defs_open(App *a, const IntList *defs, const char *word);
static void app_defs_close(App *a);
static void app_defs_fix(App *a);
```

- [x] **Step 6: 用非模态 helper 替换 `symbol_code_snippet()` 和 `app_chooser_*()`**

删除 `src/app.c` 中从 `static char *symbol_code_snippet(Project *p, Symbol *s)` 到
`app_chooser_handle()` 结束的整段代码，替换为：

```c
static void app_show_context_for(App *a, int best, const char *word);

static bool app_defs_same(const App *a, const IntList *defs,
                          const char *word)
{
    size_t i;
    if (!a->defs_active || strcmp(a->defs_word, word) != 0 ||
        a->defs_count != defs->count)
        return false;
    for (i = 0; i < defs->count; i++) {
        if (a->defs_items[i] != defs->items[i])
            return false;
    }
    return true;
}

static void app_defs_close(App *a)
{
    free(a->defs_items);
    a->defs_items = NULL;
    a->defs_count = 0;
    a->defs_active = false;
    a->defs_word[0] = '\0';
    a->defs_sel = 0;
    a->defs_scroll = 0;
    a->pending_info_sym = -1;
    a->pending_info_word[0] = '\0';
}

int app_defs_list_rows(App *a)
{
    int rows;
    if (!a->defs_active || a->defs_count == 0 || a->bottom_h <= 0)
        return 0;
    rows = a->bottom_h / 2;
    if (rows < 1)
        rows = 1;
    if ((size_t)rows > a->defs_count)
        rows = (int)a->defs_count;
    return rows;
}

static void app_defs_fix(App *a)
{
    int rows = app_defs_list_rows(a);
    if (!a->defs_active || a->defs_count == 0) {
        a->defs_sel = 0;
        a->defs_scroll = 0;
        return;
    }
    if (rows < 1)
        rows = 1;
    if (a->defs_sel < 0)
        a->defs_sel = 0;
    if ((size_t)a->defs_sel >= a->defs_count)
        a->defs_sel = (int)a->defs_count - 1;
    if (a->defs_sel < a->defs_scroll)
        a->defs_scroll = a->defs_sel;
    if (a->defs_sel >= a->defs_scroll + rows)
        a->defs_scroll = a->defs_sel - rows + 1;
    if (a->defs_scroll < 0)
        a->defs_scroll = 0;
    if (a->defs_scroll > (int)a->defs_count - rows)
        a->defs_scroll = (int)a->defs_count - rows;
    if (a->defs_scroll < 0)
        a->defs_scroll = 0;
}

static void app_defs_open(App *a, const IntList *defs, const char *word)
{
    size_t i;
    if (app_defs_same(a, defs, word)) {
        app_defs_fix(a);
        return;
    }
    app_defs_close(a);
    a->defs_items = xcalloc(defs->count, sizeof(*a->defs_items));
    for (i = 0; i < defs->count; i++)
        a->defs_items[i] = defs->items[i];
    a->defs_count = defs->count;
    snprintf(a->defs_word, sizeof(a->defs_word), "%s", word);
    a->defs_active = true;
    a->defs_sel = 0;
    a->defs_scroll = 0;
    app_set_status(a, "%lu definitions of '%s' - Tab to inspect, Esc closes",
                   (unsigned long)defs->count, word);
}

static void app_defs_select(App *a)
{
    int best;
    char word[128];
    if (!a->defs_active || a->defs_count == 0)
        return;
    app_defs_fix(a);
    best = a->defs_items[a->defs_sel];
    snprintf(word, sizeof(word), "%s", a->defs_word);
    a->pending_info_sym = best;
    snprintf(a->pending_info_word, sizeof(a->pending_info_word), "%s", word);
    a->info_line = -1;
    a->info_word[0] = '\0';
    app_update_info(a);
    app_show_context_for(a, best, word);
    a->context_sym = best;
    app_set_status(a, "Previewing definition %d/%lu: %s:%d",
                   a->defs_sel + 1, (unsigned long)a->defs_count,
                   a->project.files[a->project.syms[best].file_index].path,
                   a->project.syms[best].line);
}
```

- [x] **Step 7: 让 `app_update_info()` 填充列表而不是打开弹窗**

在 `app_update_info()` 的无词分支开头加入：

```c
    if (!word) {
        app_defs_close(a);
        a->info_valid = false;
```

在 `word` 判空之后、`pending_info_sym` 检查之前加入：

```c
    if (a->defs_active && strcmp(a->defs_word, word) != 0)
        app_defs_close(a);
```

在两个局部变量分支的 `if (lv) {` / `if (find_local_decl(...)) {` 后面各加入：

```c
            app_defs_close(a);
```

把多候选分支：

```c
        if (choice.count > 1) {
            if (app_completion_suppresses_word(a, word)) {
                best = choice.items[0];
            } else {
                app_chooser_open(a, &choice, word);
                intlist_free(&choice);
                free(word);
                return;
            }
        }
```

改成：

```c
        if (choice.count > 1) {
            if (app_completion_suppresses_word(a, word)) {
                app_defs_close(a);
                best = choice.items[0];
            } else {
                app_defs_open(a, &choice, word);
                best = a->defs_items[a->defs_sel];
            }
        } else {
            app_defs_close(a);
        }
```

在 `} else {`（`best < 0` 的兜底分支）开头加入：

```c
        app_defs_close(a);
```

- [x] **Step 8: 让 `app_show_context()` 使用同一份候选**

在 `app_show_context()` 取得 `word` 后加入：

```c
    if (a->defs_active && strcmp(a->defs_word, word) != 0)
        app_defs_close(a);
```

在局部变量分支调用 `app_show_local_context()` 之前加入：

```c
            app_defs_close(a);
```

把：

```c
    if (choice.count > 1) {
        if (app_completion_suppresses_word(a, word)) {
            best = choice.items[0];
        } else {
            app_chooser_open(a, &choice, word);
            intlist_free(&choice);
            free(word);
            return;
        }
    }
    intlist_free(&choice);
```

改成：

```c
    if (choice.count > 1) {
        if (app_completion_suppresses_word(a, word)) {
            app_defs_close(a);
            best = choice.items[0];
        } else {
            app_defs_open(a, &choice, word);
            best = a->defs_items[a->defs_sel];
        }
    } else {
        app_defs_close(a);
    }
    intlist_free(&choice);
```

- [x] **Step 9: 关闭旧模态判断，并在文件/项目切换时清理列表**

在 `app_sync_callflow()` 的条件里删除：

```c
        a->help || a->menu_active || a->chooser_active ||
```

改成：

```c
        a->help || a->menu_active ||
```

在 `completion_context()` 的条件里删除：

```c
        a->help || a->menu_active || a->chooser_active || a->dir_active ||
```

改成：

```c
        a->help || a->menu_active || a->dir_active ||
```

在以下函数开头或现有清理位置加入 `app_defs_close(a);`：

```c
app_open_file_index()
app_open_path()
goto_nav()
app_reload_project()
app_switch_buffer()
app_change_project()
```

其中 `app_change_project()` 里把原来的：

```c
    app_chooser_close(a);
```

改成：

```c
    app_defs_close(a);
```

- [x] **Step 10: 调整 `app_handle_key()`**

删除 `app_handle_key()` 里整段：

```c
    if (a->chooser_active) {
        app_chooser_handle(a, ev);
        return;
    }
```

把 Tab 分支：

```c
    if (ev->code == KEY_TAB) {
        if (a->focus == FOCUS_EDITOR)
            editor_tab(a);
        else
            app_focus_next(a);
        return;
    }
```

改成：

```c
    if (ev->code == KEY_TAB) {
        if (a->focus == FOCUS_EDITOR) {
            if (a->defs_active) {
                a->focus = FOCUS_INFO;
                app_defs_fix(a);
                app_set_status(a,
                    "Definition candidates: Up/Down preview, Esc closes");
            } else {
                editor_tab(a);
            }
        } else {
            app_focus_next(a);
        }
        return;
    }
```

把 Esc 分支：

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

改成：

```c
    if (ev->code == KEY_ESC) {
        if (a->defs_active) {
            app_defs_close(a);
            if (a->focus == FOCUS_INFO)
                a->focus = FOCUS_EDITOR;
            app_set_status(a, "Definition candidates closed");
            return;
        }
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

把 `FOCUS_INFO` 分支：

```c
    case FOCUS_INFO:
        if (ev->code == KEY_ESC || ev->code == KEY_CTRL_F4) {
            a->focus = FOCUS_EDITOR;
        } else if (ev->code == KEY_UP || ev->code == KEY_PGUP ||
                   ev->code == KEY_DOWN || ev->code == KEY_PGDN ||
                   ev->code == KEY_HOME || ev->code == KEY_END) {
```

改成：

```c
    case FOCUS_INFO:
        if (a->defs_active) {
            int rows = app_defs_list_rows(a);
            if (rows < 1)
                rows = 1;
            if (ev->code == KEY_UP) {
                a->defs_sel--;
            } else if (ev->code == KEY_DOWN) {
                a->defs_sel++;
            } else if (ev->code == KEY_PGUP) {
                a->defs_sel -= rows;
            } else if (ev->code == KEY_PGDN) {
                a->defs_sel += rows;
            } else if (ev->code == KEY_HOME) {
                a->defs_sel = 0;
            } else if (ev->code == KEY_END) {
                a->defs_sel = (int)a->defs_count - 1;
            } else if (ev->code == KEY_ENTER) {
                app_defs_select(a);
                break;
            } else {
                break;
            }
            app_defs_fix(a);
            app_defs_select(a);
        } else if (ev->code == KEY_UP || ev->code == KEY_PGUP ||
                   ev->code == KEY_DOWN || ev->code == KEY_PGDN ||
                   ev->code == KEY_HOME || ev->code == KEY_END) {
```

- [x] **Step 11: 删除 `render.c` 里的旧弹窗和遮挡判断**

删除整个 `draw_chooser()` 函数（从 `/* Definition chooser overlay */` 注释到函数结束）。

在 `app_render()` 里删除：

```c
        if (a->project_picker_active && !a->dir_active &&
            !a->menu_active && !a->chooser_active &&
```

改成：

```c
        if (a->project_picker_active && !a->dir_active &&
            !a->menu_active &&
```

删除：

```c
        if (a->chooser_active)
            draw_chooser(a, &out);
```

在光标可见条件里删除：

```c
                              !a->chooser_active && !a->menu_active &&
```

改成：

```c
                              !a->menu_active &&
```

- [x] **Step 12: 删除退出时的 chooser 内存释放**

把：

```c
    {
        size_t ci;
        for (ci = 0; ci < a.chooser_count; ci++)
            free(a.chooser_items[ci].code);
        free(a.chooser_items);
    }
```

改成：

```c
    free(a.defs_items);
```

- [x] **Step 13: 编译并运行 UI smoke**

Run:

```sh
make clean && make ui_smoke && ./ui_smoke tests/fixtures/demo > /dev/null
```

Expected: 退出码 0，stderr 汇总 `failures=0`。

- [x] **Step 14: 提交**

```bash
git add src/app.h src/app.c src/render.c tests/ui_smoke.c
git commit -m "feat: replace definition chooser with candidate list state"
```

---

### Task 2: 在 CODE 面板绘制候选列表和预览

**Files:**
- Modify: `src/render.c`
- Test: `tests/ui_smoke.c`

- [x] **Step 1: 在 `draw_info()` 前新增 `draw_def_row()`**

在 `static void draw_info(App *a, Str *out, int row)` 之前插入：

```c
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
```

- [x] **Step 2: 改造 `draw_info()` 的行映射**

把 `draw_info()` 开头：

```c
    const Theme *t = &a->theme;
    Buffer *ib = a->info_buffer ? a->info_buffer : app_buffer(a);
    int line_count = ib ? (int)buf_line_count(ib) : 0;
    int code_row = row - 2;
    int line = a->info_code_start + a->info_scroll + code_row;
    int digits = 1;
    int n = line_count;
    int gutter;
    int text_w;

    if (a->info_valid && row == 0) {
        draw_info_header(a, out, a->info_kind[0] ? a->info_kind : "SYMBOL",
                         a->info_word);
        return;
    }
    if (a->info_valid && row == 1) {
        draw_info_header(a, out, "DEFINED", a->info_where);
        return;
    }
```

改成：

```c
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

    if (a->defs_active)
        app_defs_fix(a);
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
```

把空状态里的：

```c
        if (row == 0) {
```

改成：

```c
        if (preview_row == 0) {
```

- [x] **Step 3: 修改 CODE 面板标题**

在 `draw_content()` 里找到：

```c
        } else if (row == a->top_h) {
            if (a->info_valid && a->info_word[0])
                snprintf(dlabel, sizeof(dlabel), " \xe2\x86\x95 CODE  %s  %s ",
                         a->info_word, a->info_where);
            else
                snprintf(dlabel, sizeof(dlabel), " \xe2\x86\x95 SYMBOL INFO ");
```

改成：

```c
        } else if (row == a->top_h) {
            if (a->defs_active)
                snprintf(dlabel, sizeof(dlabel),
                         " \xe2\x86\x95 DEFINITIONS  %s (%lu) ",
                         a->defs_word, (unsigned long)a->defs_count);
            else if (a->info_valid && a->info_word[0])
                snprintf(dlabel, sizeof(dlabel), " \xe2\x86\x95 CODE  %s  %s ",
                         a->info_word, a->info_where);
            else
                snprintf(dlabel, sizeof(dlabel), " \xe2\x86\x95 SYMBOL INFO ");
```

- [x] **Step 4: 增加提示行**

在 `draw_hint()` 的 `else if (a->comp_active)` 分支之后加入：

```c
    else if (a->defs_active && a->focus == FOCUS_INFO)
        hint = " DEFINITIONS  Up/Down preview  Enter preview  Esc close ";
```

- [x] **Step 5: 增加列表行数断言**

在 `tests/ui_smoke.c` 的跨文件多定义块中，`app_show_context(&a);` 之后加入：

```c
        {
            int expect = a.bottom_h / 2;
            if (expect < 1)
                expect = 1;
            if ((size_t)expect > a.defs_count)
                expect = (int)a.defs_count;
            check(app_defs_list_rows(&a) == expect,
                  "definition list uses half of the CODE pane");
        }
```

- [x] **Step 6: 编译并运行 UI smoke**

Run:

```sh
make clean && make ui_smoke && ./ui_smoke tests/fixtures/demo > /dev/null
```

Expected: 退出码 0，`failures=0`。

- [x] **Step 7: 提交**

```bash
git add src/render.c tests/ui_smoke.c
git commit -m "feat: render definition candidates in the CODE pane"
```

---

### Task 3: 鼠标选择、滚轮和编译窗口优先级

**Files:**
- Modify: `src/app.c`
- Test: `tests/ui_smoke.c`

- [x] **Step 1: 修改 CODE 面板的滚轮处理**

在 `app_handle_mouse()` 里找到：

```c
            } else if (row > a->top_h) {
                int max_scroll;
                a->focus = FOCUS_INFO;
                app_update_info(a);
                max_scroll = a->info_def_end - a->info_code_start + 1 -
                             SI_MAX(1, a->bottom_h - 2);
                if (max_scroll < 0)
                    max_scroll = 0;
                a->info_scroll += delta;
                if (a->info_scroll < 0)
                    a->info_scroll = 0;
                if (a->info_scroll > max_scroll)
                    a->info_scroll = max_scroll;
            }
```

改成：

```c
            } else if (row > a->top_h) {
                int info_row = row - a->top_h - 1;
                int list_rows = app_defs_list_rows(a);
                a->focus = FOCUS_INFO;
                if (a->defs_active && info_row >= 0 &&
                    info_row < list_rows) {
                    a->defs_sel += button == 64 ? -1 : 1;
                    app_defs_fix(a);
                    app_defs_select(a);
                } else {
                    int max_scroll;
                    app_update_info(a);
                    max_scroll = a->info_def_end - a->info_code_start + 1 -
                                 SI_MAX(1, a->bottom_h - 2);
                    if (max_scroll < 0)
                        max_scroll = 0;
                    a->info_scroll += delta;
                    if (a->info_scroll < 0)
                        a->info_scroll = 0;
                    if (a->info_scroll > max_scroll)
                        a->info_scroll = max_scroll;
                }
            }
```

- [x] **Step 2: 修改 CODE 面板的左键点击处理**

把：

```c
        } else if (row > a->top_h) {
            long now = (long)time(NULL);
            bool dbl = a->focus == FOCUS_INFO &&
                       a->info_click_time > 0 &&
                       now - a->info_click_time <= 1 &&
                       abs(x - a->info_click_x) <= 2 &&
                       abs(y - a->info_click_y) <= 2;
            a->focus = FOCUS_INFO;
            a->info_click_time = now;
            a->info_click_x = x;
            a->info_click_y = y;
            if (dbl)
                app_jump_info_definition(a);
            else
                app_set_status(a,
                    "Symbol info selected: double-click to edit definition");
        }
```

改成：

```c
        } else if (row > a->top_h) {
            long now = (long)time(NULL);
            bool dbl = a->focus == FOCUS_INFO &&
                       a->info_click_time > 0 &&
                       now - a->info_click_time <= 1 &&
                       abs(x - a->info_click_x) <= 2 &&
                       abs(y - a->info_click_y) <= 2;
            int info_row = row - a->top_h - 1;
            int list_rows = app_defs_list_rows(a);
            a->focus = FOCUS_INFO;
            if (a->defs_active && info_row >= 0 &&
                info_row < list_rows) {
                int idx = a->defs_scroll + info_row;
                if (idx >= 0 && (size_t)idx < a->defs_count) {
                    a->defs_sel = idx;
                    app_defs_fix(a);
                    app_defs_select(a);
                }
                a->info_click_time = now;
                a->info_click_x = x;
                a->info_click_y = y;
                if (dbl)
                    app_jump_info_definition(a);
            } else {
                a->info_click_time = now;
                a->info_click_x = x;
                a->info_click_y = y;
                if (dbl)
                    app_jump_info_definition(a);
                else
                    app_set_status(a,
                        "Symbol info selected: double-click to edit definition");
            }
        }
```

- [x] **Step 3: 在 UI smoke 中覆盖鼠标、滚轮和编译优先级**

在 Task 1/2 的跨文件多定义块里，`key(&a, KEY_ESC, NULL);` 之前插入：

```c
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
            mx = a.lw + 3;
            my = a.content_top + a.top_h + 2;
            app_handle_mouse_event(&a, mx, my, 0, false);
            check(a.focus == FOCUS_INFO,
                  "mouse click focuses definition candidate list");
            check(a.defs_sel == 1,
                  "mouse click selects second definition candidate");
            app_handle_mouse_event(&a, mx, my, 64, false);
            check(a.defs_sel == 0,
                  "wheel moves definition candidate selection");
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
```

- [x] **Step 4: 编译并运行 UI smoke**

Run:

```sh
make ui_smoke && ./ui_smoke tests/fixtures/demo > /dev/null
```

Expected: 退出码 0，`failures=0`。

- [x] **Step 5: 提交**

```bash
git add src/app.c tests/ui_smoke.c
git commit -m "feat: handle mouse and compile priority for definition candidates"
```

---

### Task 4: README 与完整验证

**Files:**
- Modify: `README.md`

- [x] **Step 1: 更新 CALL FLOW 说明**

把：

```markdown
- same-named functions trigger a `SELECT DEFINITION` chooser;
```

改成：

```markdown
- same-named definitions appear as a non-modal candidate list in the CODE panel;
  `Tab` focuses it from the editor, `Up` / `Down` previews each candidate, and
  `Esc` closes it;
```

- [x] **Step 2: 更新 CODE 面板说明**

在 “Symbol info / CODE panel” 的列表中，把：

```markdown
- Shows the current symbol's kind, defining file, defining line, and source snippet.
```

改成：

```markdown
- Shows the current symbol's kind, defining file, defining line, and source snippet.
- When several definitions share the current name, the CODE panel shows a candidate
  list above the preview. `Tab` from the editor focuses the list, `Up` / `Down`
  switches the preview and CALL FLOW, `Enter` only previews, `Esc` closes the list,
  and double-click jumps to the selected definition.
```

- [x] **Step 3: 更新键盘表**

在 “Panels and navigation” 表格后的说明里加入：

```markdown
While the editor has focus, `Tab` inserts a tab. When a definition candidate list is
active, `Tab` focuses that list instead; `Esc` closes the list and returns to editing.
```

- [x] **Step 4: 更新限制说明**

把：

```markdown
- For long functions and type definitions, the CODE preview shows only a window; scroll
  with the wheel / `PgUp` / `PgDn`.
```

改成：

```markdown
- For long functions and type definitions, the CODE preview shows only a window; scroll
  with the wheel / `PgUp` / `PgDn`.
- The definition candidate list follows the cursor and never opens a modal window; it
  also does not take keys away from the compile output window.
```

- [x] **Step 5: 完整构建与测试**

Run:

```sh
make clean && make -j
make test
```

Expected:

- 构建成功；除既有 `-Wformat-truncation` 警告外没有新警告。
- `test_core`、`test_keys`、`ui_smoke` 全部通过，`failures=0`。

- [x] **Step 6: 提交**

```bash
git add README.md
git commit -m "docs: describe the definition candidate list"
```

---

## Self-Review

- **Spec coverage:**
  - 非模态状态与数据流：Task 1。
  - CODE 面板列表 + 预览布局：Task 2。
  - Tab / Up / Down / Enter / Esc：Task 1。
  - 鼠标单击、双击、滚轮：Task 3。
  - 编译窗口优先级：Task 3。
  - 文件/项目切换清理：Task 1 Step 9。
  - 补全抑制：Task 1 Step 7/8 保留原逻辑。
  - README：Task 4。
- **Placeholder scan:** 没有 TBD/TODO；每个代码步骤都给出完整片段。
- **Type consistency:** `defs_items` 为 `int *`，`defs_count` 为 `size_t`，
  `app_defs_list_rows()` 在 `app.h` 声明、`app.c` 定义、`render.c` 调用；
  `app_defs_open/close/fix/select` 名称在各任务中一致。
- **Esc 行为一致性:** `app_defs_close()` 不清空 `info_line` / `info_word`，
  因此关闭后同一行同一标识符的自动刷新会命中 `app_update_info()` 早退，不会
  立刻重开列表；这与 spec 第 5.4 节一致。
