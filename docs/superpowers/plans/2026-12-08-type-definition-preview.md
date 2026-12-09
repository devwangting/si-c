# 类型定义完整预览 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 选中 struct/union/enum/class/typedef 时，CODE 面板显示完整类型定义，并按面板高度裁剪、可滚动。

**Architecture:** 只在 `app_update_info()` 里扩展类型符号的预览范围：聚合类型从 `Symbol.line` 到 `Symbol.end_line`，typedef 先用一个小助手向上扫描 `typedef`/`using` 起始行。渲染和滚动逻辑已按 `info_code_start` / `info_def_end` 工作，无需改动。

**Tech Stack:** C11 + POSIX；测试使用 `tests/ui_smoke.c` 和 `make test`。

> 备注：当前工作目录不是 git 仓库，无法执行 commit 步骤；每个任务以运行对应测试作为收尾。

---

## File Structure

- `src/app.c`
  - 新增 `line_starts_with_word()`、`type_preview_start()`、`symbol_is_user_type()` 三个静态 helper。
  - 修改 `app_update_info()` 中 `best >= 0` 分支：加载 `info_buffer` 后，对用户类型覆盖 `info_code_start` / `info_def_end`。
- `tests/ui_smoke.c`
  - 在现有类型/函数预览用例之后新增三个断言块：多行 class、匿名 typedef、滚动上限。
- `README.md`
  - 更新 “Symbol info / CODE panel” 与限制说明。

不修改 `src/index.c`、`src/index.h`、`src/render.c`，不改变缓存格式。

---

### Task 1: 先写失败测试（多行类型、typedef 回溯、滚动）

**Files:**
- Modify: `tests/ui_smoke.c`（在现有 `helper` 函数预览块之后，约 line 468 之后）
- Test: `tests/ui_smoke.c`

- [x] **Step 1: 在函数预览测试块之后插入类型预览测试**

在 `tests/ui_smoke.c` 中找到这一段：

```c
        a.focus = FOCUS_EDITOR;
        app_sync_callflow(&a);
        check(a.view.kind == VIEW_CONTEXT, "context follows cursor");
        check(strstr(a.view.title, "helper") != NULL,
              "context title has symbol");
        check(a.view.count > 1, "context has caller route");
        app_render(&a); /* exercise the CALL FLOW graph renderer */
    }
```

在它的右花括号之后插入：

```c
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
```

- [x] **Step 2: 运行测试，确认新断言失败**

Run:

```sh
make ui_smoke && ./ui_smoke tests/fixtures/demo > /dev/null
```

Expected: 进程以非零状态退出，stderr 出现类似：

```text
FAIL: type preview spans the full class definition
FAIL: type preview scrolls across the full definition
FAIL: typedef preview starts at the typedef line
```

如果 `class Thing` 找不到，说明 fixture 或当前缓冲区被前面的用例切换过；确认此时活动文件是 `main.c`（前面的用例在 line 307 左右切回 `main.c`）。

- [x] **Step 3: 确认测试辅助函数可用**

检查 `tests/ui_smoke.c` 顶部已经包含：

```c
#include "si.h"
#include "app.h"
```

并确认 `key()`、`check()` 定义在 line 18-35。它们已存在，不需要新增。

---

### Task 2: 实现类型预览范围

**Files:**
- Modify: `src/app.c`（`member_parent_symbol()` 之后、`app_update_info()` 之前）

- [x] **Step 1: 新增三个静态 helper**

在 `src/app.c` 中找到：

```c
static int member_parent_symbol(Project *p, const Symbol *member)
{
    ...
}
```

在它的右花括号之后、`void app_update_info(App *a)` 之前插入：

```c
static bool symbol_is_user_type(SymbolKind kind)
{
    return kind == SYM_STRUCT || kind == SYM_UNION || kind == SYM_ENUM ||
           kind == SYM_CLASS || kind == SYM_TYPEDEF;
}

static bool line_starts_with_word(Buffer *b, int line0, const char *word)
{
    size_t start;
    size_t end;
    size_t n;
    size_t wlen = strlen(word);

    if (!b || line0 < 0 || (size_t)line0 >= buf_line_count(b))
        return false;
    start = buf_line_start(b, line0);
    end = buf_line_content_end(b, line0);
    while (start < end && (b->data[start] == ' ' || b->data[start] == '\t'))
        start++;
    n = end - start;
    if (n < wlen || memcmp(b->data + start, word, wlen) != 0)
        return false;
    return n == wlen || b->data[start + wlen] == ' ' ||
           b->data[start + wlen] == '\t';
}

static int type_preview_start(Buffer *ib, const Symbol *s)
{
    const char *word = NULL;
    int line;

    if (!s)
        return 1;
    if (s->kind == SYM_STRUCT || s->kind == SYM_UNION ||
        s->kind == SYM_ENUM || s->kind == SYM_CLASS)
        return s->line;
    if (!ib || s->kind != SYM_TYPEDEF)
        return s->line;
    if (s->signature && strncmp(s->signature, "typedef", 7) == 0)
        word = "typedef";
    else if (s->signature && strncmp(s->signature, "using", 5) == 0)
        word = "using";
    if (!word)
        return s->line;
    for (line = s->line; line >= 1; line--) {
        if (line_starts_with_word(ib, line - 1, word))
            return line;
    }
    return s->line;
}
```

