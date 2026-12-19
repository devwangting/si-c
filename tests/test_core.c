#include "si.h"
#include "compile.h"
#include "index.h"
#include "syntax.h"
#include "text.h"

#include <math.h>

#if !defined(_WIN32)
#include <time.h>
#endif

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

static int failures;
static int checks;
static int cache_ticks;

static bool cache_progress(void *ud, size_t files, size_t symbols,
                           const char *path)
{
    (void)ud;
    (void)files;
    (void)symbols;
    if (path && strncmp(path, "reading .si-index", 17) == 0)
        cache_ticks++;
    return true;
}

static void check(bool cond, const char *what)
{
    checks++;
    if (!cond) {
        failures++;
        fprintf(stderr, "FAIL: %s\n", what);
    }
}

static ProjectMember *find_member(ProjectMemberList *l, const char *name);

static void check_variable(Project *p, const char *name,
                           const char *type_fragment)
{
    IntList ids;
    intlist_init(&ids);
    project_find_symbols(p, name, &ids);
    check(ids.count == 1, name);
    if (ids.count == 1) {
        Symbol *s = &p->syms[ids.items[0]];
        check(s->kind == SYM_VARIABLE, name);
        check(strstr(s->signature, type_fragment) != NULL, name);
    }
    intlist_free(&ids);
}

static void test_utf8(void)
{
    const char *s = "a\xe4\xb8\xad" "b";
    uint32_t cp = 0;
    int n;
    n = utf8_decode(s + 1, 3, &cp);
    check(n == 3, "utf8 decode length");
    check(cp == 0x4E2D, "utf8 decode codepoint");
    check(utf8_text_width(s, strlen(s)) == 4, "CJK display width");
    check(utf8_cp_width(0x0301) == 0, "combining width");
}

static void test_buffer(void)
{
    const char *text = "int main() {\n\treturn 0;\n}\n";
    Buffer *b = buf_create("sample.c", text, strlen(text));
    size_t start1;
    BufMatch m;

    check(buf_line_count(b) == 4, "line count including trailing blank");
    check(buf_line_len(b, 0) == 12, "first line length");
    check(buf_line_len(b, 1) == 10, "tab line length");
    start1 = buf_line_start(b, 1);
    check(buf_visual_col(b, start1 + 1) == 4, "tab visual column");
    check(buf_offset_at_visual(b, 1, 0) == start1, "visual offset at tab");
    check(buf_offset_at_visual(b, 1, 4) == start1 + 1,
          "visual offset after tab");

    check(!buf_is_dirty(b), "new buffer clean");
    buf_set_cursor(b, 0);
    buf_insert_at(b, 0, "// x\n", 5);
    check(buf_line_count(b) == 5, "insert newline increases line count");
    check(buf_is_dirty(b), "insert marks dirty");
    check(buf_undo(b), "undo insert");
    check(buf_line_count(b) == 4, "undo restores line count");
    check(!buf_is_dirty(b), "undo back to saved state clears dirty");
    check(buf_redo(b), "redo insert");
    check(buf_is_dirty(b), "redo marks dirty");
    check(buf_undo(b), "undo redo insert");

    buf_undo_break(b);
    buf_insert_at(b, 0, "a", 1);
    buf_insert_at(b, 1, "b", 1);
    check(b->len == strlen(text) + 2, "two inserts");
    check(buf_undo(b), "undo grouped inserts");
    check(b->len == strlen(text), "group undo removes both");
    check(buf_redo(b), "redo grouped inserts");
    check(memcmp(b->data, "ab", 2) == 0, "redo grouped text");
    check(buf_undo(b), "undo grouped again");

    buf_set_cursor(b, 0);
    check(buf_find(b, "return", 0, true, true, &m), "case-insensitive find");
    check(m.line == 1, "find line");
    check(buf_find(b, "int", 1, true, true, &m), "wrapped find");
    check(m.pos == 0, "wrapped find position");
    check(!buf_find(b, "not-there", 0, true, false, &m), "missing find");

    check(buf_word_at(b, 1, &start1, &m.len), "word at offset");
    check(start1 == 0 && m.len == 3, "word boundary");

    buf_free(b);
}

static void test_names(void)
{
    StrList names;
    strlist_init(&names);
    strlist_push(&names, "beta");
    strlist_push(&names, "alpha");
    strlist_push(&names, "gamma");
    strlist_sort(&names);
    check(strlist_contains_n(&names, "alpha", 5), "name set contains exact");
    check(!strlist_contains_n(&names, "alph", 4), "name set rejects prefix");
    check(!strlist_contains_n(&names, "delta", 5), "name set rejects miss");
    strlist_free(&names);
}

static void test_syntax(void)
{
    const char *text = "int main(void)\n{\n\treturn 0;\n}\n";
    Buffer *b = buf_create("sample.c", text, strlen(text));
    HlSpan spans[64];
    int n;
    int i;
    bool type_int = false;
    bool func_main = false;

    n = syntax_line_spans(&b->syn, b, 0, spans, (int)SI_ARRAY_LEN(spans));
    check(n >= 3, "syntax spans emitted");
    for (i = 0; i < n; i++) {
        if (spans[i].start == 0 && spans[i].end == 3 &&
            spans[i].kind == HL_TYPE)
            type_int = true;
        if (spans[i].start == 4 && spans[i].end == 8 &&
            spans[i].kind == HL_FUNC)
            func_main = true;
    }
    check(type_int, "int highlighted as type");
    check(func_main, "main highlighted as function");

    n = syntax_line_spans(&b->syn, b, 2, spans, (int)SI_ARRAY_LEN(spans));
    check(n >= 1, "body line spans emitted");
    for (i = 0; i < n; i++)
        check(spans[i].start >= 0, "spans are line-relative");
    buf_free(b);
}

static int syntax_line_word_offset(Buffer *b, int line, const char *word)
{
    size_t start = buf_line_start(b, line);
    size_t end = buf_line_content_end(b, line);
    size_t wlen = strlen(word);
    size_t i;

    for (i = start; i + wlen <= end; i++) {
        if (memcmp(b->data + i, word, wlen) == 0)
            return (int)(i - start);
    }
    return -1;
}

static bool syntax_line_all_kind(Buffer *b, int line, HlKind kind)
{
    HlSpan spans[256];
    int n = syntax_line_spans(&b->syn, b, line, spans,
                               (int)SI_ARRAY_LEN(spans));
    int i;

    if (n <= 0)
        return false;
    for (i = 0; i < n; i++) {
        if (spans[i].kind != kind)
            return false;
    }
    return true;
}

static bool syntax_word_kind(Buffer *b, int line, const char *word,
                             HlKind kind)
{
    HlSpan spans[256];
    int off = syntax_line_word_offset(b, line, word);
    int n;
    int i;

    if (off < 0)
        return false;
    n = syntax_line_spans(&b->syn, b, line, spans,
                          (int)SI_ARRAY_LEN(spans));
    for (i = 0; i < n; i++) {
        if (off >= spans[i].start &&
            off + (int)strlen(word) <= spans[i].end)
            return spans[i].kind == kind;
    }
    return false;
}

