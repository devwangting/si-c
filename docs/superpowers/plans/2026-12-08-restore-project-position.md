# Restore Per-Project File and Cursor Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Remember the active file and cursor byte offset for each project, and restore them when that project is opened again.

**Architecture:** Extend `~/.si-c-state` with one `pos=<root>\t<file>\t<cursor>` line per project, backed by a small LRU-style `StatePosList` in `util.c`. `App` owns the loaded list; startup, project switches, the recent-project picker, and `Ctrl+O` all go through the same restore helper before falling back to `main.c` / the first file.

**Tech Stack:** C11, POSIX, existing `si-c` utilities (`Str`, `StrList`, `path_abs`, `path_is_file`, `project_file_index_of_path`), no third-party dependencies.

---

## File Structure

| File | Responsibility |
| --- | --- |
| `src/si.h` | `SI_MAX_STATE_POSITIONS`, `StatePos`, `StatePosList`, new state API signatures |
| `src/util.c` | Position list storage, escaping, `pos=` parsing/serialization, legacy synthesis |
| `src/app.h` | `App.positions`, exported `app_restore_project_position()` |
| `src/app.c` | Remember/restore helpers, startup restore, project-switch restore, save/cleanup |
| `tests/test_core.c` | `state_load` / `state_save` / position list unit tests |
| `tests/ui_smoke.c` | `app_restore_project_position()` behavior against `tests/fixtures/demo` |
| `README.md` | User-facing restoration behavior and updated limitation |
| `AGENTS.md` | Developer-facing state-file and startup notes |

---

### Task 1: Add per-project position storage to the state layer

**Files:**
- Modify: `src/si.h:23-33` (constants), `src/si.h:109-113` (state API)
- Modify: `src/util.c:739-852` (`state_path` / `state_load` / `state_save` area)
- Modify: `src/app.c:8754` and `src/app.c:5359-5365` (minimal call-site updates only, pass `NULL`)
- Test: `tests/test_core.c:679-787` (`test_state`)

- [ ] **Step 1: Replace `test_state()` with the new expected behavior**

Replace the whole `static void test_state(void)` function in `tests/test_core.c` with:

```c
static void test_state(void)
{
    const char *tmp = getenv("TMPDIR");
    char tmpl[1024];
    char *home;
    char *old_home = getenv("HOME") ? xstrdup(getenv("HOME")) : NULL;
    char *path;
    StrList recent;

    snprintf(tmpl, sizeof(tmpl), "%s/si-state-XXXXXX",
             tmp && *tmp ? tmp : "/tmp");
    home = mkdtemp(tmpl);
    check(home != NULL, "state temp home");
    if (!home) {
        free(old_home);
        return;
    }
    setenv("HOME", home, 1);
    path = state_path();
    remove(path);

    strlist_init(&recent);
    strlist_push(&recent, "/tmp/si-project-a");
    strlist_push(&recent, "/tmp/si-project-b");
    check(state_save("/tmp/si-project-a", "/tmp/si-project-a/main.c",
                     12, 3, 4, &recent, NULL),
          "state save with history");
    {
        char *saved_root = NULL;
        char *saved_file = NULL;
        int cursor = -1;
        StrList loaded;
        strlist_init(&loaded);
        check(state_load(&saved_root, &saved_file, &cursor, &loaded, NULL),
              "state load with history");
        check(saved_root &&
                  strcmp(saved_root, "/tmp/si-project-a") == 0,
              "state root");
        check(saved_file &&
                  strcmp(saved_file, "/tmp/si-project-a/main.c") == 0,
              "state file");
        check(cursor == 12, "state cursor");
        check(loaded.count == 2, "state recent count");
        check(loaded.count > 0 &&
                  strcmp(loaded.items[0], "/tmp/si-project-a") == 0,
              "state recent order");
        check(loaded.count > 1 &&
                  strcmp(loaded.items[1], "/tmp/si-project-b") == 0,
              "state recent second");
        free(saved_root);
        free(saved_file);
        strlist_free(&loaded);
    }
    check(state_save(NULL, NULL, 0, 0, 0, &recent, NULL),
          "state save without project");
    {
        char *saved_root = NULL;
        StrList loaded;
        strlist_init(&loaded);
        check(state_load(&saved_root, NULL, NULL, &loaded, NULL),
              "state load without project");
        check(saved_root == NULL, "empty state root");
        check(loaded.count == 2, "empty state keeps history");
        free(saved_root);
        strlist_free(&loaded);
    }
    {
        StrList dup;
        StrList loaded;
        strlist_init(&dup);
        strlist_push(&dup, "/tmp/si-project-a");
        strlist_push(&dup, "/tmp/si-project-a");
        check(state_save(NULL, NULL, 0, 0, 0, &dup, NULL),
              "state save duplicate history");
        strlist_init(&loaded);
        check(state_load(NULL, NULL, NULL, &loaded, NULL),
              "state load duplicate history");
        check(loaded.count == 1, "state history deduplicated");
        strlist_free(&dup);
        strlist_free(&loaded);
    }
    {
        FILE *f = fopen(path, "wb");
        StrList loaded;
        check(f != NULL, "legacy state writable");
        if (f) {
            fprintf(f, "root=/tmp/si-legacy\nfile=\ncursor=0\n");
            fclose(f);
        }
        strlist_init(&loaded);
        check(state_load(NULL, NULL, NULL, &loaded, NULL),
              "legacy state load");
        check(loaded.count == 1 &&
                  strcmp(loaded.items[0], "/tmp/si-legacy") == 0,
              "legacy root becomes recent");
        strlist_free(&loaded);
    }
    {
        StatePosList positions;
        const StatePos *p;
        size_t i;

        state_positions_init(&positions);
        state_position_set(&positions, "/tmp/si-project-a",
                           "/tmp/si-project-a/main.c", 12);
        state_position_set(&positions, "/tmp/si-project-b",
                           "/tmp/si-project-b/util.c", 7);
        check(positions.count == 2, "position list count");
        check(state_save("/tmp/si-project-a", "/tmp/si-project-a/main.c",
                         12, 0, 0, &recent, &positions),
              "state save positions");
        {
            StatePosList loaded;
            state_positions_init(&loaded);
            check(state_load(NULL, NULL, NULL, NULL, &loaded),
                  "state load positions");
            check(loaded.count == 2, "position round-trip count");
            p = state_position_find(&loaded, "/tmp/si-project-a");
            check(p != NULL && p->cursor == 12 && p->file &&
                      strcmp(p->file, "/tmp/si-project-a/main.c") == 0,
                  "position a round-trip");
            p = state_position_find(&loaded, "/tmp/si-project-b");
            check(p != NULL && p->cursor == 7 && p->file &&
                      strcmp(p->file, "/tmp/si-project-b/util.c") == 0,
                  "position b round-trip");
            state_position_set(&loaded, "/tmp/si-project-a",
                               "/tmp/si-project-a/util.h", 99);
            p = state_position_find(&loaded, "/tmp/si-project-a");
            check(loaded.count == 2 && p && p->cursor == 99 && p->file &&
                      strcmp(p->file, "/tmp/si-project-a/util.h") == 0,
                  "position overwrite updates and keeps count");
            state_positions_free(&loaded);
        }
        state_position_set(&positions, "/tmp/si-special%root",
                           "/tmp/si-special/a\tb%c.c", 5);
        check(state_save(NULL, NULL, 0, 0, 0, &recent, &positions),
              "state save escaped positions");
        {
            StatePosList loaded;
            state_positions_init(&loaded);
            check(state_load(NULL, NULL, NULL, NULL, &loaded),
                  "state load escaped positions");
            p = state_position_find(&loaded, "/tmp/si-special%root");
            check(p != NULL && p->cursor == 5 && p->file &&
                      strcmp(p->file, "/tmp/si-special/a\tb%c.c") == 0,
                  "position special characters round-trip");
            state_positions_free(&loaded);
        }
        {
            StatePosList many;
            char *newest;
            state_positions_init(&many);
            for (i = 0; i < SI_MAX_STATE_POSITIONS + 3; i++) {
                char *root = xasprintf("/tmp/si-cap-%lu",
                                       (unsigned long)i);
                char *file = xasprintf("%s/main.c", root);
                state_position_set(&many, root, file, (int)i);
                free(root);
                free(file);
            }
            check(many.count == SI_MAX_STATE_POSITIONS,
                  "position list is capped");
            check(state_position_find(&many, "/tmp/si-cap-0") == NULL,
                  "oldest position is evicted");
            newest = xasprintf("/tmp/si-cap-%lu",
                               (unsigned long)(SI_MAX_STATE_POSITIONS + 2));
            check(state_position_find(&many, newest) != NULL,
                  "newest position survives");
            free(newest);
            state_positions_free(&many);
        }
        {
            FILE *f = fopen(path, "wb");
            StatePosList loaded;
            check(f != NULL, "legacy position state writable");
            if (f) {
                fprintf(f, "root=/tmp/si-legacy-pos\n"
                           "file=/tmp/si-legacy-pos/main.c\n"
                           "cursor=42\n");
                fclose(f);
            }
            state_positions_init(&loaded);
            check(state_load(NULL, NULL, NULL, NULL, &loaded),
                  "legacy position state load");
            p = state_position_find(&loaded, "/tmp/si-legacy-pos");
            check(p != NULL && p->cursor == 42 && p->file &&
                      strcmp(p->file, "/tmp/si-legacy-pos/main.c") == 0,
                  "legacy position is synthesized");
            state_positions_free(&loaded);
        }
        {
            FILE *f = fopen(path, "wb");
            StatePosList loaded;
            state_positions_init(&loaded);
            check(f != NULL, "malformed position state writable");
            if (f) {
                fprintf(f, "pos=bad-without-tabs\n"
                           "root=/tmp/si-malformed\n"
                           "file=/tmp/si-malformed/main.c\n"
                           "cursor=9\n");
                fclose(f);
            }
            check(state_load(NULL, NULL, NULL, NULL, &loaded),
                  "malformed position state load");
            check(state_position_find(&loaded, "/tmp/si-malformed") != NULL,
                  "malformed pos line does not hide legacy record");
            state_positions_free(&loaded);
        }
        check(state_save(NULL, NULL, 0, 0, 0, &recent, &positions),
              "state save keeps positions without project");
        {
            StatePosList loaded;
            state_positions_init(&loaded);
            check(state_load(NULL, NULL, NULL, NULL, &loaded),
                  "state load keeps positions without project");
            check(loaded.count >= 3,
                  "positions survive empty project save");
            state_positions_free(&loaded);
        }
        state_positions_free(&positions);
    }

    remove(path);
    strlist_free(&recent);
    free(path);
    if (old_home)
        setenv("HOME", old_home, 1);
    else
        unsetenv("HOME");
    free(old_home);
    rmdir(home);
}
#endif
```