注意：`buf_line_start()` / `buf_line_content_end()` 的行号是 0-based，而 `Symbol.line` 是 1-based，所以调用时传 `line - 1`。

- [x] **Step 2: 在 `app_update_info()` 的类型分支里使用完整范围**

在 `src/app.c` 中找到：

```c
    if (best >= 0) {
        Symbol *s = &a->project.syms[best];
        a->info_def_file = s->file_index;
        a->info_def_line = s->line;
        a->info_def_end = s->kind == SYM_FUNCTION ? s->end_line
                                                  : s->line + 2;
        a->info_code_start = s->line;
        if (s->kind != SYM_FUNCTION && a->info_code_start > 1)
            a->info_code_start--;
        if (s->file_index != fi) {
            char *err = NULL;
            a->info_buffer = buf_open(a->project.files[s->file_index].path,
                                      &err);
            free(err);
        }
```

把这段替换为：

```c
    if (best >= 0) {
        Symbol *s = &a->project.syms[best];
        a->info_def_file = s->file_index;
        a->info_def_line = s->line;
        a->info_def_end = s->kind == SYM_FUNCTION ? s->end_line
                                                  : s->line + 2;
        a->info_code_start = s->line;
        if (s->kind != SYM_FUNCTION && a->info_code_start > 1)
            a->info_code_start--;
        if (s->file_index != fi) {
            char *err = NULL;
            a->info_buffer = buf_open(a->project.files[s->file_index].path,
                                      &err);
            free(err);
        }
        if (symbol_is_user_type(s->kind)) {
            Buffer *ib = a->info_buffer;
            int start;
            if (!ib && s->file_index == fi)
                ib = b;
            start = type_preview_start(ib, s);
            a->info_code_start = start;
            a->info_def_end = s->end_line > start ? s->end_line : start;
        }
```

必须在 `info_buffer` 加载之后计算，跨文件 typedef 才能扫描到定义文件内容。

- [x] **Step 3: 编译并运行 ui_smoke**

Run:

```sh
make ui_smoke && ./ui_smoke tests/fixtures/demo > /dev/null
```

Expected: 退出码 0，stderr 的汇总行显示 `checks` 增加且 `failures=0`。

- [x] **Step 4: 检查没有新增编译警告**

Run:

```sh
make clean && make -j
```

Expected: 构建成功。允许既有 `-Wformat-truncation` 警告，但不应出现新的 warning。

---

### Task 3: 更新 README

**Files:**
- Modify: `README.md:371-379`
- Modify: `README.md:529-530`

- [x] **Step 1: 更新 CODE 面板说明**

把：

```markdown
- Shows the current symbol's kind, defining file, defining line, and source snippet.
- The file location and identifiers in the defining code use a highlighted background.
- Long functions can be scrolled with `PgUp` / `PgDn` / the wheel; the two identity lines
  at the top stay visible.
```

改成：

```markdown
- Shows the current symbol's kind, defining file, defining line, and source snippet.
- Type definitions (struct / union / enum / class / typedef) show their full declaration
  body, clipped to the panel height and scrollable when longer.
- The file location and identifiers in the defining code use a highlighted background.
- Long functions and type definitions can be scrolled with `PgUp` / `PgDn` / the wheel;
  the two identity lines at the top stay visible.
```

- [x] **Step 2: 更新限制说明**

把：

```markdown
- For very long functions, the CODE preview shows only a window; scroll with the wheel /
  `PgUp` / `PgDn`.
```

改成：

```markdown
- For long functions and type definitions, the CODE preview shows only a window; scroll
  with the wheel / `PgUp` / `PgDn`.
```

---

### Task 4: 完整验证

**Files:**
- Test: `test_core`、`test_keys`、`ui_smoke`

- [x] **Step 1: 运行完整测试**

Run:

```sh
make test
```

Expected:

- `test_core` 全部通过，退出码 0。
- `test_keys` 全部通过，退出码 0。
- `ui_smoke` 全部通过，退出码 0；`failures=0`。

- [x] **Step 2: 手动冒烟（可选）**

Run:

```sh
./si tests/fixtures/demo
```

Expected: 在 `main.c` 的 `class Thing` 或 `CompletionAnon` 上移动光标，CODE 面板显示完整类型定义；面板较矮时可用 `PgDn` / 滚轮看到后面的成员和 `}` / `;`。

---

## Self-Review

- **Spec coverage：** 聚合类型完整范围（Task 2 Step 2）、typedef 回溯（Task 2 Step 1）、面板高度裁剪与滚动（renderer 已实现，Task 1 断言 `info_scroll`）、符号名高亮不变（`info_def_line` 未改）、非类型符号不变（仅 `symbol_is_user_type()` 分支覆盖）、README（Task 3）、测试（Task 1、Task 4）均有任务对应。
- **Placeholder scan：** 没有 TBD/TODO/“类似 Task N”；每个代码步骤都给了完整片段。
- **Type consistency：** `type_preview_start(Buffer *, const Symbol *)`、`symbol_is_user_type(SymbolKind)`、`line_starts_with_word(Buffer *, int, const char *)` 在测试和实现中引用一致；`buf_line_start()` 的 0-based 行号已明确说明。