static void test_syntax_inactive(void)
{
    const char *text =
        "#define ON 1\n"
        "#ifdef ON\n"
        "int a;\n"
        "#else\n"
        "int b;\n"
        "#endif\n"
        "#if 0\n"
        "int c;\n"
        "#else\n"
        "int d;\n"
        "#endif\n"
        "#ifdef MISSING\n"
        "int e;\n"
        "#elif defined(ON)\n"
        "int f;\n"
        "#else\n"
        "int g;\n"
        "#endif\n"
        "#ifndef MISSING2\n"
        "int h;\n"
        "#endif\n"
        "#if defined(MISSING3)\n"
        "int i;\n"
        "#endif\n"
        "#undef ON\n"
        "#ifdef ON\n"
        "int j;\n"
        "#endif\n"
        "#define VERSION 2\n"
        "#if VERSION >= 2\n"
        "int v2;\n"
        "#else\n"
        "int v1;\n"
        "#endif\n"
        "#if 0\n"
        "#define HIDDEN 1\n"
        "#endif\n"
        "#ifdef HIDDEN\n"
        "int hidden;\n"
        "#endif\n"
        "/* #if 0 */\n"
        "int visible;\n"
        "\"#if 0\"\n"
        "// note\n";
    Buffer *b = buf_create("inactive.c", text, strlen(text));
    StrList macros;

    strlist_init(&macros);

    check(syntax_word_kind(b, 1, "ON", HL_PREPROC),
          "defined macro name in ifdef keeps preproc color");
    check(!syntax_line_all_kind(b, 2, HL_INACTIVE),
          "active ifdef branch is not gray");
    check(syntax_line_all_kind(b, 4, HL_INACTIVE),
          "ifdef else branch is gray");
    check(!syntax_line_all_kind(b, 5, HL_INACTIVE),
          "endif after an inactive branch keeps preprocessor color");
    check(syntax_line_all_kind(b, 7, HL_INACTIVE),
          "if 0 body is gray");
    check(!syntax_line_all_kind(b, 8, HL_INACTIVE),
          "else directive after an inactive branch keeps preprocessor color");
    check(!syntax_line_all_kind(b, 9, HL_INACTIVE),
          "if 0 else branch is active");
    check(!syntax_line_all_kind(b, 10, HL_INACTIVE),
          "endif after an active branch keeps preprocessor color");
    check(syntax_word_kind(b, 11, "MISSING", HL_PREPROC),
          "unknown ifdef macro name is not gray");
    check(!syntax_line_all_kind(b, 12, HL_INACTIVE),
          "unknown ifdef branch stays normal");
    check(!syntax_line_all_kind(b, 14, HL_INACTIVE),
          "elif after an unknown branch stays normal");
    check(!syntax_line_all_kind(b, 16, HL_INACTIVE),
          "final else after an unknown branch stays normal");
    check(!syntax_line_all_kind(b, 17, HL_INACTIVE),
          "endif after an inactive branch keeps preprocessor color");
    check(syntax_word_kind(b, 18, "MISSING2", HL_PREPROC),
          "unknown ifndef macro name is not gray");
    check(!syntax_line_all_kind(b, 19, HL_INACTIVE),
          "unknown ifndef branch stays normal");
    check(syntax_word_kind(b, 21, "MISSING3", HL_PREPROC),
          "unknown macro inside defined() is not gray");
    check(!syntax_line_all_kind(b, 22, HL_INACTIVE),
          "defined(unknown) body stays normal");
    check(syntax_word_kind(b, 25, "ON", HL_INACTIVE),
          "macro name is gray after undef");
    check(syntax_line_all_kind(b, 26, HL_INACTIVE),
          "branch after undef is gray");
    check(!syntax_line_all_kind(b, 30, HL_INACTIVE),
          "numeric define comparison enables branch");
    check(syntax_line_all_kind(b, 32, HL_INACTIVE),
          "numeric define comparison disables else branch");
    check(!syntax_line_all_kind(b, 38, HL_INACTIVE),
          "macro hidden by #if 0 is unknown, not gray");
    check(syntax_line_all_kind(b, 40, HL_COMMENT),
          "block comment keeps its comment color");
    check(!syntax_line_all_kind(b, 41, HL_INACTIVE),
          "comment that looks like a directive does not gray code");
    check(syntax_line_all_kind(b, 42, HL_STRING),
          "string that looks like a directive does not gray code");
    check(syntax_line_all_kind(b, 43, HL_COMMENT),
          "line comment keeps its comment color");

    /* The small preprocessor evaluator follows C operator precedence. */
    {
        const char *etext =
            "#if (1 + 2 * 3) == 7 && !0\n"
            "int math_on;\n"
            "#else\n"
            "int math_off;\n"
            "#endif\n"
            "#if 1 << 2 == 4\n"
            "int shift_on;\n"
            "#endif\n"
            "#define OFF 0\n"
            "#if OFF\n"
            "int off_on;\n"
            "#else\n"
            "int off_off;\n"
            "#endif\n";
        Buffer *eb = buf_create("expr.c", etext, strlen(etext));

        check(!syntax_line_all_kind(eb, 1, HL_INACTIVE),
              "parenthesized arithmetic expression is active");
        check(syntax_line_all_kind(eb, 3, HL_INACTIVE),
              "false arithmetic else branch is gray");
        check(!syntax_line_all_kind(eb, 6, HL_INACTIVE),
              "shift and comparison precedence is correct");
        check(syntax_line_all_kind(eb, 10, HL_INACTIVE),
              "numeric zero macro disables #if branch");
        check(!syntax_line_all_kind(eb, 12, HL_INACTIVE),
              "numeric zero macro enables #else branch");
        buf_free(eb);
    }

    /* Nested conditionals inherit the outer inactive state. */
    {
        const char *ntext =
            "#if 0\n"
            "#if 1\n"
            "int nested_in;\n"
            "#else\n"
            "int nested_else;\n"
            "#endif\n"
            "#endif\n"
            "#ifndef ON\n"
            "int ifndef_on;\n"
            "#else\n"
            "int ifndef_else;\n"
            "#endif\n";
        Buffer *nb = buf_create("nested.c", ntext, strlen(ntext));

        check(!syntax_line_all_kind(nb, 1, HL_INACTIVE),
              "nested if directive keeps preprocessor color");
        check(syntax_line_all_kind(nb, 2, HL_INACTIVE),
              "nested if body inherits inactive state");
        check(!syntax_line_all_kind(nb, 3, HL_INACTIVE),
              "nested else directive keeps preprocessor color");
        check(syntax_line_all_kind(nb, 4, HL_INACTIVE),
              "nested else body inherits inactive state");
        check(!syntax_line_all_kind(nb, 5, HL_INACTIVE),
              "nested endif keeps preprocessor color");
        check(!syntax_line_all_kind(nb, 6, HL_INACTIVE),
              "outer endif keeps preprocessor color");
        check(!syntax_line_all_kind(nb, 8, HL_INACTIVE),
              "ifndef of an unknown macro stays normal");
        check(!syntax_line_all_kind(nb, 10, HL_INACTIVE),
              "else of an unknown ifndef stays normal");
        buf_free(nb);
    }

    /* Project-index macros are merged into the conditional evaluation. */
    {
        const char *ptext =
            "#ifdef PROJECT_ONLY\n"
            "int project_on;\n"
            "#else\n"
            "int project_off;\n"
            "#endif\n";
        Buffer *pb = buf_create("project_macros.c", ptext, strlen(ptext));

        check(!syntax_line_all_kind(pb, 1, HL_INACTIVE),
              "project macro absent leaves branch undecided");
        strlist_push(&macros, "PROJECT_ONLY");
        syntax_set_project_macros(&macros);
        check(!syntax_line_all_kind(pb, 1, HL_INACTIVE),
              "project macro change activates branch");
        check(syntax_line_all_kind(pb, 3, HL_INACTIVE),
              "project macro change deactivates else branch");
        syntax_set_project_macros(NULL);
        check(!syntax_line_all_kind(pb, 1, HL_INACTIVE),
              "clearing project macros leaves branch undecided");
        buf_free(pb);
    }

    /* A build-system-only macro must not gray either branch. */
    {
        const char *utext =
            "#if defined(USB)\n"
            "int usb_on;\n"
            "#else\n"
            "int usb_off;\n"
            "#endif\n"
            "#if defined(USB)\n"
            "#if 0\n"
            "int usb_nested_off;\n"
            "#endif\n"
            "int usb_body;\n"
            "#endif\n";
        Buffer *ub = buf_create("usb.c", utext, strlen(utext));

        check(!syntax_line_all_kind(ub, 1, HL_INACTIVE),
              "unknown build macro branch stays normal");
        check(!syntax_line_all_kind(ub, 3, HL_INACTIVE),
              "unknown build macro else branch stays normal");
        check(syntax_word_kind(ub, 0, "USB", HL_PREPROC),
              "unknown build macro name keeps preprocessor color");
        check(syntax_line_all_kind(ub, 7, HL_INACTIVE),
              "nested #if 0 under an unknown macro is still gray");
        check(!syntax_line_all_kind(ub, 9, HL_INACTIVE),
              "unknown branch body after nested #if 0 stays normal");
        buf_free(ub);
    }

    strlist_free(&macros);
    buf_free(b);
}

static void test_syntax_build_macros(void)
{
    const char *text =
        "#if defined(USB)\n"
        "int usb_on;\n"
        "#else\n"
        "int usb_off;\n"
        "#endif\n"
        "#if CONFIG_USB == 1\n"
        "int cfg_on;\n"
        "#endif\n"
        "#ifdef OLD\n"
        "int old_on;\n"
        "#endif\n"
        "#ifdef CONFLICT\n"
        "int conflict_on;\n"
        "#endif\n"
        "#ifdef PROJECT_ONLY\n"
        "int project_on;\n"
        "#endif\n"
        "#undef USB\n"
        "#ifdef USB\n"
        "int usb_after_undef;\n"
        "#endif\n";
    Buffer *b = buf_create("build_macros.c", text, strlen(text));
    StrList defs;
    StrList undefs;
    StrList unknown;
    StrList project;

    strlist_init(&defs);
    strlist_init(&undefs);
    strlist_init(&unknown);
    strlist_init(&project);
    strlist_push(&defs, "USB");
    strlist_push(&defs, "CONFIG_USB=1");
    strlist_push(&undefs, "OLD");
    strlist_push(&unknown, "CONFLICT");
    strlist_push(&project, "PROJECT_ONLY");
    syntax_set_build_macros(&defs, &undefs, &unknown);
    syntax_set_project_macros(&project);

    check(!syntax_line_all_kind(b, 1, HL_INACTIVE),
          "build-defined USB activates its branch");
    check(syntax_line_all_kind(b, 3, HL_INACTIVE),
          "build-defined USB grays the else branch");
    check(!syntax_line_all_kind(b, 6, HL_INACTIVE),
          "numeric build macro drives #if");
    check(syntax_line_all_kind(b, 9, HL_INACTIVE),
          "build -U makes an ifdef branch inactive");
    check(syntax_word_kind(b, 8, "OLD", HL_INACTIVE),
          "build -U macro name is gray");
    check(!syntax_line_all_kind(b, 12, HL_INACTIVE),
          "conflicting build macro stays unknown");
    check(!syntax_line_all_kind(b, 15, HL_INACTIVE),
          "project macros still activate branches");
    check(syntax_line_all_kind(b, 19, HL_INACTIVE),
          "file-local #undef overrides a build macro");
    check(syntax_word_kind(b, 18, "USB", HL_INACTIVE),
          "locally undefined build macro name is gray");

    syntax_set_build_macros(NULL, NULL, NULL);
    syntax_set_project_macros(NULL);
    check(!syntax_line_all_kind(b, 1, HL_INACTIVE),
          "clearing build macros leaves USB undecided");
    check(!syntax_line_all_kind(b, 3, HL_INACTIVE),
          "clearing build macros leaves the else branch undecided");
    check(!syntax_line_all_kind(b, 9, HL_INACTIVE),
          "clearing build macros leaves OLD undecided");
    check(!syntax_line_all_kind(b, 12, HL_INACTIVE),
          "clearing build macros leaves CONFLICT undecided");

    strlist_free(&defs);
    strlist_free(&undefs);
    strlist_free(&unknown);
    strlist_free(&project);
    buf_free(b);
}