- [ ] **Step 2: Run the test to verify it fails**

Run:

```sh
make test_core
```

Expected: compilation fails because `StatePosList`, `state_positions_init`, `state_position_set`, `state_position_find`, `SI_MAX_STATE_POSITIONS`, and the 5-argument `state_load` do not exist yet.

- [ ] **Step 3: Add the public types and signatures to `src/si.h`**

Add the constant next to the other limits:

```c
#define SI_MAX_STATE_POSITIONS 64
```

Replace the current state declarations:

```c
/* Last project/editor position and recent project history. */
char *state_path(void);
bool state_load(char **root, char **file, int *cursor, StrList *recent);
bool state_save(const char *root, const char *file, int cursor,
                int scroll_line, int scroll_col, const StrList *recent);
```

with:

```c
/* Last project/editor position and recent project history. */
char *state_path(void);

typedef struct {
    char *root;
    char *file;
    int cursor;
} StatePos;

typedef struct {
    StatePos *items;
    size_t count;
    size_t cap;
} StatePosList;

void state_positions_init(StatePosList *l);
void state_positions_free(StatePosList *l);
const StatePos *state_position_find(const StatePosList *l, const char *root);
void state_position_set(StatePosList *l, const char *root, const char *file,
                        int cursor);

bool state_load(char **root, char **file, int *cursor, StrList *recent,
                StatePosList *positions);
bool state_save(const char *root, const char *file, int cursor,
                int scroll_line, int scroll_col, const StrList *recent,
                const StatePosList *positions);
```