#ifndef _WIN32
static void test_project_file_order(void)
{
    char tmpl[] = "/tmp/si-order-XXXXXX";
    char *dir = mkdtemp(tmpl);
    const char *names[] = {"b.c", "A.c", "a.c", "C.c"};
    char *paths[4];
    Project p;
    char *err = NULL;
    size_t i;
    bool ok = dir != NULL;

    check(dir != NULL, "file order: temp project");
    if (!dir)
        return;
    for (i = 0; i < SI_ARRAY_LEN(names); i++) {
        paths[i] = path_join(dir, names[i]);
        if (!file_write_atomic(paths[i], "\n", 1, &err)) {
            check(false, "file order: write source");
            ok = false;
        }
        free(err);
        err = NULL;
    }
    if (ok && project_load(&p, dir, NULL, NULL, &err)) {
        check(p.file_count == 4, "file order: four files indexed");
        if (p.file_count == 4) {
            check(strcmp(p.files[0].rel, "A.c") == 0,
                  "file order: uppercase A sorts first");
            check(strcmp(p.files[1].rel, "a.c") == 0,
                  "file order: lowercase a follows A");
            check(strcmp(p.files[2].rel, "b.c") == 0,
                  "file order: b follows a");
            check(strcmp(p.files[3].rel, "C.c") == 0,
                  "file order: C sorts after b");
        }
        project_free(&p);
    } else {
        check(false, "file order: project loads");
    }
    free(err);
    for (i = 0; i < SI_ARRAY_LEN(names); i++) {
        remove(paths[i]);
        free(paths[i]);
    }
    rmdir(dir);
}
#endif

static void test_project(const char *root)
{
    Project p;
    char *err = NULL;
    IntList ids;
    LocationList locs;
    size_t i;

    if (!project_load(&p, root, NULL, NULL, &err)) {
        fprintf(stderr, "FAIL: project load: %s\n", err ? err : "?");
        failures++;
        free(err);
        return;
    }
    check(p.file_count == 3, "fixture file count");
    check(p.sym_count > 5, "fixture symbol count");
    check(project_find_file_by_rel(&p, "main.c") >= 0, "find main.c by name");

    intlist_init(&ids);
    project_find_symbols(&p, "main", &ids);
    check(ids.count == 1, "exact main symbol");
    if (ids.count == 1) {
        Symbol *s = &p.syms[ids.items[0]];
        check(s->kind == SYM_FUNCTION, "main is a function");
        check(strcmp(p.files[s->file_index].rel, "main.c") == 0,
              "main file");
        check(s->line == 16, "main line");
    }
    intlist_free(&ids);

    intlist_init(&ids);
    project_find_symbols(&p, "add", &ids);
    check(ids.count == 2, "add has prototype and definition");
    intlist_free(&ids);

    {
        SymbolContext ctx;
        int main_idx = -1;
        int helper_idx = -1;
        size_t k;
        for (k = 0; k < p.sym_count; k++) {
            if (p.syms[k].kind == SYM_FUNCTION &&
                strcmp(p.syms[k].name, "main") == 0)
                main_idx = (int)k;
            if (p.syms[k].kind == SYM_FUNCTION &&
                strcmp(p.syms[k].name, "helper") == 0)
                helper_idx = (int)k;
        }
        check(main_idx >= 0 && helper_idx >= 0, "function symbols found");
        if (main_idx >= 0) {
            check(project_context(&p, main_idx, &ctx), "main context");
            check(ctx.callees.count >= 2, "main calls helper and add");
            check(ctx.callers.count == 0, "main has no callers");
            symbol_context_free(&ctx);
        }
        if (helper_idx >= 0) {
            LocationList tree;
            check(project_context(&p, helper_idx, &ctx), "helper context");
            check(ctx.callers.count == 1, "helper called by main");
            check(ctx.callees.count == 0, "helper calls nothing");
            symbol_context_free(&ctx);
            check(project_caller_tree(&p, helper_idx, &tree, 8),
                  "helper caller tree");
            check(tree.count == 1, "caller route has one node");
            check(tree.count > 0 && tree.items[0].depth == 1,
                  "caller route depth");
            check(tree.count > 0 && tree.items[0].line == 19,
                  "caller route points at call site");
            check(tree.count > 0 && tree.items[0].preview != NULL &&
                  strstr(tree.items[0].preview, "[ref]") == NULL,
                  "direct call is not marked as a reference");
            loclist_free(&tree);
        }
        {
            int cb_idx = -1;
            IntList cids;
            LocationList tree;
            size_t j;
            bool saw_register = false;
            bool saw_signal = false;
            intlist_init(&cids);
            project_find_symbols(&p, "callback_target", &cids);
            for (j = 0; j < cids.count; j++) {
                if (p.syms[cids.items[j]].kind == SYM_FUNCTION)
                    cb_idx = cids.items[j];
            }
            intlist_free(&cids);
            check(cb_idx >= 0, "callback target function found");
            if (cb_idx >= 0) {
                check(project_context(&p, cb_idx, &ctx),
                      "callback target context");
                check(ctx.callers.count >= 2,
                      "callback target has reference callers");
                for (j = 0; j < ctx.callers.count; j++) {
                    const char *p = ctx.callers.items[j].preview;
                    if (p && (strstr(p, "callback_register_demo") != NULL ||
                              strstr(p, "callback_signal_demo") != NULL)) {
                        check(strstr(p, "[ref]") != NULL,
                              "reference caller marked [ref]");
                        if (strstr(p, "callback_register_demo") != NULL)
                            saw_register = true;
                        if (strstr(p, "callback_signal_demo") != NULL)
                            saw_signal = true;
                    }
                }
                check(saw_register, "function pointer assignment is a reference");
                check(saw_signal, "signal registration is a reference");
                symbol_context_free(&ctx);
                check(project_caller_tree(&p, cb_idx, &tree, 8),
                      "callback caller tree");
                check(tree.count >= 2, "callback tree has nodes");
                for (j = 0; j < tree.count; j++) {
                    const char *p = tree.items[j].preview;
                    if (p && (strstr(p, "callback_register_demo") != NULL ||
                              strstr(p, "callback_signal_demo") != NULL)) {
                        check(strstr(p, "[ref]") != NULL,
                              "callback tree node marked [ref]");
                    }
                }
                loclist_free(&tree);
            }
        }
        {
            int alpha_ping = -1;
            int beta_ping = -1;
            IntList pids;
            size_t j;
            SymbolContext qctx;
            bool saw_alpha = false;
            bool saw_beta = false;
            intlist_init(&pids);
            project_find_symbols(&p, "ping", &pids);
            for (j = 0; j < pids.count; j++) {
                Symbol *ps = &p.syms[pids.items[j]];
                if (ps->kind != SYM_FUNCTION)
                    continue;
                if (strstr(ps->signature, "AlphaThing::ping") != NULL)
                    alpha_ping = (int)pids.items[j];
                if (strstr(ps->signature, "BetaThing::ping") != NULL)
                    beta_ping = (int)pids.items[j];
            }
            intlist_free(&pids);
            check(alpha_ping >= 0 && beta_ping >= 0,
                  "qualified methods are indexed");
            if (alpha_ping >= 0) {
                char label[128];
                check(symbol_short_name(p.syms[alpha_ping].signature, label,
                                        sizeof(label)) &&
                      strcmp(label, "AlphaThing::ping") == 0,
                      "call flow label keeps class qualifier");
                check(project_context(&p, alpha_ping, &qctx),
                      "alpha ping context");
                for (j = 0; j < qctx.callers.count; j++) {
                    const char *pv = qctx.callers.items[j].preview;
                    if (pv && strstr(pv, "AlphaThing::call") != NULL)
                        saw_alpha = true;
                    if (pv && strstr(pv, "BetaThing::call") != NULL)
                        saw_beta = true;
                }
                check(saw_alpha && !saw_beta,
                      "same-class call resolves to alpha ping");
                symbol_context_free(&qctx);
            }
            if (beta_ping >= 0) {
                saw_alpha = false;
                saw_beta = false;
                check(project_context(&p, beta_ping, &qctx),
                      "beta ping context");
                for (j = 0; j < qctx.callers.count; j++) {
                    const char *pv = qctx.callers.items[j].preview;
                    if (pv && strstr(pv, "AlphaThing::call") != NULL)
                        saw_alpha = true;
                    if (pv && strstr(pv, "BetaThing::call") != NULL)
                        saw_beta = true;
                }
                check(saw_beta && !saw_alpha,
                      "same-class call resolves to beta ping");
                symbol_context_free(&qctx);
            }
        }
        {
            int bm_idx = -1;
            int ba_idx = -1;
            IntList bids;
            size_t j;
            intlist_init(&bids);
            project_find_symbols(&p, "branch_main", &bids);
            for (j = 0; j < bids.count; j++) {
                if (p.syms[bids.items[j]].kind == SYM_FUNCTION)
                    bm_idx = bids.items[j];
            }
            intlist_free(&bids);
            intlist_init(&bids);
            project_find_symbols(&p, "branch_alt", &bids);
            for (j = 0; j < bids.count; j++) {
                if (p.syms[bids.items[j]].kind == SYM_FUNCTION)
                    ba_idx = bids.items[j];
            }
            intlist_free(&bids);
            check(bm_idx >= 0, "function after #else branch is indexed");
            check(ba_idx >= 0, "function in #ifdef branch is indexed");
            {
                IntList fids;
                size_t fcount = 0;
                intlist_init(&fids);
                project_find_symbols(&p, "callback_target", &fids);
                for (j = 0; j < fids.count; j++) {
                    if (p.syms[fids.items[j]].kind == SYM_FUNCTION)
                        fcount++;
                }
                intlist_free(&fids);
                check(fcount == 1,
                      "call inside if is not indexed as a function");
            }
            if (bm_idx >= 0) {
                check(project_context(&p, bm_idx, &ctx),
                      "branch main context");
                check(ctx.callees.count >= 1,
                      "shared body call attributed to #else function");
                symbol_context_free(&ctx);
            }
        }
        {
            int add_idx = -1;
            LocationList tree;
            size_t j;
            int max_depth = 0;
            for (j = 0; j < p.sym_count; j++) {
                if (p.syms[j].kind == SYM_FUNCTION &&
                    strcmp(p.syms[j].name, "add") == 0)
                    add_idx = (int)j;
            }
            check(add_idx >= 0, "add definition found");
            if (add_idx >= 0) {
                check(project_caller_tree(&p, add_idx, &tree, 8),
                      "multi-level caller tree");
                check(tree.count >= 3, "call chain has multiple nodes");
                for (j = 0; j < tree.count; j++) {
                    if (tree.items[j].depth > max_depth)
                        max_depth = tree.items[j].depth;
                }
                check(max_depth >= 2, "call chain recurses past one level");
                {
                    size_t a;
                    size_t b;
                    bool duplicate = false;
                    for (a = 0; a < tree.count; a++) {
                        for (b = a + 1; b < tree.count; b++) {
                            if (tree.items[a].file_index ==
                                    tree.items[b].file_index &&
                                tree.items[a].line == tree.items[b].line)
                                duplicate = true;
                        }
                    }
                    check(!duplicate, "call route has no duplicate nodes");
                }
                loclist_free(&tree);
            }
        }
    }

    intlist_init(&ids);
    project_search_symbols(&p, "poin", &ids);
    check(ids.count >= 1, "symbol substring search");
    intlist_free(&ids);

    loclist_init(&locs);
    project_find_refs(&p, "add", &locs);
    check(locs.count >= 3, "add references");
    loclist_free(&locs);

    loclist_init(&locs);
    project_search_text(&p, "GREETING", &locs);
    check(locs.count >= 2, "text search macro uses");
    loclist_free(&locs);

    check_variable(&p, "completion_origin", "struct Point");
    check_variable(&p, "completion_world", "Point");
    check_variable(&p, "completion_ptr", "Point");
    check_variable(&p, "completion_points", "[3]");
    check_variable(&p, "completion_a", "int");
    check_variable(&p, "completion_b", "int");
    check_variable(&p, "completion_p", "struct Point");
    check_variable(&p, "completion_q", "struct Point *");
    check_variable(&p, "completion_arr", "int");
    intlist_init(&ids);
    project_find_symbols(&p, "CompletionForward", &ids);
    check(ids.count == 0, "forward declaration is not a variable");
    intlist_free(&ids);
    intlist_init(&ids);
    project_find_symbols(&p, "CompletionMode", &ids);
    check(ids.count == 0, "opaque enum class is not a variable");
    intlist_free(&ids);
    intlist_init(&ids);
    project_find_symbols(&p, "CompletionMode2", &ids);
    check(ids.count == 0, "opaque enum class underlying type is not a variable");
    intlist_free(&ids);
    intlist_init(&ids);
    project_find_symbols(&p, "shared_point", &ids);
    check(ids.count == 2, "same-name static globals both indexed");
    intlist_free(&ids);

    {
        ProjectMemberList members;
        ProjectMember *m;
        project_member_list_init(&members);
        check(project_aggregate_members(&p, "Point", &members),
              "Point members found");
        check(members.count == 2, "Point has two members");
        m = find_member(&members, "x");
        check(m != NULL && strcmp(m->type, "int") == 0, "Point.x type");
        m = find_member(&members, "y");
        check(m != NULL && strcmp(m->type, "int") == 0, "Point.y type");
        project_member_list_free(&members);

        project_member_list_init(&members);
        check(project_aggregate_members(&p, "CompletionAnon", &members),
              "anonymous typedef members found");
        check(members.count == 2, "anonymous typedef has alpha/beta");
        project_member_list_free(&members);

        project_member_list_init(&members);
        check(project_aggregate_members(&p, "CompletionNode", &members),
              "CompletionNode members found");
        check(members.count == 5, "CompletionNode has five members");
        m = find_member(&members, "pos");
        check(m != NULL && strcmp(m->type, "Point") == 0,
              "CompletionNode.pos type");
        m = find_member(&members, "next");
        check(m != NULL && strstr(m->type, "CompletionNode") != NULL &&
              strchr(m->type, '*') != NULL, "CompletionNode.next type");
        m = find_member(&members, "alpha");
        check(m != NULL && strcmp(m->type, "int") == 0,
              "CompletionNode.alpha type");
        m = find_member(&members, "point_arr");
        check(m != NULL && m->is_array && strcmp(m->type, "Point") == 0,
              "CompletionNode.point_arr is an array");
        project_member_list_free(&members);

        project_member_list_init(&members);
        check(project_aggregate_members(&p, "Thing", &members),
              "C++ class members found");
        check(members.count == 11,
              "Thing has eleven members including base and methods");
        m = find_member(&members, "base_value");
        check(m != NULL && !m->is_method && !m->is_static && !m->is_type &&
              strcmp(m->type, "int") == 0, "inherited base_value is data");
        m = find_member(&members, "base_method");
        check(m != NULL && m->is_method, "inherited base_method is method");
        m = find_member(&members, "value");
        check(m != NULL && !m->is_method && strcmp(m->type, "int") == 0,
              "Thing.value is data");
        m = find_member(&members, "count");
        check(m != NULL && m->is_static && !m->is_method,
              "Thing.count is static data");
        m = find_member(&members, "static_method");
        check(m != NULL && m->is_static && m->is_method,
              "Thing.static_method is static method");
        m = find_member(&members, "method");
        check(m != NULL && m->is_method, "Thing.method is method");
        m = find_member(&members, "Inner");
        check(m != NULL && m->is_type, "Thing.Inner is nested type");
        m = find_member(&members, "use_this");
        check(m != NULL && m->is_method, "inline method is indexed");
        m = find_member(&members, "make_thing");
        check(m != NULL && m->is_method && strstr(m->type, "Thing") != NULL,
              "method return type is captured");
        m = find_member(&members, "make_ptr");
        check(m != NULL && m->is_method && strstr(m->type, "Thing") != NULL &&
              strchr(m->type, '*') != NULL,
              "pointer return type is captured");
        project_member_list_free(&members);

        project_member_list_init(&members);
        check(project_aggregate_members(&p, "Inner", &members),
              "nested type members found");
        m = find_member(&members, "z");
        check(m != NULL && !m->is_method, "Inner.z is data");
        m = find_member(&members, "inner_count");
        check(m != NULL && m->is_static && !m->is_method,
              "Inner.inner_count is static data");
        m = find_member(&members, "inner_method");
        check(m != NULL && m->is_method, "Inner.inner_method is method");
        project_member_list_free(&members);

        project_member_list_init(&members);
        check(project_aggregate_members(&p, "NsThing", &members),
              "namespace class members found");
        m = find_member(&members, "ns_value");
        check(m != NULL && !m->is_method, "NsThing.ns_value is data");
        m = find_member(&members, "ns_count");
        check(m != NULL && m->is_static && !m->is_method,
              "NsThing.ns_count is static data");
        m = find_member(&members, "ns_method");
        check(m != NULL && m->is_method, "NsThing.ns_method is method");
        project_member_list_free(&members);

        project_member_list_init(&members);
        check(project_aggregate_members(&p, "Box", &members),
              "template class members found");
        m = find_member(&members, "item");
        check(m != NULL && !m->is_method && strcmp(m->type, "T") == 0,
              "template data member keeps type parameter");
        m = find_member(&members, "put");
        check(m != NULL && m->is_method, "template method found");
        m = find_member(&members, "box_count");
        check(m != NULL && m->is_static && !m->is_method,
              "template static member found");
        project_member_list_free(&members);

        {
            IntList aids;
            int alias_idx = -1;
            intlist_init(&aids);
            project_find_symbols(&p, "AliasThing", &aids);
            if (aids.count > 0)
                alias_idx = aids.items[0];
            intlist_free(&aids);
            check(alias_idx >= 0 && p.syms[alias_idx].kind == SYM_TYPEDEF,
                  "using alias is indexed as typedef");
            if (alias_idx >= 0) {
                project_member_list_init(&members);
                check(project_aggregate_members(&p, "AliasThing", &members),
                      "using alias resolves target members");
                m = find_member(&members, "value");
                check(m != NULL && !m->is_method,
                      "using alias exposes Thing.value");
                project_member_list_free(&members);
            }
        }

        project_member_list_init(&members);
        check(!project_aggregate_members(&p, "CompletionForward", &members),
              "forward declaration has no members");
        project_member_list_free(&members);

        project_member_list_init(&members);
        check(!project_aggregate_members(&p, "NoSuchType", &members),
              "unknown aggregate has no members");
        project_member_list_free(&members);
    }

    for (i = 0; i < p.sym_count; i++)
        check(p.syms[i].name != NULL && p.syms[i].signature != NULL,
              "symbol strings allocated");
    {
        char *rerr = NULL;
        check(project_build_relations(&p, NULL, NULL, &rerr),
              "relation tables build");
        check(project_relations_ready(&p), "relation tables marked ready");
        check(project_call_edge_count(&p) > 0, "relation call edges present");
        check(project_var_use_count(&p) > 0,
              "relation variable uses present");
        free(rerr);
    }
    {
        char *rerr = NULL;
        char *cache = path_join(root, ".si-index");
        Project cached;
        bool from_cache = false;
        check(project_cache_save(&p, &rerr), "project cache save");
        project_free(&p);
        cache_ticks = 0;
        check(project_load_cached(&cached, root, cache_progress, NULL,
                                  &rerr, &from_cache),
              "project cache load");
        check(from_cache, "project cache was used");
        check(cache_ticks > 0, "cache load reports progress");
        check(cached.relations_ready, "cached relations flag");
        check(cached.file_count > 0, "cached files");
        check(cached.sym_count > 0, "cached symbols");
        check(project_call_edge_count(&cached) > 0,
              "cached call edges");
        {
            IntList cids;
            int cb_idx = -1;
            size_t j;
            intlist_init(&cids);
            project_find_symbols(&cached, "callback_target", &cids);
            for (j = 0; j < cids.count; j++) {
                if (cached.syms[cids.items[j]].kind == SYM_FUNCTION)
                    cb_idx = cids.items[j];
            }
            intlist_free(&cids);
            check(cb_idx >= 0, "cached callback target found");
            if (cb_idx >= 0) {
                SymbolContext cctx;
                check(project_context(&cached, cb_idx, &cctx),
                      "cached callback context");
                check(cctx.callers.count >= 2,
                      "cached reference callers preserved");
                {
                    bool cached_ref = false;
                    size_t ci;
                    for (ci = 0; ci < cctx.callers.count; ci++) {
                        if (cctx.callers.items[ci].preview != NULL &&
                            strstr(cctx.callers.items[ci].preview,
                                   "[ref]") != NULL)
                            cached_ref = true;
                    }
                    check(cached_ref, "cached reference marker preserved");
                }
                symbol_context_free(&cctx);
            }
        }
        project_free(&cached);
        remove(cache);
        free(cache);
        free(rerr);
    }
}