- [ ] **Step 4: Add the position list and escaping helpers to `src/util.c`**

Insert this block after `state_path()` and before `state_load()`:

```c
/* ------------------------------------------------------------------ */
/* Per-project saved positions                                         */
/* ------------------------------------------------------------------ */

void state_positions_init(StatePosList *l)
{
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

void state_positions_free(StatePosList *l)
{
    size_t i;
    if (!l)
        return;
    for (i = 0; i < l->count; i++) {
        free(l->items[i].root);
        free(l->items[i].file);
    }
    free(l->items);
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

const StatePos *state_position_find(const StatePosList *l, const char *root)
{
    char *abs;
    size_t i;
    if (!l || !root || !*root)
        return NULL;
    abs = path_abs(root);
    for (i = 0; i < l->count; i++) {
        if (l->items[i].root &&
            (strcmp(l->items[i].root, abs) == 0 ||
             strcmp(l->items[i].root, root) == 0)) {
            free(abs);
            return &l->items[i];
        }
    }
    free(abs);
    return NULL;
}

static bool state_pos_append(StatePosList *l, const char *root,
                             const char *file, int cursor)
{
    char *abs;
    if (!l || !root || !*root || !file || !*file)
        return false;
    if (l->count >= SI_MAX_STATE_POSITIONS)
        return false;
    abs = path_abs(root);
    if (state_position_find(l, abs)) {
        free(abs);
        return false;
    }
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->items = xrealloc(l->items, l->cap * sizeof(*l->items));
    }
    l->items[l->count].root = abs;
    l->items[l->count].file = xstrdup(file);
    l->items[l->count].cursor = cursor > 0 ? cursor : 0;
    l->count++;
    return true;
}

void state_position_set(StatePosList *l, const char *root, const char *file,
                        int cursor)
{
    char *abs;
    size_t i;
    if (!l || !root || !*root || !file || !*file)
        return;
    abs = path_abs(root);
    for (i = 0; i < l->count; i++) {
        if (l->items[i].root && strcmp(l->items[i].root, abs) == 0) {
            free(l->items[i].root);
            free(l->items[i].file);
            memmove(&l->items[i], &l->items[i + 1],
                    (l->count - i - 1) * sizeof(*l->items));
            l->count--;
            break;
        }
    }
    if (l->count >= SI_MAX_STATE_POSITIONS) {
        size_t last = SI_MAX_STATE_POSITIONS - 1;
        free(l->items[last].root);
        free(l->items[last].file);
        l->count = last;
    }
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->items = xrealloc(l->items, l->cap * sizeof(*l->items));
    }
    memmove(&l->items[1], &l->items[0], l->count * sizeof(*l->items));
    l->items[0].root = abs;
    l->items[0].file = xstrdup(file);
    l->items[0].cursor = cursor > 0 ? cursor : 0;
    l->count++;
}

static char *state_escape(const char *s)
{
    Str out;
    str_init(&out);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '%')
            str_puts(&out, "%25");
        else if (c == '\t')
            str_puts(&out, "%09");
        else if (c == '\r')
            str_puts(&out, "%0D");
        else if (c == '\n')
            str_puts(&out, "%0A");
        else
            str_putc(&out, (char)c);
    }
    if (!out.data)
        out.data = xstrdup("");
    return out.data;
}

static int state_hex_value(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static char *state_unescape(const char *s)
{
    Str out;
    str_init(&out);
    while (*s) {
        int hi;
        int lo;
        if (s[0] == '%' && (hi = state_hex_value((unsigned char)s[1])) >= 0 &&
            (lo = state_hex_value((unsigned char)s[2])) >= 0) {
            str_putc(&out, (char)((hi << 4) | lo));
            s += 3;
        } else {
            str_putc(&out, *s++);
        }
    }
    if (!out.data)
        out.data = xstrdup("");
    return out.data;
}
```

- [ ] **Step 5: Parse `pos=` lines and synthesize the legacy record in `state_load()`**

Change the signature to:

```c
bool state_load(char **root, char **file, int *cursor, StrList *recent,
                StatePosList *positions)
```

Add this branch after the existing `cursor=` branch and before `recent=`:

```c
        } else if (positions && strncmp(line, "pos=", 4) == 0) {
            char *copy = xstrdup(line + 4);
            char *tab1 = strchr(copy, '\t');
            char *tab2 = tab1 ? strchr(tab1 + 1, '\t') : NULL;
            if (tab1 && tab2) {
                char *rtext;
                char *ftext;
                *tab1 = '\0';
                *tab2 = '\0';
                rtext = state_unescape(copy);
                ftext = state_unescape(tab1 + 1);
                state_pos_append(positions, rtext, ftext,
                                 atoi(tab2 + 1));
                free(rtext);
                free(ftext);
            }
            free(copy);
        } else if (recent && strncmp(line, "recent=", 7) == 0) {
```

Then, immediately before the existing `if (r && *r) {` block (after the legacy `recent=` migration block), add:

```c
    /*
     * Older state files have no pos= lines.  Turn the legacy last-project
     * fields into one position record so the first launch after upgrading
     * still restores the file and cursor.
     */
    if (positions && r && *r && fn && *fn)
        state_pos_append(positions, r, fn, cur);
```

Finally, replace:

```c
    if (recent && recent->count > 0)
        ok = true;
```

with:

```c
    if (recent && recent->count > 0)
        ok = true;
    if (positions && positions->count > 0)
        ok = true;
```

- [ ] **Step 6: Write `pos=` lines in `state_save()`**

Change the signature to:

```c
bool state_save(const char *root, const char *file, int cursor,
                int scroll_line, int scroll_col, const StrList *recent,
                const StatePosList *positions)
```

After the `recent=` loop and before `ok = fflush(f) == 0;`, add:

```c
    if (positions) {
        for (i = 0; i < positions->count; i++) {
            const StatePos *p = &positions->items[i];
            char *er;
            char *ef;
            if (!p->root || !p->file)
                continue;
            er = state_escape(p->root);
            ef = state_escape(p->file);
            fprintf(f, "pos=%s\t%s\t%d\n", er, ef,
                    p->cursor > 0 ? p->cursor : 0);
            free(er);
            free(ef);
        }
    }
```

- [ ] **Step 7: Update the two existing `app.c` call sites so the tree still builds**

At `src/app.c:8754`, change:

```c
    state_load(NULL, NULL, NULL, &a.recent_projects);
```

to:

```c
    state_load(NULL, NULL, NULL, &a.recent_projects, NULL);
```

In `app_save_state()`, change the final argument list to pass `NULL` for now:

```c
    state_save(a->project.root, b ? b->path : NULL, b ? b->cursor : 0,
               b ? b->scroll_line : 0, b ? b->scroll_col : 0,
               &a->recent_projects, NULL);
```

- [ ] **Step 8: Build and run the core tests**

Run:

```sh
make clean && make -j
make test_core && ./test_core tests/fixtures/demo
```

Expected: build succeeds with no new warnings, `test_core` prints `N checks, 0 failures` with `N` larger than 364.

- [ ] **Step 9: Commit**

```sh
git add src/si.h src/util.c src/app.c tests/test_core.c
git commit -m "feat: store per-project cursor positions in state file"
```

---

### Task 2: Restore positions when opening or switching projects

**Files:**
- Modify: `src/app.h:143-148` (`App.positions`) and `src/app.h:384-400` (exported helper)
- Modify: `src/app.c:5359-5500` (`app_save_state` / `app_change_project` helpers)
- Modify: `src/app.c:8735-8847` (`ui_run` startup and cleanup)
- Test: `tests/ui_smoke.c:100-117`, `tests/ui_smoke.c:1634-1648`, `tests/ui_smoke.c:1938-1943`

- [ ] **Step 1: Add the `App` field and exported declaration to `src/app.h`**

In `App`, next to `recent_projects`:

```c
typedef struct {
    Project project;
    StrList recent_projects;
    StatePosList positions;
    StrList globals;
```

After the declaration of `app_rebuild_globals`:

```c
void app_rebuild_globals(App *a);
bool app_restore_project_position(App *a, const char *root);
void app_layout(App *a);
```

- [ ] **Step 2: Add the failing `ui_smoke` coverage**

In `tests/ui_smoke.c`, after `strlist_init(&a.recent_projects);` and before `a.project = p;`, add:

```c
    state_positions_init(&a.positions);
```

Insert this block immediately before the `/* New-project flow and format-all. */` comment (around `tests/ui_smoke.c:1648`):

```c
    /* Per-project position restore. */
    {
        const char *saved_path = a.project.files[fi].path;
        state_position_set(&a.positions, a.project.root, saved_path, 3);
        app_open_file_index(&a, fi, 1, 0, false);
        check(app_restore_project_position(&a, a.project.root),
              "project position restores saved file");
        check(app_buffer(&a) && app_buffer(&a)->cursor == 3,
              "project position restores cursor");
        state_position_set(&a.positions, a.project.root,
                           "tests/fixtures/demo/missing_saved_file.c", 3);
        check(!app_restore_project_position(&a, a.project.root),
              "missing saved file is ignored");
        check(app_active_file_index(&a) == fi,
              "missing saved file keeps current buffer");
        state_position_set(&a.positions, a.project.root, saved_path, 3);
    }
```

In the cleanup section near `strlist_free(&a.recent_projects);` (around `tests/ui_smoke.c:1940`), add before it:

```c
    state_positions_free(&a.positions);
    strlist_free(&a.recent_projects);
```

- [ ] **Step 3: Run the UI smoke build to verify it fails**

Run:

```sh
make ui_smoke
```

Expected: compile succeeds, link fails with `undefined reference to 'app_restore_project_position'`.

- [ ] **Step 4: Add the restore helpers in `src/app.c`**

Insert this block immediately before `static void app_save_state(App *a)`:

```c
static bool app_same_path(const char *a, const char *b)
{
    char *abs_a;
    char *abs_b;
    bool same;
    if (!a || !b)
        return false;
    abs_a = path_abs(a);
    abs_b = path_abs(b);
    same = strcmp(abs_a, abs_b) == 0;
    free(abs_a);
    free(abs_b);
    return same;
}

static void app_apply_saved_cursor(App *a, const StatePos *pos)
{
    Buffer *b = app_buffer(a);
    size_t off;
    if (!b || !pos)
        return;
    off = pos->cursor > 0 ? (size_t)pos->cursor : 0;
    if (off > b->len)
        off = b->len;
    buf_set_cursor(b, off);
    b->goal_col = buf_visual_col(b, off);
    app_layout(a);
    app_ensure_visible(a);
}

static void app_restore_cursor_for_file(App *a, const char *root,
                                        const char *file)
{
    const StatePos *pos = state_position_find(&a->positions, root);
    Buffer *b = app_buffer(a);
    if (pos && b && b->path && app_same_path(b->path, pos->file) &&
        app_same_path(b->path, file))
        app_apply_saved_cursor(a, pos);
}

bool app_restore_project_position(App *a, const char *root)
{
    const StatePos *pos;
    Buffer *b;
    int fi;
    if (!a || !root || !*root)
        return false;
    pos = state_position_find(&a->positions, root);
    if (!pos || !pos->file || !*pos->file || !path_is_file(pos->file))
        return false;
    fi = project_file_index_of_path(&a->project, pos->file);
    if (fi >= 0)
        app_open_file_index(a, fi, 1, 0, false);
    else
        app_open_path(a, pos->file, 1, false);
    b = app_buffer(a);
    if (!b || !b->path || !app_same_path(b->path, pos->file))
        return false;
    app_apply_saved_cursor(a, pos);
    return true;
}

static void app_remember_position(App *a)
{
    Buffer *b;
    if (!a->project.root || !*a->project.root)
        return;
    b = app_buffer(a);
    if (!b || !b->path)
        return;
    state_position_set(&a->positions, a->project.root, b->path, b->cursor);
}

static void app_open_default_file(App *a)
{
    int fi = project_find_file_by_rel(&a->project, "main.c");
    if (fi < 0 && a->project.file_count > 0)
        fi = 0;
    if (fi >= 0) {
        app_open_file_index(a, fi, 1, 0, false);
    } else {
        app_view_clear(&a->view);
        app_refresh_outline(a);
    }
}
```

- [ ] **Step 5: Remember the active position in `app_save_state()`**

Replace the body with:

```c
static void app_save_state(App *a)
{
    Buffer *b;
    app_remember_position(a);
    b = app_buffer(a);
    state_save(a->project.root, b ? b->path : NULL, b ? b->cursor : 0,
               b ? b->scroll_line : 0, b ? b->scroll_col : 0,
               &a->recent_projects, &a->positions);
}
```

- [ ] **Step 6: Remember the old project and restore the new one in `app_change_project()`**

Remove the now-unused local variable:

```c
    int open_fi = -1;
```

Immediately before clearing the old buffers, add:

```c
    app_clear_highlight(a);
    app_remember_position(a);
    for (i = 0; i < a->nbuf; i++)
        buf_free(a->bufs[i]);
```

Replace the existing default-file block:

```c
    app_file_filter_reset(a);
    for (i = 0; i < (int)a->project.file_count; i++) {
        if (strcmp(a->project.files[i].rel, "main.c") == 0) {
            open_fi = i;
            break;
        }
    }
    if (open_fi < 0 && a->project.file_count > 0)
        open_fi = 0;
    if (open_fi >= 0)
        app_open_file_index(a, open_fi, 1, 0, false);
    else {
        app_view_clear(&a->view);
        app_refresh_outline(a);
    }
```

with:

```c
    app_file_filter_reset(a);
    if (!app_restore_project_position(a, a->project.root))
        app_open_default_file(a);
```

Keep the existing `app_save_state(a);` call at the end of `app_change_project()` unchanged.

- [ ] **Step 7: Load positions and restore the startup file in `ui_run()`**

Add initialization next to the recent list:

```c
    strlist_init(&a.recent_projects);
    state_positions_init(&a.positions);
```

Change the startup load call:

```c
    state_load(NULL, NULL, NULL, &a.recent_projects, &a.positions);
```

Replace the startup file-opening block:

```c
        if (initial_file && *initial_file) {
            int fi = project_file_index_of_path(&a.project, initial_file);
            if (fi < 0)
                fi = project_find_file_by_rel(&a.project, initial_file);
            if (fi >= 0)
                app_open_file_index(&a, fi, 1, 0, false);
            else
                app_open_path(&a, initial_file, 1, false);
        }
        if (!app_buffer(&a)) {
            if (a.project.file_count > 0)
                app_open_file_index(&a, 0, 1, 0, false);
            else
                app_refresh_outline(&a);
        }
```

with:

```c
        if (initial_file && *initial_file) {
            int fi = project_file_index_of_path(&a.project, initial_file);
            if (fi < 0)
                fi = project_find_file_by_rel(&a.project, initial_file);
            if (fi >= 0)
                app_open_file_index(&a, fi, 1, 0, false);
            else
                app_open_path(&a, initial_file, 1, false);
            if (initial_cursor <= 0)
                app_restore_cursor_for_file(&a, root, initial_file);
        } else if (!app_restore_project_position(&a, root)) {
            app_open_default_file(&a);
        }
        if (!app_buffer(&a))
            app_open_default_file(&a);
```

- [ ] **Step 8: Free the position list during `ui_run()` cleanup**

In the shutdown block, before `strlist_free(&a.recent_projects);`, add:

```c
    state_positions_free(&a.positions);
```

- [ ] **Step 9: Build and run the UI smoke test**

Run:

```sh
make clean && make -j
make ui_smoke && ./ui_smoke tests/fixtures/demo > /dev/null
```

Expected: output on stderr ends with `UI smoke: N checks, 0 failures`; `N` is larger than 393.

- [ ] **Step 10: Commit**

```sh
git add src/app.h src/app.c tests/ui_smoke.c
git commit -m "feat: restore file and cursor per project"
```

---

### Task 3: Update user and developer documentation

**Files:**
- Modify: `README.md:334-347` (project cache and restoration)
- Modify: `README.md:505-518` (known limitations)
- Modify: `AGENTS.md` (state-file and startup notes)

- [ ] **Step 1: Update `README.md` project cache and restoration**

After the `recent=` bullet, add:

```markdown
- `pos=` lines in `~/.si-c-state` remember the active file and cursor for each
  project (up to 64 projects, most recent first). Opening a project from the
  command line, the recent-project list, or `Ctrl+O` restores that file and
  cursor. If the remembered file no longer exists, `main.c` (or the first file)
  opens instead.
- A command-line file wins: `./si src/foo.c` restores the cursor only when
  `foo.c` is the remembered file; a different explicit file opens at line 1.
```

- [ ] **Step 2: Replace the outdated known-limitation bullet**

Replace:

```markdown
- The recent project list records only project roots; selecting one opens `main.c` or the
  first file and does not restore the previously open file and cursor for that project.
```

with:

```markdown
- Per-project restoration remembers only the active file and cursor; it does not restore
  multiple open buffers, panel focus, split sizes, or search history.
```

- [ ] **Step 3: Update `AGENTS.md` state-file documentation**

Replace the existing bullet:

```markdown
- `~/.si-c-state` 除 `root=`/`file=`/`cursor=` 外还保存 `recent=` 项目历史（最近在前、绝对路径、读取时去重）。空工作区退出也必须写入历史，不能因 `root` 为空跳过；旧版只有 `root=` 时会在读取阶段迁移为第一条 recent。
```

with:

```markdown
- `~/.si-c-state` 除 `root=`/`file=`/`cursor=` 外还保存 `recent=` 项目历史（最近在前、绝对路径、读取时去重）和每个项目一条 `pos=<root>\t<file>\t<cursor>`（最多 `SI_MAX_STATE_POSITIONS` 条，最近使用在前；路径里的 `%`、Tab、CR、LF 做百分号转义）。空工作区退出也必须写入历史和已记忆位置，不能因 `root` 为空跳过；旧版只有 `root=` 时会在读取阶段迁移为第一条 recent，并用 `file=`/`cursor=` 合成一条位置记录。
```

In the runtime main-flow description, change:

```markdown
2. `ui_run()`（`src/app.c`）：`term_init()` → `state_load()` 读取 `recent=` 历史 → 有显式根目录才 `project_load_cached()` 并打开初始文件；否则空工作区 + `app_project_picker_open()`。
```

to:

```markdown
2. `ui_run()`（`src/app.c`）：`term_init()` → `state_load()` 读取 `recent=` 历史和 `pos=` 位置 → 有显式根目录才 `project_load_cached()` 并打开初始文件（显式文件优先；否则按 `pos=` 恢复上次文件与光标；再否则 `main.c` / 第一个文件）；否则空工作区 + `app_project_picker_open()`。
```

- [ ] **Step 4: Commit**

```sh
git add README.md AGENTS.md
git commit -m "docs: describe per-project cursor restoration"
```

---

### Task 4: Full verification

**Files:**
- No source changes expected.

- [ ] **Step 1: Clean rebuild and run the full suite**

Run:

```sh
make clean && make -j
make test
```

Expected:
- `test_core`: `N checks, 0 failures`
- `test_keys`: `32 checks, 0 failures` (Linux; macOS may differ)
- `ui_smoke`: `N checks, 0 failures`
- `make test` exits `0` and leaves no `build/` directory under `tests/fixtures/demo`.

- [ ] **Step 2: Verify the saved state file contains `pos=`**

Run the UI smoke test once, then inspect the state file written by the test's own flow:

```sh
grep '^pos=' "$HOME/.si-c-state" | head
```

Expected: at least one `pos=` line whose first two fields are separated by a literal tab and whose file path is under `tests/fixtures/demo` or a temp project.

- [ ] **Step 3: Commit any test-only fixups if needed**

If Step 1 or Step 2 required changes, commit them:

```sh
git add -A
git commit -m "test: verify per-project cursor restoration"
```

If no changes were needed, skip this step.

---

## Self-Review Notes

- **Spec coverage:** state format, escaping, 64-entry cap, legacy synthesis, startup restore, recent picker / `Ctrl+O` switch, explicit-file precedence, missing-file fallback, cleanup, tests, README and AGENTS are each covered by a task.
- **Type consistency:** `StatePos`, `StatePosList`, `state_positions_init/free`, `state_position_find/set`, `app_restore_project_position`, and `App.positions` use the same names in every task.
- **No placeholders:** every code step contains the exact code to insert or replace; verification steps list exact commands.