#ifndef _WIN32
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
            check(loaded.count > 0 && loaded.items[0].root &&
                      strcmp(loaded.items[0].root, "/tmp/si-project-b") == 0,
                  "newest loaded position is first");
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
            check(loaded.count > 0 && loaded.items[0].root &&
                      strcmp(loaded.items[0].root, "/tmp/si-project-a") == 0,
                  "overwritten position moves to front");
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

static ProjectMember *find_member(ProjectMemberList *l, const char *name)
{
    size_t i;
    for (i = 0; i < l->count; i++) {
        if (strcmp(l->items[i].name, name) == 0)
            return &l->items[i];
    }
    return NULL;
}

static void test_type_keys(void)
{
    char key[256];

    check(project_type_aggregate_key("const struct Point *", key,
                                     sizeof(key)) &&
          strcmp(key, "Point") == 0, "type key struct pointer");
    check(project_type_aggregate_key("struct CompletionNode *", key,
                                     sizeof(key)) &&
          strcmp(key, "CompletionNode") == 0, "type key typedef pointer");
    check(project_type_aggregate_key("Point[4]", key, sizeof(key)) &&
          strcmp(key, "Point") == 0, "type key array");
    check(!project_type_aggregate_key("unsigned long", key, sizeof(key)),
          "builtin type has no aggregate key");
    check(!project_type_aggregate_key("struct { int x; }", key, sizeof(key)),
          "anonymous aggregate has no key");
    check(!project_type_aggregate_key("void (*)(int)", key, sizeof(key)),
          "function pointer has no aggregate key");
}

static void test_syntax_lists(void)
{
    bool has_return = false;
    bool has_int = false;
    size_t i;

    for (i = 0; i < syntax_keyword_count(); i++) {
        if (strcmp(syntax_keyword_at(i), "return") == 0)
            has_return = true;
    }
    for (i = 0; i < syntax_type_count(); i++) {
        if (strcmp(syntax_type_at(i), "int") == 0)
            has_int = true;
    }
    check(has_return, "syntax keyword list has return");
    check(has_int, "syntax type list has int");
    check(syntax_keyword_at(syntax_keyword_count()) == NULL,
          "keyword index out of range");
    check(syntax_type_at(syntax_type_count()) == NULL,
          "type index out of range");
}

static bool command_has_arg(const CompileCommand *cmd, const char *arg)
{
    size_t i;
    for (i = 0; i < cmd->argc; i++) {
        if (strcmp(cmd->argv[i], arg) == 0)
            return true;
    }
    return false;
}

static void test_folds(void)
{
    {
        const char *src =
            "int main(void)\n"
            "{\n"
            "    if (x) {\n"
            "        a();\n"
            "    }\n"
            "    for (;;) {\n"
            "        b();\n"
            "    }\n"
            "    return 0;\n"
            "}\n";
        Buffer *b = buf_create("folds.c", src, strlen(src));
        bool folded = false;

        buffer_folds_ensure(b);
        check(b->nfolds >= 3, "folds: function and control blocks found");
        check(buffer_fold_range(b, 2, NULL, NULL, &folded) && !folded,
              "folds: if line is foldable and open");
        check(buffer_line_visible(b, 3),
              "folds: if body visible before folding");
        check(buffer_fold_toggle(b, 2), "folds: if toggle succeeds");
        check(buffer_fold_range(b, 2, NULL, NULL, &folded) && folded,
              "folds: if marker becomes closed");
        check(!buffer_line_visible(b, 3) && !buffer_line_visible(b, 4),
              "folds: if body and closing brace hidden");
        check(buffer_line_visible(b, 2) && buffer_line_visible(b, 5),
              "folds: header and following block stay visible");
        check(buffer_next_visible_line(b, 3) == 5,
              "folds: next visible line skips the folded range");
        check(buffer_prev_visible_line(b, 3) == 2,
              "folds: previous visible line skips backwards");
        check(buffer_visible_index(b, 2) == 2,
              "folds: visible index before the fold");
        check(buffer_visible_index(b, 5) == 3,
              "folds: visible index after the fold");
        check(buffer_visible_line_at(b, 0, 3) == 5,
              "folds: row mapping skips hidden lines");
        check(buffer_visible_line_before(b, 5, 1) == 2,
              "folds: reverse row mapping skips hidden lines");
        check(buffer_fold_toggle(b, 2), "folds: if unfold succeeds");
        check(buffer_line_visible(b, 3),
              "folds: if body visible after unfolding");
        buf_free(b);
    }
    {
        const char *src =
            "int outer(void)\n"
            "{\n"
            "#ifdef BRANCH_A\n"
            "    if (a) {\n"
            "#else\n"
            "    if (b) {\n"
            "#endif\n"
            "        body();\n"
            "    }\n"
            "    return 0;\n"
            "}\n";
        Buffer *b = buf_create("cond.c", src, strlen(src));
        int start = -1;
        int end = -1;
        bool folded = false;

        buffer_folds_ensure(b);
        check(buffer_fold_range(b, 0, &start, &end, &folded) &&
                  start == 0 && end == 10,
              "folds: enclosing function keeps the real closing brace");
        check(buffer_fold_range(b, 3, &start, &end, &folded) && end == 8,
              "folds: #if alternative ends at the shared brace");
        check(buffer_fold_range(b, 5, &start, &end, &folded) && end == 8,
              "folds: #else alternative ends at the shared brace");
        check(buffer_fold_range(b, 2, &start, &end, &folded) &&
                  start == 2 && end == 6,
              "folds: #if region spans to #endif");
        check(buffer_fold_toggle(b, 5), "folds: collapse #else alternative");
        check(!buffer_line_visible(b, 6) && !buffer_line_visible(b, 7) &&
                  !buffer_line_visible(b, 8),
              "folds: #else body, #endif, and shared close hidden");
        check(buffer_line_visible(b, 5) && buffer_line_visible(b, 9),
              "folds: #else header and following code stay visible");
        check(buffer_fold_toggle(b, 5), "folds: unfold #else alternative");
        check(buffer_fold_toggle(b, 2), "folds: collapse #if region");
        check(!buffer_line_visible(b, 3) && !buffer_line_visible(b, 6),
              "folds: #if region hides all branches");
        buf_free(b);
    }
    {
        const char *src =
            "#ifdef __cplusplus\n"
            "extern \"C\" {\n"
            "#endif\n"
            "int x;\n"
            "#ifdef __cplusplus\n"
            "}\n"
            "#endif\n";
        Buffer *b = buf_create("extern.c", src, strlen(src));
        int start = -1;
        int end = -1;
        bool folded = false;

        buffer_folds_ensure(b);
        check(buffer_fold_range(b, 1, &start, &end, &folded) &&
                  start == 1 && end == 5,
              "folds: extern C brace spans conditional blocks");
        check(buffer_fold_range(b, 0, &start, &end, &folded) &&
                  start == 0 && end == 2,
              "folds: first #if region is foldable");
        check(buffer_fold_range(b, 4, &start, &end, &folded) &&
                  start == 4 && end == 6,
              "folds: second #if region is foldable");
        buf_free(b);
    }
    {
        const char *src =
            "#define WRAP() do { \\\n"
            "    x(); \\\n"
            "} while (0)\n"
            "int f(void)\n"
            "{\n"
            "    const char *s = \"{\";\n"
            "    /* } */\n"
            "    return 0;\n"
            "}\n";
        Buffer *b = buf_create("macro.c", src, strlen(src));
        int start = -1;
        int end = -1;
        bool folded = false;

        buffer_folds_ensure(b);
        check(b->nfolds == 1,
              "folds: braces in macros, comments, and strings are ignored");
        check(buffer_fold_range(b, 3, &start, &end, &folded) &&
                  start == 3 && end == 8,
              "folds: only the real function block remains");
        buf_free(b);
    }
    {
        const char *src =
            "int f(void)\n"
            "{\n"
            "    if (a &&\n"
            "        b)\n"
            "    {\n"
            "        c();\n"
            "    }\n"
            "}\n";
        Buffer *b = buf_create("multiline.c", src, strlen(src));
        int start = -1;
        int end = -1;
        bool folded = false;

        buffer_folds_ensure(b);
        check(buffer_fold_range(b, 2, &start, &end, &folded) &&
                  start == 2 && end == 6,
              "folds: multi-line control header uses the if line");
        check(!buffer_fold_range(b, 4, &start, &end, &folded),
              "folds: brace line does not own a separate marker");
        buf_free(b);
    }
    {
        const char *src =
            "int f(void)\n"
            "{\n"
            "    if (a) {\n"
            "        x();\n"
            "    } else if (b) {\n"
            "        y();\n"
            "    } else {\n"
            "        z();\n"
            "    }\n"
            "}\n";
        Buffer *b = buf_create("chain.c", src, strlen(src));
        int start = -1;
        int end = -1;
        int chain_start = -1;
        int chain_end = -1;
        bool folded = false;

        buffer_folds_ensure(b);
        check(buffer_fold_containing(b, 3, &start, &end, &folded) &&
                  start == 2 && end == 4,
              "chain: cursor inside the first if branch");
        check(buffer_fold_chain(b, 3, &chain_start, &chain_end) &&
                  chain_start == 2 && chain_end == 8,
              "chain: full if/else scope starts at if and ends at last else");
        check(buffer_fold_chain(b, 5, &chain_start, &chain_end) &&
                  chain_start == 2 && chain_end == 8,
              "chain: else-if branch sees the same full scope");
        check(buffer_fold_chain(b, 7, &chain_start, &chain_end) &&
                  chain_start == 2 && chain_end == 8,
              "chain: else branch sees the same full scope");
        check(!buffer_fold_chain(b, 9, &chain_start, &chain_end),
              "chain: function close has no if scope");
        {
            BufMatch im;

            check(buf_find(b, "if (a)", 0, true, false, &im),
                  "chain: find if keyword for edit");
            buf_delete_range(b, im.pos, 2);
            buf_insert_at(b, im.pos, "while", 5);
            buffer_folds_ensure(b);
            check(!buffer_fold_chain(b, 3, &chain_start, &chain_end),
                  "chain: editing if keyword drops stale chain");
        }
        buf_free(b);
    }
    {
        const char *src =
            "int f(void)\n"
            "{\n"
            "    if (a)\n"
            "    {\n"
            "        x();\n"
            "    }\n"
            "    else if (b)\n"
            "    {\n"
            "        y();\n"
            "    }\n"
            "    else\n"
            "    {\n"
            "        z();\n"
            "    }\n"
            "}\n";
        Buffer *b = buf_create("chain-ansi.c", src, strlen(src));
        int chain_start = -1;
        int chain_end = -1;

        buffer_folds_ensure(b);
        check(buffer_fold_chain(b, 4, &chain_start, &chain_end) &&
                  chain_start == 2 && chain_end == 13,
              "chain: ANSI-style else keeps the full scope");
        buf_free(b);
    }
    {
        const char *src =
            "int main(void)\n"
            "{\n"
            "    if (x) {\n"
            "        a();\n"
            "    }\n"
            "    for (;;) {\n"
            "        b();\n"
            "    }\n"
            "    return 0;\n"
            "}\n";
        Buffer *b = buf_create("guide.c", src, strlen(src));
        int start = -1;
        int end = -1;
        bool folded = false;

        buffer_folds_ensure(b);
        check(buffer_fold_containing(b, 3, &start, &end, &folded) &&
                  start == 2 && end == 4,
              "guide: body line selects the enclosing if block");
        check(buffer_fold_containing(b, 2, &start, &end, &folded) &&
                  start == 2 && end == 4,
              "guide: if line selects its own block");
        check(buffer_fold_containing(b, 6, &start, &end, &folded) &&
                  start == 5 && end == 7,
              "guide: innermost block wins");
        check(buffer_fold_containing(b, 8, &start, &end, &folded) &&
                  start == 0 && end == 9,
              "guide: falls back to the enclosing function");
        check(!buffer_fold_containing(b, 99, &start, &end, &folded),
              "guide: line outside all blocks has no guide");
        check(!buffer_fold_chain(b, 3, &start, &end),
              "chain: plain if without else has no outer chain");
        buf_free(b);
    }
    {
        const char *src =
            "int f(void)\n"
            "{\n"
            "    if (a) {\n"
            "        x();\n"
            "    } else if (b) {\n"
            "        y();\n"
            "    } else {\n"
            "        z();\n"
            "    }\n"
            "}\n";
        Buffer *b = buf_create("chain-guide.c", src, strlen(src));
        FoldGuide guides[8];
        size_t n;

        buffer_folds_ensure(b);
        n = buffer_fold_guides(b, 2, guides, SI_ARRAY_LEN(guides));
        check(n == 2 && guides[0].col == -1 &&
                  guides[0].kind == FOLD_GUIDE_VERTICAL &&
                  guides[1].col == 3 &&
                  guides[1].kind == FOLD_GUIDE_TOP,
              "chain guide: full if scope starts at the first if");
        n = buffer_fold_guides(b, 4, guides, SI_ARRAY_LEN(guides));
        check(n == 2 && guides[0].col == -1 &&
                  guides[0].kind == FOLD_GUIDE_VERTICAL &&
                  guides[1].col == 3 &&
                  guides[1].kind == FOLD_GUIDE_VERTICAL,
              "chain guide: else-if line continues the full scope");
        n = buffer_fold_guides(b, 8, guides, SI_ARRAY_LEN(guides));
        check(n == 2 && guides[0].col == -1 &&
                  guides[0].kind == FOLD_GUIDE_VERTICAL &&
                  guides[1].col == 3 &&
                  guides[1].kind == FOLD_GUIDE_BOTTOM,
              "chain guide: full if scope ends at the last else close");
        n = buffer_fold_guides(b, 9, guides, SI_ARRAY_LEN(guides));
        check(n == 1 && guides[0].col == -1 &&
                  guides[0].kind == FOLD_GUIDE_BOTTOM,
              "chain guide: function closes after the if chain");
        buf_free(b);
    }
    {
        const char *src =
            "int f(void)\n"
            "{\n"
            "    for (;;) {\n"
            "        if (x) {\n"
            "            while (y) {\n"
            "                work();\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "}\n";
        Buffer *b = buf_create("guides.c", src, strlen(src));
        FoldGuide guides[8];
        size_t n;

        buffer_folds_ensure(b);
        n = buffer_fold_guides(b, 5, guides, SI_ARRAY_LEN(guides));
        check(n == 4 && guides[0].col == -1 && guides[1].col == 3 &&
                  guides[2].col == 7 && guides[3].col == 11 &&
                  guides[0].kind == FOLD_GUIDE_VERTICAL &&
                  guides[1].kind == FOLD_GUIDE_VERTICAL &&
                  guides[2].kind == FOLD_GUIDE_VERTICAL &&
                  guides[3].kind == FOLD_GUIDE_VERTICAL,
              "guides: function/for/if/while scopes all visible");
        n = buffer_fold_guides(b, 4, guides, SI_ARRAY_LEN(guides));
        check(n == 4 && guides[0].col == -1 && guides[1].col == 3 &&
                  guides[2].col == 7 && guides[3].col == 11 &&
                  guides[3].kind == FOLD_GUIDE_TOP,
              "guides: while top corner sits on its header line");
        n = buffer_fold_guides(b, 6, guides, SI_ARRAY_LEN(guides));
        check(n == 4 && guides[0].col == -1 && guides[1].col == 3 &&
                  guides[2].col == 7 && guides[3].col == 11 &&
                  guides[3].kind == FOLD_GUIDE_BOTTOM,
              "guides: while bottom corner pairs with its top");
        n = buffer_fold_guides(b, 3, guides, SI_ARRAY_LEN(guides));
        check(n == 3 && guides[0].col == -1 && guides[1].col == 3 &&
                  guides[0].kind == FOLD_GUIDE_VERTICAL &&
                  guides[1].kind == FOLD_GUIDE_VERTICAL &&
                  guides[2].col == 7 &&
                  guides[2].kind == FOLD_GUIDE_TOP,
              "guides: if top corner sits on its header line");
        n = buffer_fold_guides(b, 2, guides, SI_ARRAY_LEN(guides));
        check(n == 2 && guides[0].col == -1 &&
                  guides[0].kind == FOLD_GUIDE_VERTICAL &&
                  guides[1].col == 3 &&
                  guides[1].kind == FOLD_GUIDE_TOP,
              "guides: function spans its header and for scope starts");
        n = buffer_fold_guides(b, 8, guides, SI_ARRAY_LEN(guides));
        check(n == 2 && guides[0].col == -1 &&
                  guides[0].kind == FOLD_GUIDE_VERTICAL &&
                  guides[1].col == 3 &&
                  guides[1].kind == FOLD_GUIDE_BOTTOM,
              "guides: for closes before the function's final brace");
        n = buffer_fold_guides(b, 0, guides, SI_ARRAY_LEN(guides));
        check(n == 1 && guides[0].col == -1 &&
                  guides[0].kind == FOLD_GUIDE_TOP,
              "guides: function top corner sits on its header line");
        n = buffer_fold_guides(b, 1, guides, SI_ARRAY_LEN(guides));
        check(n == 1 && guides[0].col == -1 &&
                  guides[0].kind == FOLD_GUIDE_VERTICAL,
              "guides: function vertical line runs through its opening brace");
        n = buffer_fold_guides(b, 9, guides, SI_ARRAY_LEN(guides));
        check(n == 1 && guides[0].col == -1 &&
                  guides[0].kind == FOLD_GUIDE_BOTTOM,
              "guides: function bottom corner sits on its closing brace");
        buf_free(b);
    }
    {
        const char *src =
            "static int parse_args(int argc, char **argv,\n"
            "                      RunMode *mode, const char **path)\n"
            "{\n"
            "    (void)argc;\n"
            "    (void)argv;\n"
            "    (void)mode;\n"
            "    (void)path;\n"
            "}\n";
        Buffer *b = buf_create("wrapped.c", src, strlen(src));
        int start = -1;
        int end = -1;
        bool folded = false;
        FoldGuide guides[8];
        size_t n;

        buffer_folds_ensure(b);
        check(buffer_fold_range(b, 0, &start, &end, &folded) &&
                  start == 0 && end == 7,
              "guides: wrapped function starts on its declaration line");
        n = buffer_fold_guides(b, 0, guides, SI_ARRAY_LEN(guides));
        check(n == 1 && guides[0].col == -1 &&
                  guides[0].kind == FOLD_GUIDE_TOP,
              "guides: wrapped function top corner is on its header line");
        n = buffer_fold_guides(b, 3, guides, SI_ARRAY_LEN(guides));
        check(n == 1 && guides[0].col == -1 &&
                  guides[0].kind == FOLD_GUIDE_VERTICAL,
              "guides: wrapped function body keeps the vertical line");
        n = buffer_fold_guides(b, 7, guides, SI_ARRAY_LEN(guides));
        check(n == 1 && guides[0].col == -1 &&
                  guides[0].kind == FOLD_GUIDE_BOTTOM,
              "guides: wrapped function bottom corner is on its closing brace");
        buf_free(b);
    }
    {
        const char *src =
            "int f(void)\n"
            "{\n"
            "#if A\n"
            "    if (a) {\n"
            "#elif B\n"
            "    if (b) {\n"
            "#else\n"
            "    if (c) {\n"
            "#endif\n"
            "        body();\n"
            "    }\n"
            "    return 0;\n"
            "}\n";
        Buffer *b = buf_create("elif.c", src, strlen(src));
        int start = -1;
        int end = -1;
        bool folded = false;

        buffer_folds_ensure(b);
        check(buffer_fold_range(b, 3, &start, &end, &folded) && end == 10,
              "folds: #if branch shares the closing brace");
        check(buffer_fold_range(b, 5, &start, &end, &folded) && end == 10,
              "folds: #elif branch shares the closing brace");
        check(buffer_fold_range(b, 7, &start, &end, &folded) && end == 10,
              "folds: #else branch shares the closing brace");
        check(buffer_fold_range(b, 2, &start, &end, &folded) &&
                  start == 2 && end == 8,
              "folds: #elif region spans to #endif");
        check(buffer_fold_range(b, 0, &start, &end, &folded) && end == 12,
              "folds: enclosing function is not consumed by branches");
        buf_free(b);
    }
    {
        const char *src =
            "int f(void)\n"
            "{\n"
            "    if (x) {\n"
            "        a();\n"
            "    } else {\n"
            "        b();\n"
            "    }\n"
            "}\n";
        Buffer *b = buf_create("else.c", src, strlen(src));
        int start = -1;
        int end = -1;
        bool folded = false;

        buffer_folds_ensure(b);
        check(buffer_fold_toggle(b, 2), "folds: collapse if with else");
        check(!buffer_line_visible(b, 3),
              "folds: if body hidden");
        check(buffer_line_visible(b, 4),
              "folds: } else line stays visible");
        check(buffer_fold_range(b, 4, &start, &end, &folded) && end == 6,
              "folds: else block remains foldable");
        check(buffer_fold_toggle(b, 4), "folds: collapse else block");
        check(!buffer_line_visible(b, 5),
              "folds: else body hidden");
        check(buffer_line_visible(b, 7),
              "folds: following code stays visible");
        buf_free(b);
    }
    {
        const char *src =
            "int f(void)\n"
            "{\n"
            "    if (x) {\n"
            "        a();\n"
            "    }\n"
            "}\n";
        Buffer *b = buf_create("edit.c", src, strlen(src));
        bool folded = false;

        buffer_folds_ensure(b);
        check(buffer_fold_toggle(b, 2), "folds: collapse before editing");
        buf_insert_at(b, 0, " ", 1);
        buffer_folds_ensure(b);
        check(buffer_fold_range(b, 2, NULL, NULL, &folded) && folded,
              "folds: plain edit keeps the folded state");
        buf_insert_at(b, 0, "\n", 1);
        buffer_folds_ensure(b);
        check(buffer_fold_range(b, 3, NULL, NULL, &folded) && !folded,
              "folds: line-changing edit reopens blocks safely");
        buf_free(b);
    }
}

static void test_compile_helpers(void)
{
    char *sh;

    check(compile_is_source("main.c"), "compile: c source");
    check(compile_is_source("src/a.cpp"), "compile: cpp source");
    check(compile_is_source("src/a.cc"), "compile: cc source");
    check(!compile_is_source("util.h"), "compile: header is not source");
    check(!compile_is_source("README.md"), "compile: other file is not source");
    check(compile_is_cxx_source("a.cpp"), "compile: cpp is cxx");
    check(compile_is_cxx_source("a.cxx"), "compile: cxx extension");
    check(!compile_is_cxx_source("a.c"), "compile: c is not cxx");

    sh = compile_find_program("sh");
    check(sh != NULL, "compile: find sh in PATH");
    free(sh);
    check(compile_find_program("si-no-such-program-xyz") == NULL,
          "compile: missing program stays missing");
}

static void test_compile_plan(void)
{
    static const char *mixed[] = { "main.c", "util.c", "src/extra.cpp" };
    static const char *conly[] = { "main.c" };
    static const char *empty[1];
    CompilePlan plan;
    CompileCommand *link;
    char *err = NULL;

    compile_plan_init(&plan);
    check(compile_plan_direct("demo", mixed, 3, "/usr/bin/cc", "/usr/bin/c++",
                              &plan, &err),
          "compile: mixed plan builds");
    check(err == NULL, "compile: mixed plan has no error");
    check(!plan.uses_make, "compile: direct plan uses no make");
    check(plan.count == 4, "compile: three objects plus link");
    check(plan.output && strcmp(plan.output, "build/demo") == 0,
          "compile: output path");
    if (plan.count == 4) {
        check(strcmp(plan.items[0].argv[0], "/usr/bin/cc") == 0,
              "compile: c file uses c compiler");
        check(command_has_arg(&plan.items[0], "-c"),
              "compile: object compile flag");
        check(command_has_arg(&plan.items[0], "build/obj/main.c.o"),
              "compile: object path");
        check(strcmp(plan.items[2].argv[0], "/usr/bin/c++") == 0,
              "compile: cpp file uses c++ compiler");
        link = &plan.items[3];
        check(strcmp(link->argv[0], "/usr/bin/c++") == 0,
              "compile: mixed link uses c++ driver");
        check(command_has_arg(link, "build/obj/src/extra.cpp.o"),
              "compile: link includes nested object");
    }
    compile_plan_free(&plan);

    compile_plan_init(&plan);
    check(compile_plan_direct("demo", conly, 1, "/usr/bin/cc", NULL,
                              &plan, &err),
          "compile: c-only plan builds");
    check(plan.count == 2, "compile: c-only compile plus link");
    if (plan.count == 2) {
        check(strcmp(plan.items[1].argv[0], "/usr/bin/cc") == 0,
              "compile: c-only link uses c compiler");
        check(command_has_arg(&plan.items[1], "-o"),
              "compile: link writes output");
    }
    compile_plan_free(&plan);

    compile_plan_init(&plan);
    check(!compile_plan_direct("demo", empty, 0, "/usr/bin/cc", NULL,
                               &plan, &err),
          "compile: empty project is rejected");
    free(err);
    err = NULL;
    compile_plan_free(&plan);

    compile_plan_init(&plan);
    check(!compile_plan_direct("demo", conly, 1, NULL, NULL, &plan, &err),
          "compile: missing compiler is rejected");
    check(err != NULL && strstr(err, "compiler") != NULL,
          "compile: missing compiler explains why");
    free(err);
    err = NULL;
    compile_plan_free(&plan);

    compile_plan_init(&plan);
    check(compile_plan_make("demo", "/usr/bin/make", &plan, &err),
          "compile: make plan builds");
    check(plan.uses_make && plan.count == 1,
          "compile: make plan has one command");
    if (plan.count == 1) {
        check(strcmp(plan.items[0].argv[0], "/usr/bin/make") == 0 &&
              command_has_arg(&plan.items[0], "-C") &&
              command_has_arg(&plan.items[0], "demo"),
              "compile: make runs in project root");
    }
    compile_plan_free(&plan);

    compile_plan_init(&plan);
    check(compile_plan_make_ex("demo", "/usr/bin/make", true, &plan, &err),
          "compile: traced make plan builds");
    check(plan.uses_make && plan.count == 1 &&
              command_has_arg(&plan.items[0], "--trace"),
          "compile: traced make plan adds --trace");
    compile_plan_free(&plan);

#ifndef _WIN32
    {
        const char *old_path = getenv("PATH");
        char *saved = old_path ? xstrdup(old_path) : NULL;
        check(setenv("PATH", "/nonexistent-si-c", 1) == 0,
              "compile: temporarily clear PATH");
        compile_plan_init(&plan);
        check(!compile_plan_build("tests/fixtures/demo", conly, 1,
                                  &plan, &err),
              "compile: build rejects missing toolchain");
        check(err != NULL, "compile: toolchain error message");
        free(err);
        err = NULL;
        compile_plan_free(&plan);
        if (saved)
            setenv("PATH", saved, 1);
        else
            unsetenv("PATH");
        free(saved);
    }
#endif
}

static bool list_has_item(const StrList *l, const char *item)
{
    size_t i;

    for (i = 0; i < l->count; i++) {
        if (strcmp(l->items[i], item) == 0)
            return true;
    }
    return false;
}

static void test_compile_macros(void)
{
    const char *log =
        "cc -DUSB -DCONFIG_USB=1 -UOLD -I. -c lte_ninet.c\n"
        "gcc -DUSB -DVERSION=1 -DFLAG -o app main.c\n"
        "cc -DVERSION=2 -DNAME=\"two words\" -DSEP=1 -DSEP=2\n"
        "cc -D SPACED -UCONFLICT -DCONFLICT=1\n";
    StrList defs;
    StrList undefs;
    StrList unknown;
    StrList empty_defs;
    StrList empty_undefs;
    StrList empty_unknown;

    strlist_init(&defs);
    strlist_init(&undefs);
    strlist_init(&unknown);
    compile_parse_macros(log, &defs, &undefs, &unknown);
    check(list_has_item(&defs, "USB"), "compile macros: duplicate -DUSB");
    check(list_has_item(&defs, "CONFIG_USB=1"),
          "compile macros: numeric define keeps value");
    check(list_has_item(&defs, "FLAG"), "compile macros: bare define");
    check(list_has_item(&defs, "NAME=two words"),
          "compile macros: quoted value");
    check(list_has_item(&defs, "SPACED"),
          "compile macros: separate -D name");
    check(!list_has_item(&defs, "OLD"), "compile macros: -U is not a define");
    check(list_has_item(&undefs, "OLD"), "compile macros: -U captured");
    check(list_has_item(&unknown, "VERSION"),
          "compile macros: conflicting values become unknown");
    check(!list_has_item(&defs, "VERSION"),
          "compile macros: conflicting define removed");
    check(list_has_item(&unknown, "SEP"),
          "compile macros: repeated conflicting defines become unknown");
    check(list_has_item(&unknown, "CONFLICT"),
          "compile macros: -D and -U conflict becomes unknown");
    strlist_free(&defs);
    strlist_free(&undefs);
    strlist_free(&unknown);

    strlist_init(&empty_defs);
    strlist_init(&empty_undefs);
    strlist_init(&empty_unknown);
    compile_parse_macros("make[1]: Nothing to be done for 'all'.\n",
                         &empty_defs, &empty_undefs, &empty_unknown);
    check(empty_defs.count == 0 && empty_undefs.count == 0 &&
              empty_unknown.count == 0,
          "compile macros: output without flags yields empty set");
    strlist_free(&empty_defs);
    strlist_free(&empty_undefs);
    strlist_free(&empty_unknown);
}

#ifndef _WIN32
static void test_compile_trace_capture(void)
{
    char tmpl[] = "/tmp/si-trace-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char *make = compile_find_program("make");
    char *path = dir ? path_join(dir, "Makefile") : NULL;
    const char *rule =
        "all:\n\t@echo \"cc -DUSB -DCONFIG_USB=1 -c main.c\"\n";
    char *err = NULL;
    bool wrote;

    check(dir != NULL && make != NULL && path != NULL,
          "compile trace: temp project");
    if (!dir || !make || !path) {
        free(make);
        free(path);
        return;
    }
    wrote = file_write_atomic(path, rule, strlen(rule), &err);
    check(wrote, "compile trace: Makefile written");
    free(err);
    if (wrote) {
        CompilePlan plan_ok;

        compile_plan_init(&plan_ok);
        check(compile_plan_build(dir, NULL, 0, &plan_ok, &err),
              "compile trace: Makefile plan builds");
        if (plan_ok.count == 1 && compile_make_supports_trace(make)) {
            CompileProcess proc;
            Str out;

            str_init(&out);
            if (compile_process_start(&proc, dir, plan_ok.items[0].argv,
                                      &err)) {
                while (compile_process_poll(&proc, &out) > 0) {
                    struct timespec ts;

                    ts.tv_sec = 0;
                    ts.tv_nsec = 10 * 1000 * 1000;
                    nanosleep(&ts, NULL);
                }
                compile_process_close(&proc);
                {
                    StrList defs;
                    StrList undefs;
                    StrList unknown;

                    strlist_init(&defs);
                    strlist_init(&undefs);
                    strlist_init(&unknown);
                    compile_parse_macros(out.data ? out.data : "",
                                         &defs, &undefs, &unknown);
                    check(list_has_item(&defs, "USB"),
                          "compile trace: real make flags expose USB");
                    check(list_has_item(&defs, "CONFIG_USB=1"),
                          "compile trace: real make flags keep values");
                    strlist_free(&defs);
                    strlist_free(&undefs);
                    strlist_free(&unknown);
                }
            }
            free(err);
            err = NULL;
            str_free(&out);
        }
        compile_plan_free(&plan_ok);
    }
    remove(path);
    rmdir(dir);
    free(make);
    free(path);
}
#endif

static void test_compile_sanitize(void)
{
    Str out;
    const char *raw = "\x1b[31merror\x1b[0m\r\nx\ty\n";

    str_init(&out);
    compile_sanitize_append(&out, raw, strlen(raw));
    check(out.data && strstr(out.data, "error") != NULL,
          "compile: sanitize keeps text");
    check(out.data && strchr(out.data, 27) == NULL,
          "compile: sanitize strips escape");
    check(out.data && strstr(out.data, "x   y") != NULL,
          "compile: sanitize expands tabs");
    str_free(&out);
}

#ifndef _WIN32
static void test_compile_makefile_detection(void)
{
    char tmpl[] = "/tmp/si-compile-XXXXXX";
    char path[512];
    char *dir = mkdtemp(tmpl);
    CompilePlan plan;
    char *err = NULL;

    check(dir != NULL, "compile: temp dir created");
    if (!dir)
        return;
    snprintf(path, sizeof(path), "%s/Makefile", dir);
    check(file_write_atomic(path, "all:\n\t@true\n", 12, &err),
          "compile: write Makefile fixture");
    free(err);
    err = NULL;
    check(compile_has_makefile(dir), "compile: Makefile detected");
    compile_plan_init(&plan);
    check(compile_plan_build(dir, NULL, 0, &plan, &err),
          "compile: Makefile plan selected");
    check(plan.uses_make && plan.count == 1,
          "compile: Makefile uses make");
    compile_plan_free(&plan);
    remove(path);
    rmdir(dir);
}

static void test_compile_process(void)
{
    char *argv[] = { "/bin/sh", "-c",
                     "printf 'hello\\n'; printf 'err\\n' >&2; exit 7",
                     NULL };
    CompileProcess p;
    Str out;
    char *err = NULL;
    int i;

    memset(&p, 0, sizeof(p));
    p.fd = -1;
    str_init(&out);
    check(compile_process_start(&p, ".", argv, &err),
          "compile: process starts");
    for (i = 0; i < 300 && p.running; i++) {
        struct timespec ts;
        compile_process_poll(&p, &out);
        ts.tv_sec = 0;
        ts.tv_nsec = 10 * 1000 * 1000;
        nanosleep(&ts, NULL);
    }
    compile_process_poll(&p, &out);
    check(!p.running, "compile: process finishes");
    check(p.exit_code == 7, "compile: process exit code");
    check(out.data && strstr(out.data, "hello") != NULL,
          "compile: process captures stdout");
    check(out.data && strstr(out.data, "err") != NULL,
          "compile: process captures stderr");
    compile_process_close(&p);
    str_free(&out);
    free(err);
}
#endif

int main(int argc, char **argv)
{
    const char *root = argc > 1 ? argv[1] : "tests/fixtures/demo";

    test_utf8();
    test_buffer();
    test_names();
    test_syntax();
    test_syntax_inactive();
    test_syntax_build_macros();
    test_syntax_lists();
    test_type_keys();
    test_folds();
    test_compile_helpers();
    test_compile_plan();
    test_compile_macros();
#ifndef _WIN32
    test_compile_trace_capture();
#endif
    test_compile_sanitize();
#ifndef _WIN32
    test_state();
    test_compile_makefile_detection();
    test_compile_process();
    test_project_file_order();
#endif
    test_project(root);
    printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
