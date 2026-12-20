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

static bool cancel_relation_progress(void *ud, size_t files, size_t symbols,
                                     const char *path)
{
    (void)ud;
    (void)files;
    (void)symbols;
    (void)path;
    return false;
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
    StrList weak;
    StrList undefs;
    StrList unknown;
    StrList project;

    strlist_init(&defs);
    strlist_init(&weak);
    strlist_init(&undefs);
    strlist_init(&unknown);
    strlist_init(&project);
    strlist_push(&defs, "USB");
    strlist_push(&defs, "CONFIG_USB=1");
    strlist_push(&undefs, "OLD");
    strlist_push(&unknown, "CONFLICT");
    strlist_push(&project, "PROJECT_ONLY");
    syntax_set_build_macros(&defs, &weak, &undefs, &unknown);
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

    syntax_set_build_macros(NULL, NULL, NULL, NULL);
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
    strlist_free(&weak);
    strlist_free(&undefs);
    strlist_free(&unknown);
    strlist_free(&project);
    buf_free(b);
}

static void test_syntax_weak_macros(void)
{
    const char *text =
        "#ifdef WEAK_ON\n"
        "int weak_yes;\n"
        "#else\n"
        "int weak_no;\n"
        "#endif\n"
        "#if WEAK_ON\n"
        "int weak_value;\n"
        "#else\n"
        "int weak_else;\n"
        "#endif\n";
    Buffer *b = buf_create("weak.c", text, strlen(text));
    StrList defs;
    StrList weak;
    StrList undefs;
    StrList unknown;

    strlist_init(&defs);
    strlist_init(&weak);
    strlist_init(&undefs);
    strlist_init(&unknown);
    strlist_push(&weak, "WEAK_ON");
    syntax_set_build_macros(&defs, &weak, &undefs, &unknown);

    check(!syntax_line_all_kind(b, 1, HL_INACTIVE),
          "weak define activates an ifdef branch");
    check(syntax_line_all_kind(b, 3, HL_INACTIVE),
          "weak define grays the ifdef else branch");
    check(!syntax_line_all_kind(b, 6, HL_INACTIVE),
          "weak value leaves #if undecided");
    check(!syntax_line_all_kind(b, 8, HL_INACTIVE),
          "weak value leaves #if else undecided");

    syntax_set_build_macros(NULL, NULL, NULL, NULL);
    strlist_free(&defs);
    strlist_free(&weak);
    strlist_free(&undefs);
    strlist_free(&unknown);
    buf_free(b);
}

static void test_syntax_include_guard(void)
{
    const char *text =
        "/* header */\n"
        "#ifndef GUARD_H\n"
        "#define GUARD_H\n"
        "int guarded;\n"
        "#endif\n"
        "#ifndef GUARD_OTHER\n"
        "int other_guard;\n"
        "#endif\n";
    const char *bang =
        "#if !defined(GUARD_BANG)\n"
        "#define GUARD_BANG\n"
        "int bang_guarded;\n"
        "#endif\n";
    const char *pragma =
        "#pragma once\n"
        "#ifndef GUARD_PRAGMA\n"
        "#define GUARD_PRAGMA\n"
        "int pragma_guarded;\n"
        "#endif\n";
    Buffer *b = buf_create("guard.h", text, strlen(text));
    Buffer *b2 = buf_create("bang.h", bang, strlen(bang));
    Buffer *b3 = buf_create("pragma.h", pragma, strlen(pragma));
    StrList project;

    strlist_init(&project);
    strlist_push(&project, "GUARD_H");
    strlist_push(&project, "GUARD_OTHER");
    strlist_push(&project, "GUARD_BANG");
    strlist_push(&project, "GUARD_PRAGMA");
    syntax_set_project_macros(&project);

    check(!syntax_line_all_kind(b, 3, HL_INACTIVE),
          "project macro does not disable the file include guard");
    check(syntax_line_all_kind(b, 6, HL_INACTIVE),
          "a non-guard ifndef still follows project macros");
    check(!syntax_line_all_kind(b2, 2, HL_INACTIVE),
          "!defined include guard stays visible");
    check(!syntax_line_all_kind(b3, 3, HL_INACTIVE),
          "#pragma once before the guard is skipped");

    syntax_set_project_macros(NULL);
    strlist_free(&project);
    buf_free(b);
    buf_free(b2);
    buf_free(b3);
}

static bool mk_list_contains(const StrList *l, const char *item)
{
    size_t i;

    for (i = 0; i < l->count; i++) {
        if (strcmp(l->items[i], item) == 0)
            return true;
    }
    return false;
}

#ifndef _WIN32
static void test_makefile_macros(void)
{
    char tmpl[] = "/tmp/si-mk-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char *makefile = dir ? path_join(dir, "Makefile") : NULL;
    char *extra = dir ? path_join(dir, "extra.mk") : NULL;
    const char *mk_text =
        "SI_TEST_ESIM ?= 0\n"
        "SI_TEST_MODE := realtek\n"
        "SI_TEST_CFLAGS += -DFIXED=2\n"
        "SI_TEST_CPPFLAGS += -DFEATURE_ESIM=$(SI_TEST_ESIM) -UOLD\n"
        "SI_TEST_CFLAGS += -DFROM_SHELL=$(shell echo 1)\n"
        "SI_TEST_CFLAGS += -DCONFLICT=1\n"
        "SI_TEST_CXXFLAGS += -DCONFLICT=2\n"
        "ifeq ($(SI_TEST_MODE),realtek)\n"
        "SI_TEST_CFLAGS += -DRTK=1\n"
        "endif\n"
        "ifeq ($(shell echo yes),yes)\n"
        "SI_TEST_CFLAGS += -DMAYBE_ON\n"
        "endif\n"
        "ifeq ($(SI_TEST_EMPTY),)\n"
        "SI_TEST_CFLAGS += -DEMPTY_OK=1\n"
        "endif\n"
        "SI_TEST_WEAK ?= 1\n"
        "ifdef SI_TEST_WEAK\n"
        "SI_TEST_CFLAGS += -DWEAK_IFDEF\n"
        "else\n"
        "SI_TEST_CFLAGS += -DWEAK_IFNDEF\n"
        "endif\n"
        "include extra.mk\n";
    const char *extra_text = "SI_TEST_DEFINES += -DEXTRA=7\n";
    StrList defines;
    StrList weak;
    StrList undefs;
    StrList unknown;
    char *err = NULL;
    bool ok;

    check(dir != NULL && makefile != NULL && extra != NULL,
          "makefile macros: temp project");
    if (!dir || !makefile || !extra) {
        free(makefile);
        free(extra);
        return;
    }
    ok = file_write_atomic(makefile, mk_text, strlen(mk_text), &err) &&
         file_write_atomic(extra, extra_text, strlen(extra_text), &err);
    check(ok, "makefile macros: fixture written");
    if (!ok) {
        free(err);
        free(makefile);
        free(extra);
        return;
    }
    strlist_init(&defines);
    strlist_init(&weak);
    strlist_init(&undefs);
    strlist_init(&unknown);
    check(compile_parse_makefile(dir, makefile, &defines, &weak, &undefs,
                                 &unknown, &err),
          "makefile macros: parsed");
    check(mk_list_contains(&defines, "FIXED=2"),
          "makefile macro: appended -D value");
    check(mk_list_contains(&weak, "FEATURE_ESIM"),
          "makefile macro: ?= default is weak");
    check(!mk_list_contains(&defines, "FEATURE_ESIM=0"),
          "makefile macro: ?= default is not a definite value");
    check(mk_list_contains(&defines, "RTK=1"),
          "makefile macro: known ifeq branch");
    check(mk_list_contains(&defines, "EMPTY_OK=1"),
          "makefile macro: empty-side ifeq compares empty strings");
    check(mk_list_contains(&defines, "EXTRA=7"),
          "makefile macro: included .mk parsed");
    check(mk_list_contains(&undefs, "OLD"),
          "makefile macro: -U captured");
    check(mk_list_contains(&weak, "FROM_SHELL"),
          "makefile macro: shell value is weak");
    check(mk_list_contains(&unknown, "CONFLICT"),
          "makefile macro: conflicting values stay unknown");
    check(mk_list_contains(&unknown, "MAYBE_ON"),
          "makefile macro: unknown branch is unknown");
    check(!mk_list_contains(&defines, "MAYBE_ON"),
          "makefile macro: unknown branch is not definite");
    check(mk_list_contains(&unknown, "WEAK_IFDEF") &&
          mk_list_contains(&unknown, "WEAK_IFNDEF"),
          "makefile macro: weak ifdef keeps both branches undecided");
    check(!mk_list_contains(&defines, "WEAK_IFDEF") &&
          !mk_list_contains(&defines, "WEAK_IFNDEF"),
          "makefile macro: weak ifdef never picks a definite branch");

    strlist_free(&defines);
    strlist_free(&weak);
    strlist_free(&undefs);
    strlist_free(&unknown);
    free(err);
    remove(makefile);
    remove(extra);
    rmdir(dir);
    free(makefile);
    free(extra);
}
#endif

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

#ifndef _WIN32
static void test_include_file_index(void)
{
    char tmpl[] = "/tmp/si-inc-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char *main_c = NULL;
    char *part_inc = NULL;
    Project p;
    char *err = NULL;
    bool ok = dir != NULL;

    check(dir != NULL, "include file: temp project");
    if (!dir)
        return;
    main_c = path_join(dir, "main.c");
    part_inc = path_join(dir, "part.inc");
    ok = ok && file_write_atomic(part_inc,
                                 "static int inc_helper(int x)\n"
                                 "{\n"
                                 "    return x + 6;\n"
                                 "}\n",
                                 strlen("static int inc_helper(int x)\n"
                                        "{\n"
                                        "    return x + 6;\n"
                                        "}\n"), &err);
    free(err);
    err = NULL;
    ok = ok && file_write_atomic(main_c,
                                 "#include \"part.inc\"\n"
                                 "\n"
                                 "int inc_probe(void)\n"
                                 "{\n"
                                 "    return inc_helper(1);\n"
                                 "}\n",
                                 strlen("#include \"part.inc\"\n"
                                        "\n"
                                        "int inc_probe(void)\n"
                                        "{\n"
                                        "    return inc_helper(1);\n"
                                        "}\n"), &err);
    free(err);
    err = NULL;
    check(ok, "include file: write sources");
    if (ok && project_load(&p, dir, NULL, NULL, &err)) {
        int probe = -1;
        int helper = -1;
        IntList ids;
        size_t i;
        check(p.file_count == 2, "include file: two files indexed");
        intlist_init(&ids);
        project_find_symbols(&p, "inc_probe", &ids);
        for (i = 0; i < ids.count; i++) {
            if (p.syms[ids.items[i]].kind == SYM_FUNCTION)
                probe = (int)ids.items[i];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "inc_helper", &ids);
        for (i = 0; i < ids.count; i++) {
            if (p.syms[ids.items[i]].kind == SYM_FUNCTION)
                helper = (int)ids.items[i];
        }
        intlist_free(&ids);
        check(helper >= 0, "include file: function in .inc is indexed");
        if (helper >= 0) {
            check(strcmp(p.files[p.syms[helper].file_index].rel,
                         "part.inc") == 0,
                  "include file: function belongs to .inc");
        }
        if (probe >= 0 && helper >= 0) {
            SymbolContext ctx;
            {
                char *rerr = NULL;
                check(project_build_relations(&p, NULL, NULL, &rerr),
                      "include file: relations built");
                free(rerr);
            }
            check(project_context(&p, probe, &ctx),
                  "include file: probe context");
            check(ctx.callees.count == 1 &&
                  ctx.callees.items[0] == helper,
                  "include file: static .inc helper is reachable");
            symbol_context_free(&ctx);
        }
        project_free(&p);
    } else {
        check(false, "include file: project loads");
    }
    free(err);
    free(main_c);
    free(part_inc);
    if (dir) {
        char *mp = path_join(dir, "main.c");
        char *ip = path_join(dir, "part.inc");
        if (mp) remove(mp);
        if (ip) remove(ip);
        free(mp);
        free(ip);
        rmdir(dir);
    }
}
#endif

#ifndef _WIN32
static void test_scan_build_depth(void)
{
    char tmpl[] = "/tmp/si-depth-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char *src = NULL;
    char *deep = NULL;
    char *deep_build = NULL;
    char *build = NULL;
    char *nm = NULL;
    char *deep_c = NULL;
    char *gen_c = NULL;
    char *nm_c = NULL;
    Project p;
    char *err = NULL;
    bool ok = dir != NULL;

    check(dir != NULL, "scan depth: temp project");
    if (!dir)
        return;
    src = path_join(dir, "src");
    deep = path_join(src, "deep");
    deep_build = path_join(deep, "build");
    build = path_join(dir, "build");
    nm = path_join(dir, "node_modules");
    ok = ok && mkdir(src, 0755) == 0;
    ok = ok && mkdir(deep, 0755) == 0;
    ok = ok && mkdir(deep_build, 0755) == 0;
    ok = ok && mkdir(build, 0755) == 0;
    ok = ok && mkdir(nm, 0755) == 0;
    deep_c = path_join(deep_build, "deep.c");
    gen_c = path_join(build, "generated.c");
    nm_c = path_join(nm, "ignored.c");
    ok = ok && file_write_atomic(deep_c,
                                 "int deep_only(void)\n"
                                 "{\n"
                                 "    return 7;\n"
                                 "}\n",
                                 strlen("int deep_only(void)\n"
                                        "{\n"
                                        "    return 7;\n"
                                        "}\n"), &err);
    free(err);
    err = NULL;
    ok = ok && file_write_atomic(gen_c, "int generated(void) { return 1; }\n",
                                 strlen("int generated(void) { return 1; }\n"),
                                 &err);
    free(err);
    err = NULL;
    ok = ok && file_write_atomic(nm_c, "int ignored(void) { return 2; }\n",
                                 strlen("int ignored(void) { return 2; }\n"),
                                 &err);
    free(err);
    err = NULL;
    check(ok, "scan depth: write tree");
    if (ok && project_load(&p, dir, NULL, NULL, &err)) {
        IntList ids;
        size_t i;
        int deep_idx = -1;
        check(p.file_count == 1, "scan depth: only the deep build file is indexed");
        if (p.file_count == 1) {
            check(strcmp(p.files[0].rel, "src/deep/build/deep.c") == 0,
                  "scan depth: deep build path");
        }
        intlist_init(&ids);
        project_find_symbols(&p, "deep_only", &ids);
        for (i = 0; i < ids.count; i++) {
            if (p.syms[ids.items[i]].kind == SYM_FUNCTION)
                deep_idx = (int)ids.items[i];
        }
        intlist_free(&ids);
        check(deep_idx >= 0, "scan depth: deep build symbol");
        project_free(&p);
    } else {
        check(false, "scan depth: project loads");
    }
    free(err);
    if (deep_c) remove(deep_c);
    if (gen_c) remove(gen_c);
    if (nm_c) remove(nm_c);
    if (deep_build) rmdir(deep_build);
    if (deep) rmdir(deep);
    if (src) rmdir(src);
    if (build) rmdir(build);
    if (nm) rmdir(nm);
    free(src);
    free(deep);
    free(deep_build);
    free(build);
    free(nm);
    free(deep_c);
    free(gen_c);
    free(nm_c);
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
    check(p.file_count == 4, "fixture file count");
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
            int handler_idx = -1;
            IntList hids;
            LocationList tree;
            SymbolContext hctx;
            size_t j;
            bool saw_table = false;
            intlist_init(&hids);
            project_find_symbols(&p, "demo_handler_alpha", &hids);
            for (j = 0; j < hids.count; j++) {
                if (p.syms[hids.items[j]].kind == SYM_FUNCTION)
                    handler_idx = (int)hids.items[j];
            }
            intlist_free(&hids);
            check(handler_idx >= 0, "file-scope table handler found");
            if (handler_idx >= 0) {
                check(project_context(&p, handler_idx, &hctx),
                      "file-scope table handler context");
                check(hctx.callers.count == 1,
                      "file-scope initializer is a reference caller");
                for (j = 0; j < hctx.callers.count; j++) {
                    const char *p = hctx.callers.items[j].preview;
                    if (p && strstr(p, "demo_table") != NULL)
                        saw_table = true;
                    if (p)
                        check(strstr(p, "[ref]") != NULL,
                              "file-scope initializer marked [ref]");
                }
                check(saw_table, "file-scope initializer names the table");
                symbol_context_free(&hctx);
                check(project_caller_tree(&p, handler_idx, &tree, 8),
                      "file-scope table caller tree");
                check(tree.count == 1, "file-scope table has one node");
                check(tree.count == 1 &&
                      tree.items[0].preview != NULL &&
                      strstr(tree.items[0].preview, "demo_table") != NULL,
                      "file-scope table node names the table");
                loclist_free(&tree);
            }
        }
        {
            /*
             * One table can register the same handler twice.  Both entries
             * are distinct call sites even though the caller is the same
             * variable symbol.
             */
            int xi_idx = -1;
            IntList xids;
            SymbolContext xctx;
            LocationList xtree;
            int lines[2] = {-1, -1};
            size_t j;
            bool saw_dupe_table = false;
            intlist_init(&xids);
            project_find_symbols(&p, "demo_handler_xi", &xids);
            for (j = 0; j < xids.count; j++) {
                if (p.syms[xids.items[j]].kind == SYM_FUNCTION)
                    xi_idx = (int)xids.items[j];
            }
            intlist_free(&xids);
            check(xi_idx >= 0, "duplicate table handler found");
            if (xi_idx >= 0) {
                check(project_context(&p, xi_idx, &xctx),
                      "duplicate table handler context");
                check(xctx.callers.count == 2,
                      "duplicate table entries keep both ref sites");
                for (j = 0; j < xctx.callers.count; j++) {
                    const char *p = xctx.callers.items[j].preview;
                    if (p && strstr(p, "demo_dupe_table") != NULL)
                        saw_dupe_table = true;
                }
                check(saw_dupe_table,
                      "duplicate table ref sites name the table");
                symbol_context_free(&xctx);
                check(project_caller_tree(&p, xi_idx, &xtree, 8),
                      "duplicate table handler caller tree");
                check(xtree.count == 2,
                      "duplicate table handler keeps two caller nodes");
                for (j = 0; j < xtree.count && j < 2; j++)
                    lines[j] = xtree.items[j].line;
                check(lines[0] > 0 && lines[1] > 0 && lines[0] != lines[1],
                      "duplicate table caller nodes point at distinct lines");
                loclist_free(&xtree);
            }
        }
        {
            /*
             * `demo_dispatch_table[idx].fn(1)` is a call through a global
             * function-pointer table.  The target must have both the table
             * registration [ref] and the dispatch caller [indirect].
             */
            int dispatch_idx = -1;
            IntList dids;
            SymbolContext dctx;
            LocationList dtree;
            size_t j;
            bool saw_registration = false;
            bool saw_indirect = false;
            bool saw_dispatch_caller = false;
            intlist_init(&dids);
            project_find_symbols(&p, "demo_dispatch_target", &dids);
            for (j = 0; j < dids.count; j++) {
                if (p.syms[dids.items[j]].kind == SYM_FUNCTION)
                    dispatch_idx = (int)dids.items[j];
            }
            intlist_free(&dids);
            check(dispatch_idx >= 0, "indirect dispatch target found");
            if (dispatch_idx >= 0) {
                check(project_context(&p, dispatch_idx, &dctx),
                      "indirect dispatch target context");
                check(dctx.callers.count == 2,
                      "indirect dispatch keeps registration and call");
                for (j = 0; j < dctx.callers.count; j++) {
                    const char *p = dctx.callers.items[j].preview;
                    if (!p)
                        continue;
                    if (strstr(p, "demo_dispatch_table") != NULL)
                        saw_registration = true;
                    if (strstr(p, "[indirect]") != NULL &&
                        strstr(p, "demo_dispatch_call") != NULL) {
                        saw_indirect = true;
                        saw_dispatch_caller = true;
                    }
                }
                check(saw_registration,
                      "indirect dispatch keeps the table registration");
                check(saw_dispatch_caller,
                      "indirect dispatch names the calling function");
                check(saw_indirect,
                      "indirect dispatch call is marked [indirect]");
                symbol_context_free(&dctx);
                check(project_caller_tree(&p, dispatch_idx, &dtree, 8),
                      "indirect dispatch caller tree");
                check(dtree.count == 2,
                      "indirect dispatch tree has two caller nodes");
                saw_indirect = false;
                for (j = 0; j < dtree.count; j++) {
                    const char *p = dtree.items[j].preview;
                    if (p && strstr(p, "[indirect]") != NULL &&
                        strstr(p, "demo_dispatch_call") != NULL)
                        saw_indirect = true;
                }
                check(saw_indirect,
                      "indirect dispatch tree marks the dispatch caller");
                loclist_free(&dtree);
            }
        }
        {
            /*
             * An array dimension macro is not the variable that owns the
             * initializer: static table[MAX] = { handler } must attribute the
             * reference to the table, not to MAX.
             */
            int mu_idx = -1;
            IntList mids;
            SymbolContext mctx;
            size_t j;
            bool saw_sized = false;
            bool saw_dimension = false;
            intlist_init(&mids);
            project_find_symbols(&p, "demo_handler_mu", &mids);
            for (j = 0; j < mids.count; j++) {
                if (p.syms[mids.items[j]].kind == SYM_FUNCTION)
                    mu_idx = (int)mids.items[j];
            }
            intlist_free(&mids);
            check(mu_idx >= 0, "sized table handler found");
            if (mu_idx >= 0) {
                check(project_context(&p, mu_idx, &mctx),
                      "sized table handler context");
                check(mctx.callers.count == 1,
                      "sized table reference has one caller");
                for (j = 0; j < mctx.callers.count; j++) {
                    const char *p = mctx.callers.items[j].preview;
                    if (p && strstr(p, "demo_sized_table[") != NULL)
                        saw_sized = true;
                    if (p && strstr(p, "#define") != NULL &&
                        strstr(p, "DEMO_TABLE_MAX") != NULL)
                        saw_dimension = true;
                }
                check(saw_sized, "sized table owns the reference");
                check(!saw_dimension,
                      "array dimension macro is not the caller");
                symbol_context_free(&mctx);
            }
        }
        {
            /*
             * Expression dimensions have their own last identifier
             * (DEMO_EXPR_LO); the declarator is still demo_expr_table.
             */
            int nu_idx = -1;
            IntList nids;
            SymbolContext nctx;
            size_t j;
            bool saw_expr = false;
            bool saw_dimension = false;
            intlist_init(&nids);
            project_find_symbols(&p, "demo_handler_nu", &nids);
            for (j = 0; j < nids.count; j++) {
                if (p.syms[nids.items[j]].kind == SYM_FUNCTION)
                    nu_idx = (int)nids.items[j];
            }
            intlist_free(&nids);
            check(nu_idx >= 0, "expression table handler found");
            if (nu_idx >= 0) {
                check(project_context(&p, nu_idx, &nctx),
                      "expression table handler context");
                check(nctx.callers.count == 1,
                      "expression table reference has one caller");
                for (j = 0; j < nctx.callers.count; j++) {
                    const char *p = nctx.callers.items[j].preview;
                    if (p && strstr(p, "demo_expr_table[") != NULL)
                        saw_expr = true;
                    if (p && strstr(p, "#define") != NULL &&
                        strstr(p, "DEMO_EXPR_LO") != NULL)
                        saw_dimension = true;
                }
                check(saw_expr, "expression table owns the reference");
                check(!saw_dimension,
                      "expression dimension identifier is not the caller");
                symbol_context_free(&nctx);
            }
        }
        {
            /*
             * A trailing section annotation must not become the variable
             * that owns the initializer.  __read_mostly / __initmv are
             * macros; __gss_desc is a real variable and keeps its name.
             */
            int ann_idx = -1;
            IntList aids;
            SymbolContext actx;
            size_t j;
            bool saw_link = false;
            bool saw_mv = false;
            bool saw_annotation = false;
            intlist_init(&aids);
            project_find_symbols(&p, "annotation_setup", &aids);
            for (j = 0; j < aids.count; j++) {
                if (p.syms[aids.items[j]].kind == SYM_FUNCTION)
                    ann_idx = (int)aids.items[j];
            }
            intlist_free(&aids);
            check(ann_idx >= 0, "annotation handler found");
            if (ann_idx >= 0) {
                check(project_context(&p, ann_idx, &actx),
                      "annotation handler context");
                check(actx.callers.count == 2,
                      "both annotated tables reference the handler");
                for (j = 0; j < actx.callers.count; j++) {
                    const char *pv = actx.callers.items[j].preview;
                    if (pv && strstr(pv, "annotation_link_ops") != NULL)
                        saw_link = true;
                    if (pv && strstr(pv, "annotation_mv") != NULL)
                        saw_mv = true;
                    if (pv && (strstr(pv, "__read_mostly") != NULL ||
                               strstr(pv, "__initmv") != NULL))
                        saw_annotation = true;
                }
                check(saw_link, "trailing __read_mostly is not the caller");
                check(saw_mv, "trailing __initmv is not the caller");
                check(!saw_annotation,
                      "section annotation does not own initializer refs");
                symbol_context_free(&actx);
            }
        }
        {
            bool gss_var = false;
            bool flags_var = false;
            bool annotation_var = false;
            IntList aids;
            size_t j;
            intlist_init(&aids);
            project_find_symbols(&p, "__gss_desc", &aids);
            for (j = 0; j < aids.count; j++) {
                if (p.syms[aids.items[j]].kind == SYM_VARIABLE)
                    gss_var = true;
            }
            intlist_free(&aids);
            intlist_init(&aids);
            project_find_symbols(&p, "annotation_flags", &aids);
            for (j = 0; j < aids.count; j++) {
                if (p.syms[aids.items[j]].kind == SYM_VARIABLE)
                    flags_var = true;
            }
            intlist_free(&aids);
            intlist_init(&aids);
            project_find_symbols(&p, "__maybe_unused", &aids);
            for (j = 0; j < aids.count; j++) {
                if (p.syms[aids.items[j]].kind == SYM_VARIABLE)
                    annotation_var = true;
            }
            intlist_free(&aids);
            check(gss_var, "__gss_desc keeps its leading __ name");
            check(flags_var, "trailing __maybe_unused is not the variable");
            check(!annotation_var,
                  "annotation macro is not indexed as a variable");
        }
        {
            /*
             * A static variable named like a project function binds only
             * inside its own translation unit.  main.c's
             * &visibility_target must still reference the util.h function,
             * while the local use stays a variable use.
             */
            int fn_idx = -1;
            IntList vids;
            SymbolContext vctx;
            size_t j;
            int protos = 0;
            int vars = 0;
            int fns = 0;
            bool saw_ref = false;
            bool saw_local = false;
            intlist_init(&vids);
            project_find_symbols(&p, "visibility_target", &vids);
            for (j = 0; j < vids.count; j++) {
                Symbol *s = &p.syms[vids.items[j]];
                if (s->kind == SYM_VARIABLE)
                    vars++;
                else if (s->kind == SYM_PROTOTYPE)
                    protos++;
                else if (s->kind == SYM_FUNCTION) {
                    fns++;
                    fn_idx = (int)vids.items[j];
                }
            }
            intlist_free(&vids);
            check(protos == 1, "header declares visibility_target");
            check(fns == 1, "util.c defines visibility_target");
            check(vars == 1, "static visibility_target stays a variable");
            check(fn_idx >= 0, "visibility_target function found");
            if (fn_idx >= 0) {
                check(project_context(&p, fn_idx, &vctx),
                      "visibility_target context");
                check(vctx.callers.count == 1,
                      "only the cross-file address reference is an edge");
                for (j = 0; j < vctx.callers.count; j++) {
                    const char *pv = vctx.callers.items[j].preview;
                    if (pv && strstr(pv, "visibility_ref") != NULL &&
                        strstr(pv, "[ref]") != NULL)
                        saw_ref = true;
                    if (pv && strstr(pv, "visibility_local_use") != NULL)
                        saw_local = true;
                }
                check(saw_ref,
                      "&visibility_target is a project function ref");
                check(!saw_local,
                      "same-file static variable use is not a function ref");
                symbol_context_free(&vctx);
            }
        }
        {
            int beta_idx = -1;
            IntList bids;
            SymbolContext bctx;
            size_t j;
            bool saw_table = false;
            bool saw_saved = false;
            bool saw_function = false;
            intlist_init(&bids);
            project_find_symbols(&p, "demo_handler_beta", &bids);
            for (j = 0; j < bids.count; j++) {
                if (p.syms[bids.items[j]].kind == SYM_FUNCTION)
                    beta_idx = (int)bids.items[j];
            }
            intlist_free(&bids);
            check(beta_idx >= 0, "macro-prefix function target found");
            if (beta_idx >= 0) {
                check(project_context(&p, beta_idx, &bctx),
                      "macro-prefix function target context");
                check(bctx.callers.count == 2,
                      "macro-prefix function body adds its own caller");
                for (j = 0; j < bctx.callers.count; j++) {
                    const char *p = bctx.callers.items[j].preview;
                    if (p && strstr(p, "demo_table") != NULL)
                        saw_table = true;
                    if (p && strstr(p, "demo_saved_handler") != NULL)
                        saw_saved = true;
                    if (p && strstr(p, "demo_macro_prefix_register") != NULL)
                        saw_function = true;
                }
                check(saw_table, "table registration remains a caller");
                check(saw_function,
                      "macro-prefix body is attributed to the function");
                check(!saw_saved,
                      "function body cannot borrow a global variable");
                symbol_context_free(&bctx);
            }
        }
        {
            IntList pids;
            SymbolContext pctx;
            size_t j;
            int probe_idx = -1;
            bool saw_foreign_proto = false;
            intlist_init(&pids);
            project_find_symbols(&p, "demo_proto_visibility_probe", &pids);
            for (j = 0; j < pids.count; j++) {
                if (p.syms[pids.items[j]].kind == SYM_FUNCTION)
                    probe_idx = (int)pids.items[j];
            }
            intlist_free(&pids);
            check(probe_idx >= 0, "prototype visibility probe found");
            if (probe_idx >= 0) {
                check(project_context(&p, probe_idx, &pctx),
                      "prototype visibility probe context");
                for (j = 0; j < pctx.callees.count; j++) {
                    int ci = pctx.callees.items[j];
                    if (ci >= 0 && (size_t)ci < p.sym_count &&
                        strcmp(p.syms[ci].name,
                               "demo_proto_only_target") == 0)
                        saw_foreign_proto = true;
                }
                check(!saw_foreign_proto,
                      "prototype in another .c is not a call target");
                symbol_context_free(&pctx);
            }
        }
        {
            int eps_idx = -1;
            IntList eids;
            SymbolContext ectx;
            size_t j;
            bool saw_slot = false;
            bool saw_fp_table = false;
            intlist_init(&eids);
            project_find_symbols(&p, "demo_handler_epsilon", &eids);
            for (j = 0; j < eids.count; j++) {
                if (p.syms[eids.items[j]].kind == SYM_FUNCTION)
                    eps_idx = (int)eids.items[j];
            }
            intlist_free(&eids);
            check(eps_idx >= 0, "function-pointer handler found");
            if (eps_idx >= 0) {
                check(project_context(&p, eps_idx, &ectx),
                      "function-pointer handler context");
                check(ectx.callers.count == 2,
                      "raw function-pointer declarations register handlers");
                for (j = 0; j < ectx.callers.count; j++) {
                    const char *pv = ectx.callers.items[j].preview;
                    if (pv && strstr(pv, "demo_fp_slot") != NULL)
                        saw_slot = true;
                    if (pv && strstr(pv, "demo_fp_table") != NULL)
                        saw_fp_table = true;
                    if (pv)
                        check(strstr(pv, "[ref]") != NULL,
                              "function-pointer registration marked [ref]");
                }
                check(saw_slot, "scalar function-pointer initializer owner");
                check(saw_fp_table, "function-pointer array initializer owner");
                symbol_context_free(&ectx);
            }
        }
        {
            static const char *const handlers[] = {
                "demo_handler_kappa", "demo_handler_lambda"
            };
            IntList aids;
            size_t j;
            bool saw_table = false;
            bool saw_member = false;
            intlist_init(&aids);
            project_find_symbols(&p, "demo_anon_table", &aids);
            for (j = 0; j < aids.count; j++) {
                if (p.syms[aids.items[j]].kind == SYM_VARIABLE)
                    saw_table = true;
            }
            intlist_free(&aids);
            check(saw_table,
                  "anonymous aggregate table named after its declarator");
            intlist_init(&aids);
            project_find_symbols(&p, "fn", &aids);
            for (j = 0; j < aids.count; j++) {
                if (p.syms[aids.items[j]].kind == SYM_VARIABLE)
                    saw_member = true;
            }
            intlist_free(&aids);
            check(!saw_member,
                  "function-pointer member is not a variable symbol");
            for (j = 0; j < SI_ARRAY_LEN(handlers); j++) {
                int idx = -1;
                IntList hids;
                SymbolContext actx;
                bool saw_owner = false;
                size_t q;
                intlist_init(&hids);
                project_find_symbols(&p, handlers[j], &hids);
                for (q = 0; q < hids.count; q++) {
                    if (p.syms[hids.items[q]].kind == SYM_FUNCTION)
                        idx = (int)hids.items[q];
                }
                intlist_free(&hids);
                check(idx >= 0, "anonymous table handler found");
                if (idx < 0)
                    continue;
                check(project_context(&p, idx, &actx),
                      "anonymous table handler context");
                check(actx.callers.count == 1,
                      "anonymous table handler has one owner");
                for (q = 0; q < actx.callers.count; q++) {
                    const char *pv = actx.callers.items[q].preview;
                    if (pv && strstr(pv, "demo_anon_table") != NULL &&
                        strstr(pv, "[ref]") != NULL)
                        saw_owner = true;
                }
                check(saw_owner, "anonymous table names the owner variable");
                symbol_context_free(&actx);
            }
        }
        {
            static const char *const bogus_names[] = {
                "DEMO_ARRAY_DIM", "demo_macro_payload",
                "DEMO_BARE_EXTERN_CALL", "STACK_OF",
                "DEMO_CHAIN_ONE", "DEMO_CHAIN_TWO"
            };
            size_t q;
            for (q = 0; q < SI_ARRAY_LEN(bogus_names); q++) {
                IntList bids;
                size_t j;
                bool bogus = false;
                intlist_init(&bids);
                project_find_symbols(&p, bogus_names[q], &bids);
                for (j = 0; j < bids.count; j++) {
                    if (p.syms[bids.items[j]].kind == SYM_FUNCTION ||
                        p.syms[bids.items[j]].kind == SYM_PROTOTYPE)
                        bogus = true;
                }
                intlist_free(&bids);
                check(!bogus,
                      "macro call in a declarator is not a function symbol");
            }
            {
                IntList eids;
                size_t j;
                bool saw_extern_proto = false;
                intlist_init(&eids);
                project_find_symbols(&p, "demo_extern_returns", &eids);
                for (j = 0; j < eids.count; j++) {
                    if (p.syms[eids.items[j]].kind == SYM_PROTOTYPE)
                        saw_extern_proto = true;
                }
                intlist_free(&eids);
                check(saw_extern_proto,
                      "extern \"C\" block still indexes its prototypes");
            }
            {
                IntList eids;
                size_t j;
                bool saw_attr_proto = false;
                intlist_init(&eids);
                project_find_symbols(&p, "demo_attr_probe", &eids);
                for (j = 0; j < eids.count; j++) {
                    if (p.syms[eids.items[j]].kind == SYM_PROTOTYPE)
                        saw_attr_proto = true;
                }
                intlist_free(&eids);
                check(saw_attr_proto,
                      "trailing attribute macro keeps the prototype");
            }
        }
        {
            IntList mids;
            size_t j;
            bool saw_function = false;
            intlist_init(&mids);
            project_find_symbols(&p, "demo_after_comment", &mids);
            for (j = 0; j < mids.count; j++) {
                if (p.syms[mids.items[j]].kind == SYM_FUNCTION)
                    saw_function = true;
            }
            intlist_free(&mids);
            check(saw_function,
                  "multiline #define comment keeps following functions");
        }
        {
            IntList oids;
            IntList cids;
            size_t j;
            int owner = -1;
            int callee = -1;
            bool saw_callee = false;
            SymbolContext ictx;
            intlist_init(&oids);
            intlist_init(&cids);
            project_find_symbols(&p, "demo_if0_before", &oids);
            for (j = 0; j < oids.count; j++) {
                if (p.syms[oids.items[j]].kind == SYM_FUNCTION)
                    owner = (int)oids.items[j];
            }
            project_find_symbols(&p, "demo_if0_after", &cids);
            for (j = 0; j < cids.count; j++) {
                if (p.syms[cids.items[j]].kind == SYM_FUNCTION) {
                    callee = (int)cids.items[j];
                    saw_callee = true;
                }
            }
            check(owner >= 0 && saw_callee,
                  "#if 0 half-open braces keep following functions");
            if (owner >= 0 && callee >= 0) {
                check(project_context(&p, callee, &ictx),
                      "#if 0 following function context");
                check(ictx.callers.count >= 1,
                      "#if 0 following function is called");
                check(ictx.callers.items[0].preview != NULL &&
                      strstr(ictx.callers.items[0].preview,
                             "demo_if0_before") != NULL,
                      "#if 0 call after #endif belongs to the function");
                symbol_context_free(&ictx);
            }
            intlist_free(&oids);
            intlist_free(&cids);
        }
        {
            IntList mids;
            size_t j;
            bool saw_function = false;
            intlist_init(&mids);
            project_find_symbols(&p, "demo_macro_return", &mids);
            for (j = 0; j < mids.count; j++) {
                if (p.syms[mids.items[j]].kind == SYM_FUNCTION &&
                    p.syms[mids.items[j]].signature != NULL &&
                    strstr(p.syms[mids.items[j]].signature,
                           "DEMO_API") != NULL)
                    saw_function = true;
            }
            intlist_free(&mids);
            check(saw_function,
                  "return-type macro is part of the function signature");
        }
        {
            static const char *const targets[] = {
                "new", "delete", "class"
            };
            static const char *const callers[] = {
                "delete", "class", "reserved_name_probe"
            };
            size_t k;
            for (k = 0; k < SI_ARRAY_LEN(targets); k++) {
                int idx = -1;
                IntList fids;
                SymbolContext rctx;
                size_t j;
                bool saw_caller = false;
                intlist_init(&fids);
                project_find_symbols(&p, targets[k], &fids);
                for (j = 0; j < fids.count; j++) {
                    if (p.syms[fids.items[j]].kind == SYM_FUNCTION)
                        idx = (int)fids.items[j];
                }
                intlist_free(&fids);
                check(idx >= 0, "C identifier looks like a C++ keyword");
                if (idx >= 0) {
                    check(project_context(&p, idx, &rctx),
                          "keyword-named C function context");
                    for (j = 0; j < rctx.callers.count; j++) {
                        const char *pv = rctx.callers.items[j].preview;
                        if (pv && strstr(pv, callers[k]) != NULL)
                            saw_caller = true;
                    }
                    check(saw_caller,
                          "C++ keyword is not filtered from C call edges");
                    symbol_context_free(&rctx);
                }
            }
        }
        {
            static const char *const handlers[] = {
                "demo_handler_zeta", "demo_handler_eta"
            };
            static const char *const owners[] = {
                "demo_cond_table", "demo_after_table"
            };
            size_t k;
            for (k = 0; k < SI_ARRAY_LEN(handlers); k++) {
                int idx = -1;
                IntList cids;
                SymbolContext cctx;
                size_t j;
                bool saw_owner = false;
                intlist_init(&cids);
                project_find_symbols(&p, handlers[k], &cids);
                for (j = 0; j < cids.count; j++) {
                    if (p.syms[cids.items[j]].kind == SYM_FUNCTION)
                        idx = (int)cids.items[j];
                }
                intlist_free(&cids);
                check(idx >= 0, "conditional table handler found");
                if (idx >= 0) {
                    check(project_context(&p, idx, &cctx),
                          "conditional table handler context");
                    check(cctx.callers.count == 1,
                          "conditional opener keeps one owner");
                    for (j = 0; j < cctx.callers.count; j++) {
                        const char *pv = cctx.callers.items[j].preview;
                        if (pv && strstr(pv, owners[k]) != NULL)
                            saw_owner = true;
                    }
                    check(saw_owner,
                          "conditional opener does not leak its owner");
                    symbol_context_free(&cctx);
                }
            }
        }
        {
            static const char *const handlers[] = {
                "demo_handler_theta", "demo_handler_iota"
            };
            size_t k;
            bool saw_table = false;
            IntList tids;
            size_t j;
            intlist_init(&tids);
            project_find_symbols(&p, "demo_cond_inner", &tids);
            for (j = 0; j < tids.count; j++) {
                if (p.syms[tids.items[j]].kind == SYM_VARIABLE)
                    saw_table = true;
            }
            intlist_free(&tids);
            check(saw_table, "initializer open across #if keeps its variable");
            for (k = 0; k < SI_ARRAY_LEN(handlers); k++) {
                int idx = -1;
                IntList hids;
                SymbolContext ictx;
                bool saw_owner = false;
                intlist_init(&hids);
                project_find_symbols(&p, handlers[k], &hids);
                for (j = 0; j < hids.count; j++) {
                    if (p.syms[hids.items[j]].kind == SYM_FUNCTION)
                        idx = (int)hids.items[j];
                }
                intlist_free(&hids);
                check(idx >= 0, "conditional inner handler found");
                if (idx < 0)
                    continue;
                check(project_context(&p, idx, &ictx),
                      "conditional inner handler context");
                check(ictx.callers.count == 1,
                      "conditional inner handler has one owner");
                for (j = 0; j < ictx.callers.count; j++) {
                    const char *pv = ictx.callers.items[j].preview;
                    if (pv && strstr(pv, "demo_cond_inner") != NULL)
                        saw_owner = true;
                }
                check(saw_owner,
                      "conditional inner handler keeps the table owner");
                symbol_context_free(&ictx);
            }
        }
        {
            int delta_idx = -1;
            IntList dids;
            SymbolContext dctx;
            size_t j;
            bool saw_tail = false;
            intlist_init(&dids);
            project_find_symbols(&p, "demo_handler_delta", &dids);
            for (j = 0; j < dids.count; j++) {
                if (p.syms[dids.items[j]].kind == SYM_FUNCTION)
                    delta_idx = (int)dids.items[j];
            }
            intlist_free(&dids);
            check(delta_idx >= 0, "tail table handler found");
            if (delta_idx >= 0) {
                check(project_context(&p, delta_idx, &dctx),
                      "tail table handler context");
                check(dctx.callers.count == 1,
                      "table after the last function is still scanned");
                for (j = 0; j < dctx.callers.count; j++) {
                    const char *pv = dctx.callers.items[j].preview;
                    if (pv && strstr(pv, "demo_tail_table") != NULL)
                        saw_tail = true;
                }
                check(saw_tail, "tail table names the owner variable");
                symbol_context_free(&dctx);
            }
        }
        {
            int gamma_idx = -1;
            IntList gids;
            SymbolContext gctx;
            size_t j;
            bool saw_split = false;
            intlist_init(&gids);
            project_find_symbols(&p, "demo_handler_gamma", &gids);
            for (j = 0; j < gids.count; j++) {
                if (p.syms[gids.items[j]].kind == SYM_FUNCTION)
                    gamma_idx = (int)gids.items[j];
            }
            intlist_free(&gids);
            check(gamma_idx >= 0, "split-line table handler found");
            if (gamma_idx >= 0) {
                check(project_context(&p, gamma_idx, &gctx),
                      "split-line table handler context");
                check(gctx.callers.count == 1,
                      "split-line initializer has one caller");
                for (j = 0; j < gctx.callers.count; j++) {
                    const char *pv = gctx.callers.items[j].preview;
                    if (pv && strstr(pv, "demo_split_table") != NULL)
                        saw_split = true;
                }
                check(saw_split,
                      "equal sign on a later line keeps the table owner");
                symbol_context_free(&gctx);
            }
        }
        {
            int attr_array_idx = -1;
            int attr_macro_var_idx = -1;
            IntList aids;
            size_t j;
            intlist_init(&aids);
            project_find_symbols(&p, "demo_attr_array", &aids);
            for (j = 0; j < aids.count; j++) {
                if (p.syms[aids.items[j]].kind == SYM_VARIABLE)
                    attr_array_idx = (int)aids.items[j];
            }
            intlist_free(&aids);
            intlist_init(&aids);
            project_find_symbols(&p, "DEMO_ALIGN_ATTR", &aids);
            for (j = 0; j < aids.count; j++) {
                if (p.syms[aids.items[j]].kind == SYM_VARIABLE)
                    attr_macro_var_idx = (int)aids.items[j];
            }
            intlist_free(&aids);
            check(attr_array_idx >= 0,
                  "alignment macro does not hide the array name");
            check(attr_macro_var_idx < 0,
                  "alignment macro is not indexed as the variable");
        }
        {
            IntList fids;
            size_t j;
            bool bogus = false;
            intlist_init(&fids);
            project_find_symbols(&p, "demo_result_t", &fids);
            for (j = 0; j < fids.count; j++) {
                SymbolKind kind = p.syms[fids.items[j]].kind;
                if (kind == SYM_FUNCTION || kind == SYM_PROTOTYPE)
                    bogus = true;
            }
            intlist_free(&fids);
            check(!bogus,
                  "function-pointer member type is not a function symbol");
        }
        {
            IntList aids;
            size_t j;
            bool saw_attr = false;
            intlist_init(&aids);
            project_find_symbols(&p, "demo_attr_gnu", &aids);
            for (j = 0; j < aids.count; j++) {
                if (p.syms[aids.items[j]].kind == SYM_VARIABLE)
                    saw_attr = true;
            }
            intlist_free(&aids);
            check(saw_attr,
                  "attribute suffix is not mistaken for a variable name");
            intlist_init(&aids);
            project_find_symbols(&p, "aligned", &aids);
            for (j = 0; j < aids.count; j++) {
                SymbolKind kind = p.syms[aids.items[j]].kind;
                if (kind == SYM_FUNCTION || kind == SYM_PROTOTYPE)
                    saw_attr = false;
            }
            intlist_free(&aids);
            check(saw_attr,
                  "attribute argument is not a function symbol");
        }
        {
            int probe_idx = -1;
            int header_probe_idx = -1;
            IntList ids;
            size_t j;
            SymbolContext pctx;
            intlist_init(&ids);
            project_find_symbols(&p, "demo_cross_static_probe", &ids);
            for (j = 0; j < ids.count; j++) {
                if (p.syms[ids.items[j]].kind == SYM_FUNCTION)
                    probe_idx = (int)ids.items[j];
            }
            intlist_free(&ids);
            intlist_init(&ids);
            project_find_symbols(&p, "demo_header_static_probe", &ids);
            for (j = 0; j < ids.count; j++) {
                if (p.syms[ids.items[j]].kind == SYM_FUNCTION)
                    header_probe_idx = (int)ids.items[j];
            }
            intlist_free(&ids);
            check(probe_idx >= 0, "cross-file static probe is indexed");
            check(header_probe_idx >= 0, "header static probe is indexed");
            if (probe_idx >= 0) {
                check(project_context(&p, probe_idx, &pctx),
                      "cross-file static probe context");
                check(pctx.callees.count == 0,
                      "static free function in another .c is unreachable");
                symbol_context_free(&pctx);
            }
            if (header_probe_idx >= 0) {
                check(project_context(&p, header_probe_idx, &pctx),
                      "header static probe context");
                check(pctx.callees.count == 1 &&
                      p.syms[pctx.callees.items[0]].kind == SYM_FUNCTION &&
                      strcmp(p.syms[pctx.callees.items[0]].name,
                             "util_header_helper") == 0,
                      "static inline header function remains reachable");
                symbol_context_free(&pctx);
            }
        }
        {
            int target_idx = -1;
            IntList tid;
            SymbolContext tctx;
            size_t j;
            bool saw_shadow_caller = false;
            intlist_init(&tid);
            project_find_symbols(&p, "demo_shadow_target", &tid);
            for (j = 0; j < tid.count; j++) {
                if (p.syms[tid.items[j]].kind == SYM_FUNCTION)
                    target_idx = (int)tid.items[j];
            }
            intlist_free(&tid);
            check(target_idx >= 0, "shadow target function found");
            if (target_idx >= 0) {
                check(project_context(&p, target_idx, &tctx),
                      "shadow target context");
                for (j = 0; j < tctx.callers.count; j++) {
                    const char *pv = tctx.callers.items[j].preview;
                    if (pv && strstr(pv, "demo_shadow_probe") != NULL)
                        saw_shadow_caller = true;
                }
                check(!saw_shadow_caller,
                      "local variable shadows a function reference");
                symbol_context_free(&tctx);
            }
        }
        {
            IntList did;
            size_t j;
            bool bogus_proto = false;
            intlist_init(&did);
            project_find_symbols(&p, "demo_doxygen_probe", &did);
            for (j = 0; j < did.count; j++) {
                SymbolKind kind = p.syms[did.items[j]].kind;
                if (kind == SYM_FUNCTION || kind == SYM_PROTOTYPE)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(!bogus_proto,
                  "doxygen #type placeholder is not a function symbol");

            intlist_init(&did);
            project_find_symbols(&p, "demo_release_attr", &did);
            for (j = 0; j < did.count; j++) {
                SymbolKind kind = p.syms[did.items[j]].kind;
                if (kind == SYM_FUNCTION || kind == SYM_PROTOTYPE)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(!bogus_proto,
                  "trailing lower-case annotation is not a function");

            intlist_init(&did);
            project_find_symbols(&p, "demo_untyped_main", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto,
                  "untyped K&R-style definition is indexed");

            intlist_init(&did);
            project_find_symbols(&p, "demo_kr_struct", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto,
                  "K&R definition with struct parameter is indexed");

            intlist_init(&did);
            project_find_symbols(&p, "demo_attr_untyped", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto,
                  "attribute-prefixed untyped definition is indexed");

            intlist_init(&did);
            project_find_symbols(&p, "__attribute", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                SymbolKind kind = p.syms[did.items[j]].kind;
                if (kind == SYM_FUNCTION || kind == SYM_PROTOTYPE)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(!bogus_proto,
                  "__attribute is not indexed as a function");

            intlist_init(&did);
            project_find_symbols(&p, "demo_param_def", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto,
                  "preprocessor inside parameter list keeps definition");

            intlist_init(&did);
            project_find_symbols(&p, "DemoCtor", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto, "constructor with initializer list is indexed");

            intlist_init(&did);
            project_find_symbols(&p, "demo_ctor_field", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(!bogus_proto,
                  "member initializer is not indexed as a function");

            intlist_init(&did);
            project_find_symbols(&p, "demo_cond_paren_after", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto,
                  "conditional parenthesis split does not hide later functions");

            intlist_init(&did);
            project_find_symbols(&p, "demo_ptr_return", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto,
                  "function returning a function pointer is indexed");

            intlist_init(&did);
            project_find_symbols(&p, "demo_ptr_return_cb", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto,
                  "function pointer return target is indexed");

            intlist_init(&did);
            project_find_symbols(&p, "demo_kr_callback", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto,
                  "K&R definition with function pointer parameter is indexed");

            intlist_init(&did);
            project_find_symbols(&p, "demo_kr_array", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto,
                  "K&R definition with array parameter is indexed");

            intlist_init(&did);
            project_find_symbols(&p, "demo_kr_ptr_late", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto,
                  "K&R definition with later function pointer parameter is indexed");

            intlist_init(&did);
            project_find_symbols(&p, "demo_kr_ptr_macro", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto,
                  "K&R definition with __P function pointer parameter is indexed");

            intlist_init(&did);
            project_find_symbols(&p, "demo_kr_multi", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto,
                  "K&R definition with multi-declarator parameter is indexed");

            {
                static const char *const kr_params[] = {
                    "demo_kr_left", "demo_kr_right"
                };
                size_t k;
                for (k = 0; k < SI_ARRAY_LEN(kr_params); k++) {
                    bool param = false;
                    intlist_init(&did);
                    project_find_symbols(&p, kr_params[k], &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_VARIABLE)
                            param = true;
                    }
                    intlist_free(&did);
                    check(!param,
                          "K&R parameter is not a file-scope variable");
                }
            }

            intlist_init(&did);
            project_find_symbols(&p, "demo_empty_proto", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(!bogus_proto,
                  "empty prototype before a K&R definition stays a prototype");

            intlist_init(&did);
            project_find_symbols(&p, "demo_kr_after_proto", &did);
            bogus_proto = false;
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    bogus_proto = true;
            }
            intlist_free(&did);
            check(bogus_proto,
                  "K&R definition after a prototype is indexed");

            intlist_init(&did);
            project_find_symbols(&p, "demo_of_target", &did);
            bogus_proto = did.count >= 2;
            intlist_free(&did);
            check(bogus_proto,
                  "OF-wrapped prototype is indexed");

            {
                int proto_count = 0;
                int def_idx = -1;
                intlist_init(&did);
                project_find_symbols(&p, "demo_proto_before_struct", &did);
                for (j = 0; j < did.count; j++) {
                    if (p.syms[did.items[j]].kind == SYM_PROTOTYPE)
                        proto_count++;
                    else if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                        def_idx = did.items[j];
                }
                intlist_free(&did);
                check(proto_count == 1,
                      "prototype before a struct body stays a prototype");
                check(def_idx >= 0, "later definition is indexed");
                if (def_idx >= 0) {
                    check(project_context(&p, def_idx, &ctx),
                          "prototype guard definition context");
                    check(ctx.callees.count == 1,
                          "prototype guard definition keeps its call edge");
                    symbol_context_free(&ctx);
                }
            }
            {
                int real_idx = -1;
                int next_idx = -1;
                int entry_idx = -1;
                int pseudo_count = 0;
                intlist_init(&did);
                project_find_symbols(&p, "demo_prefixed_real", &did);
                for (j = 0; j < did.count; j++) {
                    if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                        real_idx = did.items[j];
                }
                intlist_free(&did);
                intlist_init(&did);
                project_find_symbols(&p, "DEMO_PREFIX_TYPE", &did);
                for (j = 0; j < did.count; j++) {
                    if (p.syms[did.items[j]].kind == SYM_FUNCTION ||
                        p.syms[did.items[j]].kind == SYM_PROTOTYPE)
                        pseudo_count++;
                }
                intlist_free(&did);
                check(real_idx >= 0,
                      "return-type macro prefix keeps the real function");
                check(pseudo_count == 0,
                      "return-type macro is not indexed as a function");
                intlist_init(&did);
                project_find_symbols(&p, "demo_prefixed_next", &did);
                for (j = 0; j < did.count; j++) {
                    if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                        next_idx = did.items[j];
                }
                intlist_free(&did);
                intlist_init(&did);
                project_find_symbols(&p, "DEMO_IMPLEMENT_FN", &did);
                for (j = 0; j < did.count; j++) {
                    if (p.syms[did.items[j]].kind == SYM_FUNCTION ||
                        p.syms[did.items[j]].kind == SYM_PROTOTYPE)
                        pseudo_count++;
                }
                intlist_free(&did);
                check(next_idx >= 0,
                      "macro-prefixed declaration keeps the real function");
                check(pseudo_count == 0,
                      "IMPLEMENT-style macro is not indexed as a function");
                {
                    int qualified_idx = -1;
                    int qualified_callees = -1;
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_qualified_suffix", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                            qualified_idx = did.items[j];
                    }
                    intlist_free(&did);
                    if (qualified_idx >= 0) {
                        check(project_context(&p, qualified_idx, &ctx),
                              "suffix-qualified member context");
                        qualified_callees = ctx.callees.count;
                        symbol_context_free(&ctx);
                    }
                    check(qualified_idx >= 0,
                          "suffix-qualified member is indexed");
                    check(qualified_callees == 1,
                          "suffix-qualified member keeps its call");
                }
                {
                    int grouped_idx = -1;
                    int wrapped_idx = -1;
                    int conditional_idx = -1;
                    int use_idx = -1;
                    int use_callees = -1;
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_group_prefix", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                            grouped_idx = did.items[j];
                    }
                    intlist_free(&did);
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_wrapped_proto", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_PROTOTYPE)
                            wrapped_idx = did.items[j];
                    }
                    intlist_free(&did);
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_conditional_proto", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_PROTOTYPE)
                            conditional_idx = did.items[j];
                    }
                    intlist_free(&did);
                    check(grouped_idx >= 0,
                          "lower-case return-type macro keeps the function");
                    check(wrapped_idx >= 0,
                          "double-parenthesized parameter macro is a prototype");
                    check(conditional_idx >= 0,
                          "conditional attribute prototype is indexed");
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_use_grouped", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                            use_idx = did.items[j];
                    }
                    intlist_free(&did);
                    if (use_idx >= 0) {
                        check(project_context(&p, use_idx, &ctx),
                              "grouped declaration user context");
                        use_callees = ctx.callees.count;
                        symbol_context_free(&ctx);
                    }
                    check(use_idx >= 0, "grouped declaration user is indexed");
                    check(use_callees == 3,
                          "grouped declaration user keeps all three calls");
                }
                {
                    int mixed_idx = -1;
                    int mixed_proto = -1;
                    int mixed_pseudo = 0;
                    int mixed_callees = -1;
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_mixed_macro_proto", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                            mixed_idx = did.items[j];
                        if (p.syms[did.items[j]].kind == SYM_PROTOTYPE)
                            mixed_proto = did.items[j];
                    }
                    intlist_free(&did);
                    intlist_init(&did);
                    project_find_symbols(&p, "DemoElfW", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_FUNCTION ||
                            p.syms[did.items[j]].kind == SYM_PROTOTYPE)
                            mixed_pseudo++;
                    }
                    intlist_free(&did);
                    if (mixed_idx >= 0 && project_context(&p, mixed_idx, &ctx)) {
                        mixed_callees = (int)ctx.callees.count;
                        symbol_context_free(&ctx);
                    }
                    check(mixed_idx >= 0,
                          "mixed-case return-type macro keeps the definition");
                    check(mixed_proto >= 0,
                          "mixed-case return-type macro keeps the prototype");
                    check(mixed_pseudo == 0,
                          "mixed-case type macro is not a function");
                    check(mixed_callees == 1,
                          "mixed-case return-type function keeps its call");
                }
                {
                    int paren_idx = -1;
                    int paren_callees = -1;
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_parenthesized_name", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                            paren_idx = did.items[j];
                    }
                    intlist_free(&did);
                    if (paren_idx >= 0 && project_context(&p, paren_idx, &ctx)) {
                        paren_callees = (int)ctx.callees.count;
                        symbol_context_free(&ctx);
                    }
                    check(paren_idx >= 0,
                          "parenthesized declarator name is indexed");
                    check(paren_callees == 1,
                          "parenthesized declarator keeps its call");
                }
                {
                    int lower_idx = -1;
                    int upper_idx = -1;
                    int annotation_pseudo = 0;
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_trailing_annotation", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_PROTOTYPE)
                            lower_idx = did.items[j];
                    }
                    intlist_free(&did);
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_trailing_upper_annotation", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_PROTOTYPE)
                            upper_idx = did.items[j];
                    }
                    intlist_free(&did);
                    intlist_init(&did);
                    project_find_symbols(&p, "__THROW", &did);
                    annotation_pseudo += (int)did.count;
                    intlist_free(&did);
                    intlist_init(&did);
                    project_find_symbols(&p, "G_GNUC_MALLOC", &did);
                    annotation_pseudo += (int)did.count;
                    intlist_free(&did);
                    check(lower_idx >= 0,
                          "trailing annotation keeps the prototype");
                    check(upper_idx >= 0,
                          "trailing upper-case annotation keeps the prototype");
                    check(annotation_pseudo == 0,
                          "trailing annotation is not indexed as a symbol");
                }
                {
                    int lower_idx = -1;
                    int combined_idx = -1;
                    int kr_idx = -1;
                    int kr_upper_idx = -1;
                    int annotation_pseudo = 0;
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_lower_annotation", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_PROTOTYPE)
                            lower_idx = did.items[j];
                    }
                    intlist_free(&did);
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_combined_annotation", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_PROTOTYPE)
                            combined_idx = did.items[j];
                    }
                    intlist_free(&did);
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_kr_annotated", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                            kr_idx = did.items[j];
                    }
                    intlist_free(&did);
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_kr_uppercase_type", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                            kr_upper_idx = did.items[j];
                    }
                    intlist_free(&did);
                    {
                        static const char *const pseudo[] = {
                            "internal_function", "attribute_hidden",
                            "FAST_FUNC", "VALUE_TYPE"
                        };
                        size_t pi;
                        for (pi = 0; pi < SI_ARRAY_LEN(pseudo); pi++) {
                            intlist_init(&did);
                            project_find_symbols(&p, pseudo[pi], &did);
                            annotation_pseudo += (int)did.count;
                            intlist_free(&did);
                        }
                    }
                    check(lower_idx >= 0,
                          "lower-case trailing annotation keeps the prototype");
                    check(combined_idx >= 0,
                          "combined trailing annotations keep the prototype");
                    check(kr_idx >= 0,
                          "typed K&R parameter declaration keeps the definition");
                    check(kr_upper_idx >= 0,
                          "uppercase K&R type macro keeps the definition");
                    check(annotation_pseudo == 0,
                          "annotation and K&R type macros are not symbols");
                }
                {
                    static const char *const annotated[] = {
                        "demo_acquires_annotated",
                        "demo_releases_annotated"
                    };
                    size_t ai;
                    for (ai = 0; ai < SI_ARRAY_LEN(annotated); ai++) {
                        int fn_idx = -1;
                        size_t callees = 0;
                        intlist_init(&did);
                        project_find_symbols(&p, annotated[ai], &did);
                        for (j = 0; j < did.count; j++) {
                            if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                                fn_idx = did.items[j];
                        }
                        intlist_free(&did);
                        if (fn_idx >= 0 &&
                            project_context(&p, fn_idx, &ctx)) {
                            callees = ctx.callees.count;
                            symbol_context_free(&ctx);
                        }
                        check(fn_idx >= 0,
                              "annotation before return type keeps the function");
                        check(callees == 1,
                              "annotated definition keeps its call");
                    }
                }
                {
                    int split_idx = -1;
                    int split_context = 0;
                    int split_refs = 0;
                    int split_calls = 0;
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_cond_split_callee", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                            split_idx = did.items[j];
                    }
                    intlist_free(&did);
                    if (split_idx >= 0 &&
                        project_context(&p, split_idx, &ctx)) {
                        size_t k;
                        split_context = 1;
                        for (k = 0; k < ctx.callers.count; k++) {
                            const char *preview = ctx.callers.items[k].preview;
                            if (!preview)
                                continue;
                            if (strstr(preview, "demo_cond_split_caller")) {
                                if (strstr(preview, "[ref]"))
                                    split_refs++;
                                else
                                    split_calls++;
                            }
                        }
                        symbol_context_free(&ctx);
                    }
                    check(split_context,
                          "split conditional callee has context");
                    check(split_calls == 1,
                          "split conditional call is a real call");
                    check(split_refs == 0,
                          "split conditional call is not a reference");
                }
                {
                    int after_bad = -1;
                    int after_bad_callees = -1;
                    intlist_init(&did);
                    project_find_symbols(&p, "demo_after_broken_string", &did);
                    for (j = 0; j < did.count; j++) {
                        if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                            after_bad = did.items[j];
                    }
                    intlist_free(&did);
                    if (after_bad >= 0) {
                        check(project_context(&p, after_bad, &ctx),
                              "function after broken string context");
                        after_bad_callees = ctx.callees.count;
                        symbol_context_free(&ctx);
                    }
                    check(after_bad >= 0,
                          "function after broken string is indexed");
                    check(after_bad_callees == 1,
                          "function after broken string keeps its call");
                }
                {
                    IntList ids;
                    size_t j;
                    int after_idx = -1;
                    int scope_idx = -1;
                    int scope_callees = -1;
                    int scope_callee_id = -1;
                    bool bad_proto = false;
                    SymbolContext sctx;
                    intlist_init(&ids);
                    project_find_symbols(&p, "demo_after_conditional_block",
                                         &ids);
                    for (j = 0; j < ids.count; j++) {
                        if (p.syms[ids.items[j]].kind == SYM_FUNCTION) {
                            after_idx = (int)ids.items[j];
                            check(p.syms[after_idx].signature != NULL &&
                                  strstr(p.syms[after_idx].signature,
                                         "#endif") == NULL,
                                  "conditional #endif is not in signature");
                        }
                    }
                    intlist_free(&ids);
                    check(after_idx >= 0,
                          "function after conditional block is indexed");
                    intlist_init(&ids);
                    project_find_symbols(&p, "demo_conditional_close_scope",
                                         &ids);
                    for (j = 0; j < ids.count; j++) {
                        if (p.syms[ids.items[j]].kind == SYM_FUNCTION)
                            scope_idx = (int)ids.items[j];
                    }
                    intlist_free(&ids);
                    check(scope_idx >= 0,
                          "conditional outer close keeps the function");
                    if (scope_idx >= 0) {
                        check(project_context(&p, scope_idx, &sctx),
                              "conditional close scope context");
                        scope_callees = (int)sctx.callees.count;
                        if (scope_callees == 1)
                            scope_callee_id = sctx.callees.items[0];
                        symbol_context_free(&sctx);
                    }
                    check(scope_callees == 1,
                          "conditional close keeps the following call");
                    if (scope_callees == 1) {
                        check(scope_callee_id >= 0 &&
                              strcmp(p.syms[scope_callee_id].name,
                                     "demo_of_target") == 0,
                              "conditional close keeps the right target");
                    }
                    for (j = 0; j < p.sym_count; j++) {
                        if (p.syms[j].kind == SYM_PROTOTYPE &&
                            strcmp(p.syms[j].name, "demo_of_target") == 0 &&
                            p.syms[j].signature != NULL &&
                            strncmp(p.syms[j].signature, "if", 2) == 0)
                            bad_proto = true;
                    }
                    check(!bad_proto,
                          "statement-level call is not a prototype");
                }
                {
                    IntList ids;
                    size_t k;
                    int chain_idx = -1;
                    int shared_idx = -1;
                    int sentinel_idx = -1;
                    int chain_calls = -1;
                    int shared_calls = -1;
                    SymbolContext cctx;
                    SymbolContext shctx;

                    intlist_init(&ids);
                    project_find_symbols(&p, "demo_cond_chain_branch", &ids);
                    for (k = 0; k < ids.count; k++) {
                        if (p.syms[ids.items[k]].kind == SYM_FUNCTION)
                            chain_idx = (int)ids.items[k];
                    }
                    intlist_free(&ids);
                    intlist_init(&ids);
                    project_find_symbols(&p, "demo_cond_shared_open", &ids);
                    for (k = 0; k < ids.count; k++) {
                        if (p.syms[ids.items[k]].kind == SYM_FUNCTION)
                            shared_idx = (int)ids.items[k];
                    }
                    intlist_free(&ids);
                    intlist_init(&ids);
                    project_find_symbols(&p, "demo_conditional_tail_sentinel",
                                         &ids);
                    for (k = 0; k < ids.count; k++) {
                        if (p.syms[ids.items[k]].kind == SYM_FUNCTION)
                            sentinel_idx = (int)ids.items[k];
                    }
                    intlist_free(&ids);
                    check(chain_idx >= 0 && shared_idx >= 0 && sentinel_idx >= 0,
                          "conditional brace branches keep following functions");
                    if (chain_idx >= 0 && project_context(&p, chain_idx, &cctx)) {
                        chain_calls = (int)cctx.callees.count;
                        symbol_context_free(&cctx);
                    }
                    if (shared_idx >= 0 &&
                        project_context(&p, shared_idx, &shctx)) {
                        shared_calls = (int)shctx.callees.count;
                        symbol_context_free(&shctx);
                    }
                    check(chain_calls == 1,
                          "conditional else-if branch keeps its call");
                    check(shared_calls == 1,
                          "conditional shared open keeps its call");
                }
                intlist_init(&did);
                project_find_symbols(&p, "demo_prefixed_entry", &did);
                for (j = 0; j < did.count; j++) {
                    if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                        entry_idx = did.items[j];
                }
                intlist_free(&did);
                if (entry_idx >= 0) {
                    check(project_context(&p, entry_idx, &ctx),
                          "prefixed declaration entry context");
                    check(ctx.callees.count == 2,
                          "prefixed declaration entry keeps both calls");
                    symbol_context_free(&ctx);
                } else {
                    check(false, "prefixed declaration entry is indexed");
                    check(false, "prefixed declaration entry keeps both calls");
                }
            }
        }
        {
            int alpha_ctor = -1;
            IntList cids;
            size_t j;
            intlist_init(&cids);
            project_find_symbols(&p, "AlphaThing", &cids);
            for (j = 0; j < cids.count; j++) {
                Symbol *ps = &p.syms[cids.items[j]];
                if (ps->kind == SYM_FUNCTION &&
                    strstr(ps->signature, "AlphaThing::AlphaThing") != NULL)
                    alpha_ctor = (int)cids.items[j];
            }
            intlist_free(&cids);
            check(alpha_ctor >= 0,
                  "qualified constructor definition is indexed");
        }
        {
            int demo_clear = -1;
            IntList did;
            size_t j;
            intlist_init(&did);
            project_find_symbols(&p, "clear", &did);
            for (j = 0; j < did.count; j++) {
                Symbol *ps = &p.syms[did.items[j]];
                if (ps->kind == SYM_FUNCTION &&
                    strstr(ps->signature, "DemoBox<T>::clear") != NULL)
                    demo_clear = (int)did.items[j];
            }
            intlist_free(&did);
            check(demo_clear >= 0,
                  "template-qualified definition is indexed");
        }
        {
            int demo_defaulted = -1;
            IntList did;
            size_t j;
            intlist_init(&did);
            project_find_symbols(&p, "demo_defaulted", &did);
            for (j = 0; j < did.count; j++) {
                if (p.syms[did.items[j]].kind == SYM_FUNCTION)
                    demo_defaulted = (int)did.items[j];
            }
            intlist_free(&did);
            check(demo_defaulted >= 0,
                  "template default argument definition is indexed");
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
            int thing_idx = -1;
            int auto_idx = -1;
            IntList mids;
            SymbolContext mctx;
            size_t j;
            bool saw_global = false;
            bool saw_member = false;
            intlist_init(&mids);
            project_find_symbols(&p, "thing_demo", &mids);
            for (j = 0; j < mids.count; j++) {
                if (p.syms[mids.items[j]].kind == SYM_FUNCTION)
                    thing_idx = (int)mids.items[j];
            }
            intlist_free(&mids);
            intlist_init(&mids);
            project_find_symbols(&p, "auto_demo", &mids);
            for (j = 0; j < mids.count; j++) {
                if (p.syms[mids.items[j]].kind == SYM_FUNCTION)
                    auto_idx = (int)mids.items[j];
            }
            intlist_free(&mids);
            check(thing_idx >= 0 && auto_idx >= 0,
                  "member-call probe functions found");
            if (thing_idx >= 0) {
                check(project_context(&p, thing_idx, &mctx),
                      "member-call probe context");
                check(mctx.callees.count == 0,
                      "obj.method() is not a free-function call");
                symbol_context_free(&mctx);
            }
            if (auto_idx >= 0) {
                check(project_context(&p, auto_idx, &mctx),
                      "auto member-call probe context");
                for (j = 0; j < mctx.callees.count; j++) {
                    const char *nm =
                        p.syms[mctx.callees.items[j]].name;
                    if (strcmp(nm, "make_global_thing") == 0)
                        saw_global = true;
                    if (strcmp(nm, "make_thing") == 0 ||
                        strcmp(nm, "make_ptr") == 0)
                        saw_member = true;
                }
                check(mctx.callees.count == 1 && saw_global,
                      "direct call next to member calls is kept");
                check(!saw_member,
                      "obj.method() does not resolve by bare name");
                symbol_context_free(&mctx);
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
            if (ba_idx >= 0) {
                check(project_context(&p, ba_idx, &ctx),
                      "branch alt context");
                check(ctx.callees.count >= 1,
                      "shared body call attributed to first branch function");
                symbol_context_free(&ctx);
            }
            if (bm_idx >= 0) {
                check(project_context(&p, bm_idx, &ctx),
                      "branch main context");
                check(ctx.callees.count == 0,
                      "shared body is not duplicated for the #else alias");
                symbol_context_free(&ctx);
            }
        }
        {
            int first_idx = -1;
            int second_idx = -1;
            IntList sids;
            size_t j;
            intlist_init(&sids);
            project_find_symbols(&p, "demo_shared_first", &sids);
            for (j = 0; j < sids.count; j++) {
                if (p.syms[sids.items[j]].kind == SYM_FUNCTION)
                    first_idx = sids.items[j];
            }
            intlist_free(&sids);
            intlist_init(&sids);
            project_find_symbols(&p, "demo_shared_second", &sids);
            for (j = 0; j < sids.count; j++) {
                if (p.syms[sids.items[j]].kind == SYM_FUNCTION)
                    second_idx = sids.items[j];
            }
            intlist_free(&sids);
            check(first_idx >= 0 && second_idx >= 0,
                  "shared body after #endif indexes both branch headers");
            if (first_idx >= 0) {
                check(project_context(&p, first_idx, &ctx),
                      "shared body first branch context");
                check(ctx.callees.count >= 1,
                      "shared body after #endif belongs to the first branch");
                symbol_context_free(&ctx);
            }
            if (second_idx >= 0) {
                check(project_context(&p, second_idx, &ctx),
                      "shared body #else alias context");
                check(ctx.callees.count == 0,
                      "shared body after #endif is not duplicated");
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
        char *cerr = NULL;
        check(!project_build_relations(&p, cancel_relation_progress, NULL,
                                       &cerr),
              "relation build cancellation is reported");
        check(!project_relations_ready(&p),
              "cancelled relation tables are not ready");
        check(project_call_edge_count(&p) == 0,
              "cancelled relation edges are discarded");
        free(cerr);
    }
    {
        char *rerr = NULL;
        check(project_build_relations(&p, NULL, NULL, &rerr),
              "relation tables rebuild after cancellation");
        check(project_relations_ready(&p),
              "rebuilt relation tables marked ready");
        check(project_call_edge_count(&p) > 0,
              "rebuilt relation edges present");
        free(rerr);
    }
    {
        IntList use_ids;
        int use_idx = -1;
        int def_idx = -1;
        size_t j;
        intlist_init(&use_ids);
        project_find_symbols(&p, "demo_kr_multi_use", &use_ids);
        for (j = 0; j < use_ids.count; j++) {
            if (p.syms[use_ids.items[j]].kind == SYM_FUNCTION)
                use_idx = (int)use_ids.items[j];
        }
        intlist_clear(&use_ids);
        project_find_symbols(&p, "demo_kr_multi", &use_ids);
        for (j = 0; j < use_ids.count; j++) {
            if (p.syms[use_ids.items[j]].kind == SYM_FUNCTION)
                def_idx = (int)use_ids.items[j];
        }
        intlist_free(&use_ids);
        check(use_idx >= 0 && def_idx >= 0,
              "multi-declarator K&R definition has caller and callee");
        if (use_idx >= 0) {
            SymbolContext kctx;
            bool saw_callee = false;
            check(project_context(&p, use_idx, &kctx),
                  "multi-declarator K&R caller context");
            for (j = 0; j < kctx.callees.count; j++) {
                if (kctx.callees.items[j] == def_idx)
                    saw_callee = true;
            }
            check(saw_callee,
                  "multi-declarator K&R definition resolves the call");
            symbol_context_free(&kctx);
        }
    }
    {
        char *rerr = NULL;
        char *cache = path_join(root, ".si-index");
        Project cached;
        bool from_cache = false;
        size_t saved_files = p.file_count;
        size_t saved_syms = p.sym_count;
        size_t saved_edges = project_call_edge_count(&p);
        size_t saved_varuses = project_var_use_count(&p);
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
        check(project_call_edge_count(&cached) == saved_edges,
              "cached call edge count matches");
        check(project_var_use_count(&cached) == saved_varuses,
              "cached variable use count matches");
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
        {
            IntList iids;
            int di_idx = -1;
            size_t j;
            intlist_init(&iids);
            project_find_symbols(&cached, "demo_dispatch_target", &iids);
            for (j = 0; j < iids.count; j++) {
                if (cached.syms[iids.items[j]].kind == SYM_FUNCTION)
                    di_idx = (int)iids.items[j];
            }
            intlist_free(&iids);
            check(di_idx >= 0, "cached indirect dispatch target found");
            if (di_idx >= 0) {
                SymbolContext ictx;
                bool cached_indirect = false;
                bool cached_dispatcher = false;
                check(project_context(&cached, di_idx, &ictx),
                      "cached indirect dispatch context");
                for (j = 0; j < ictx.callers.count; j++) {
                    const char *pv = ictx.callers.items[j].preview;
                    if (!pv)
                        continue;
                    if (strstr(pv, "[indirect]") != NULL)
                        cached_indirect = true;
                    if (strstr(pv, "demo_dispatch_call") != NULL)
                        cached_dispatcher = true;
                }
                check(cached_indirect,
                      "cache preserves [indirect] marker");
                check(cached_dispatcher,
                      "cache preserves indirect dispatcher");
                symbol_context_free(&ictx);
            }
        }
        project_free(&cached);
        {
            FILE *cf = fopen(cache, "r+b");
            unsigned char badver[4] = { 0xff, 0xff, 0xff, 0xff };
            bool rebuilt_from_cache = true;
            Project rebuilt;
            check(cf != NULL, "cache file reopen for version test");
            if (cf) {
                fseek(cf, 8L, SEEK_SET);
                fwrite(badver, 1, sizeof(badver), cf);
                fclose(cf);
            }
            check(project_load_cached(&rebuilt, root, cache_progress, NULL,
                                      &rerr, &rebuilt_from_cache),
                  "stale cache version falls back to a full load");
            check(!rebuilt_from_cache, "stale cache version rejected");
            check(rebuilt.file_count == saved_files,
                  "stale cache rebuild file count matches");
            check(rebuilt.sym_count == saved_syms,
                  "stale cache rebuild symbol count matches");
            check(!rebuilt.relations_ready,
                  "stale cache rebuild has no stale relations");
            project_free(&rebuilt);
        }
        {
            FILE *cf = fopen(cache, "r+b");
            bool rebuilt_from_cache = true;
            Project rebuilt;
            check(cf != NULL, "cache file reopen for magic test");
            if (cf) {
                fwrite("BADCACH", 1, 7, cf);
                fclose(cf);
            }
            check(project_load_cached(&rebuilt, root, cache_progress, NULL,
                                      &rerr, &rebuilt_from_cache),
                  "bad cache magic falls back to a full load");
            check(!rebuilt_from_cache, "bad cache magic rejected");
            check(rebuilt.file_count == saved_files,
                  "bad magic rebuild file count matches");
            project_free(&rebuilt);
        }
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

#ifndef _WIN32
static void test_relation_same_name_prefers_near_dir(void)
{
    char tmpl[] = "/tmp/si-rel-near-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char *near_dir = NULL;
    char *far_dir = NULL;
    char *near_file = NULL;
    char *far_file = NULL;
    char *user_file = NULL;
    Project p;
    char *err = NULL;
    bool loaded = false;
    size_t i;

    check(dir != NULL, "near-dir relation: temp project");
    if (!dir)
        return;
    near_dir = path_join(dir, "near");
    far_dir = path_join(dir, "far");
    near_file = path_join(near_dir, "dup.c");
    far_file = path_join(far_dir, "dup.c");
    user_file = path_join(near_dir, "user.c");
    check(mkdir(near_dir, 0755) == 0, "near-dir relation: near dir");
    check(mkdir(far_dir, 0755) == 0, "near-dir relation: far dir");
    check(file_write_atomic(near_file,
                            "int dup(void)\n{\n    return 1;\n}\n",
                            strlen("int dup(void)\n{\n    return 1;\n}\n"),
                            &err),
          "near-dir relation: near definition");
    free(err);
    err = NULL;
    check(file_write_atomic(far_file,
                            "int dup(void)\n{\n    return 2;\n}\n",
                            strlen("int dup(void)\n{\n    return 2;\n}\n"),
                            &err),
          "near-dir relation: far definition");
    free(err);
    err = NULL;
    check(file_write_atomic(user_file,
                            "int dup(void);\n"
                            "int use_dup(void)\n"
                            "{\n"
                            "    return dup();\n"
                            "}\n",
                            strlen("int dup(void);\n"
                                   "int use_dup(void)\n"
                                   "{\n"
                                   "    return dup();\n"
                                   "}\n"), &err),
          "near-dir relation: caller");
    free(err);
    err = NULL;
    loaded = project_load(&p, dir, NULL, NULL, &err);
    check(loaded, "near-dir relation: project loads");
    if (loaded) {
        bool built = project_build_relations(&p, NULL, NULL, &err);
        check(built, "near-dir relation: relations build");
        if (built) {
            int near_idx = -1;
            int far_idx = -1;
            for (i = 0; i < p.sym_count; i++) {
                Symbol *s = &p.syms[i];
                if (s->kind != SYM_FUNCTION || strcmp(s->name, "dup") != 0)
                    continue;
                if (strcmp(p.files[s->file_index].rel, "near/dup.c") == 0)
                    near_idx = (int)i;
                else if (strcmp(p.files[s->file_index].rel, "far/dup.c") == 0)
                    far_idx = (int)i;
            }
            check(near_idx >= 0 && far_idx >= 0,
                  "near-dir relation: both definitions found");
            if (near_idx >= 0 && far_idx >= 0) {
                SymbolContext near_ctx;
                SymbolContext far_ctx;
                symbol_context_init(&near_ctx);
                symbol_context_init(&far_ctx);
                check(project_context(&p, near_idx, &near_ctx),
                      "near-dir relation: near context");
                check(project_context(&p, far_idx, &far_ctx),
                      "near-dir relation: far context");
                check(near_ctx.callers.count == 1,
                      "near-dir relation: call goes to nearby definition");
                check(far_ctx.callers.count == 0,
                      "near-dir relation: far definition has no caller");
                if (near_ctx.callers.count == 1)
                    check(near_ctx.callers.items[0].preview != NULL &&
                          strstr(near_ctx.callers.items[0].preview,
                                 "use_dup") != NULL,
                          "near-dir relation: caller preview");
                symbol_context_free(&near_ctx);
                symbol_context_free(&far_ctx);
            }
        }
        project_free(&p);
    }
    free(err);
    remove(near_file);
    remove(far_file);
    remove(user_file);
    rmdir(near_dir);
    rmdir(far_dir);
    rmdir(dir);
    free(near_dir);
    free(far_dir);
    free(near_file);
    free(far_file);
    free(user_file);
}
#endif

#ifndef _WIN32
static void test_conditional_scope_close(void)
{
    char tmpl[] = "/tmp/si-cond-scope-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char *file = NULL;
    static const char text[] =
        "static int cond_scope_target(int i)\n"
        "{\n"
        "    return i + 1;\n"
        "}\n"
        "\n"
        "static int cond_scope_probe(int i)\n"
        "{\n"
        "    if (i >= 0)\n"
        "    {\n"
        "        for (i = 0; i < 2; i++)\n"
        "        {\n"
        "            if (i)\n"
        "                break;\n"
        "            else\n"
        "#ifdef COND_SCOPE_ALT\n"
        "                return cond_scope_target(i);\n"
        "        }\n"
        "#else\n"
        "                return -1;\n"
        "#endif\n"
        "        }\n"
        "    }\n"
        "}\n"
        "\n"
        "static int cond_scope_guard(int i)\n"
        "{\n"
        "    if (i)\n"
        "    {\n"
        "#ifdef COND_GUARD_DEAD\n"
        "        return 0;\n"
        "    }\n"
        "}\n"
        "#else\n"
        "        return 1;\n"
        "#endif\n"
        "    return cond_scope_target(3);\n"
        "    }\n"
        "}\n"
        "\n"
        "int cond_scope_after(void)\n"
        "{\n"
        "    return cond_scope_target(2);\n"
        "}\n";
    Project p;
    char *err = NULL;
    bool loaded = false;

    check(dir != NULL, "cond scope: temp project");
    if (!dir)
        return;
    file = path_join(dir, "scope.c");
    check(file_write_atomic(file, text, strlen(text), &err),
          "cond scope: write source");
    free(err);
    err = NULL;
    loaded = project_load(&p, dir, NULL, NULL, &err);
    check(loaded, "cond scope: project loads");
    if (loaded) {
        IntList ids;
        size_t j;
        int probe_idx = -1;
        int guard_idx = -1;
        int after_idx = -1;
        bool built;

        intlist_init(&ids);
        project_find_symbols(&p, "cond_scope_probe", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_FUNCTION)
                probe_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "cond_scope_guard", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_FUNCTION)
                guard_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "cond_scope_after", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_FUNCTION)
                after_idx = (int)ids.items[j];
        }
        intlist_free(&ids);

        check(probe_idx >= 0,
              "cond scope: definition before the closing branch is indexed");
        check(after_idx >= 0,
              "cond scope: definition after the closing branch is indexed");
        check(guard_idx >= 0,
              "cond scope: branch closing to file scope keeps the function");
        built = project_build_relations(&p, NULL, NULL, &err);
        check(built, "cond scope: relations build");
        if (built && guard_idx >= 0) {
            SymbolContext gctx;
            bool saw_guard_callee = false;

            symbol_context_init(&gctx);
            check(project_context(&p, guard_idx, &gctx),
                  "cond scope: guard context");
            for (j = 0; j < gctx.callees.count; j++) {
                int callee = gctx.callees.items[j];
                if (callee >= 0 && (size_t)callee < p.sym_count &&
                    strcmp(p.syms[callee].name, "cond_scope_target") == 0)
                    saw_guard_callee = true;
            }
            check(saw_guard_callee,
                  "cond scope: call after the dead file-scope branch stays "
                  "inside its function");
            symbol_context_free(&gctx);
        }
        if (built && after_idx >= 0) {
            SymbolContext ctx;
            bool saw_callee = false;

            symbol_context_init(&ctx);
            check(project_context(&p, after_idx, &ctx),
                  "cond scope: after context");
            for (j = 0; j < ctx.callees.count; j++) {
                int callee = ctx.callees.items[j];
                if (callee >= 0 && (size_t)callee < p.sym_count &&
                    strcmp(p.syms[callee].name, "cond_scope_target") == 0)
                    saw_callee = true;
            }
            check(saw_callee, "cond scope: after still calls its target");
            symbol_context_free(&ctx);
        }
        project_free(&p);
        free(err);
        err = NULL;
    }
    free(err);
    remove(file);
    free(file);
    rmdir(dir);
}

/*
 * A C translation unit commonly guards 'extern "C" {' with
 * '#ifdef __cplusplus'.  The inactive branch must not leave the brace open,
 * or every following file-scope table is indexed at depth 1 and disappears.
 * A variable in another translation unit must not shadow a function value
 * either: '.fn = handler' still refers to this file's handler.  The typed
 * declaration in guard.h reproduces 'extern user_regset_get_fn fpregs_get;'
 * from the kernel; the actual definition lives in another .c file.
 */
static void test_initializer_guard_and_shadow(void)
{
    char tmpl[] = "/tmp/si-init-scope-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char *header = NULL;
    char *use_file = NULL;
    char *impl_file = NULL;
    char *shadow_use = NULL;
    char *shadow_other = NULL;
    static const char header_text[] =
        "typedef int guard_fn_t(int);\n"
        "extern guard_fn_t guard_typed_target;\n"
        "\n"
        "#ifdef __cplusplus\n"
        "extern \"C\" {\n"
        "#endif\n"
        "\n"
        "typedef enum {\n"
        "    GUARD_STATE_A,\n"
        "    GUARD_STATE_B\n"
        "} guard_state_t;\n"
        "\n"
        "struct guard_name_st {\n"
        "    int modified;\n"
        "#ifndef GUARD_NO_BUFFER\n"
        "    int *bytes;\n"
        "#else\n"
        "    char *bytes;\n"
        "#endif\n"
        "    unsigned long guard_hash;\n"
        "};\n"
        "\n"
        "#ifdef __cplusplus\n"
        "}\n"
        "#endif\n";
    static const char use_text[] =
        "#include \"guard.h\"\n"
        "\n"
        "#ifdef __cplusplus\n"
        "extern \"C\" {\n"
        "#endif\n"
        "\n"
        "typedef struct {\n"
        "    const char *name;\n"
        "    int (*fn)(int);\n"
        "} guard_entry_t;\n"
        "\n"
        "static int guard_target(int x)\n"
        "{\n"
        "    return x + 1;\n"
        "}\n"
        "\n"
        "static guard_entry_t guard_table[] = {\n"
        "    {\"target\", guard_target},\n"
        "};\n"
        "\n"
        "static guard_entry_t guard_typed_table[] = {\n"
        "    {\"typed\", guard_typed_target},\n"
        "};\n"
        "\n"
        "#ifdef __cplusplus\n"
        "}\n"
        "#endif\n"
        "\n"
        "int guard_after(void)\n"
        "{\n"
        "    return guard_target(1);\n"
        "}\n"
        "\n"
        "static unsigned long guard_hash(const void *p)\n"
        "{\n"
        "    return (unsigned long)(size_t)p;\n"
        "}\n"
        "\n"
        "static unsigned long guard_hash_value(void)\n"
        "{\n"
        "    unsigned long (*fn)(const void *) = guard_hash;\n"
        "    return fn(0);\n"
        "}\n"
        "\n"
        "static int guard_split_target(int x)\n"
        "{\n"
        "    return x + 4;\n"
        "}\n"
        "\n"
        "static const struct {\n"
        "    int (*fn)(int);\n"
        "} guard_split_init =\n"
        "#ifdef GUARD_DEBUG\n"
        "    { guard_target };\n"
        "#else\n"
        "    { guard_split_target };\n"
        "#endif\n"
        "\n"
        "DT_MACHINE_START(GUARD_BOARD, \"guard\")\n"
        "    .init_machine = guard_split_target,\n"
        "MACHINE_END\n"
        "#ifdef GUARD_BOARD_EXTRA\n"
        "static int guard_board_extra;\n"
        "#endif\n"
        "\n"
        ".macro GUARD_SAVE reg=0\n"
        "    mov \\reg, r0\n"
        ".endm\n"
        "#ifdef GUARD_ASM_EXTRA\n"
        "static int guard_asm_extra;\n"
        "#endif\n";
    static const char impl_text[] =
        "int guard_typed_target(int x)\n"
        "{\n"
        "    return x + 2;\n"
        "}\n";
    static const char shadow_use_text[] =
        "typedef struct {\n"
        "    const char *name;\n"
        "    int (*fn)(int);\n"
        "} shadow_entry_t;\n"
        "\n"
        "static int shadow_target(int x)\n"
        "{\n"
        "    return x + 3;\n"
        "}\n"
        "\n"
        "static shadow_entry_t shadow_table[] = {\n"
        "    {\"shadow\", shadow_target},\n"
        "};\n";
    static const char shadow_other_text[] =
        "static int shadow_target;\n";
    Project p;
    char *err = NULL;
    bool loaded = false;

    check(dir != NULL, "init guard: temp project");
    if (!dir)
        return;
    header = path_join(dir, "guard.h");
    use_file = path_join(dir, "guard_use.c");
    impl_file = path_join(dir, "guard_impl.c");
    shadow_use = path_join(dir, "shadow_use.c");
    shadow_other = path_join(dir, "shadow_other.c");
    check(file_write_atomic(header, header_text, strlen(header_text), &err),
          "init guard: write header");
    free(err);
    err = NULL;
    check(file_write_atomic(use_file, use_text, strlen(use_text), &err),
          "init guard: write guarded table");
    free(err);
    err = NULL;
    check(file_write_atomic(impl_file, impl_text, strlen(impl_text), &err),
          "init guard: write typed definition");
    free(err);
    err = NULL;
    check(file_write_atomic(shadow_use, shadow_use_text,
                            strlen(shadow_use_text), &err),
          "init guard: write shadow table");
    free(err);
    err = NULL;
    check(file_write_atomic(shadow_other, shadow_other_text,
                            strlen(shadow_other_text), &err),
          "init guard: write foreign shadow");
    free(err);
    err = NULL;

    loaded = project_load(&p, dir, NULL, NULL, &err);
    check(loaded, "init guard: project loads");
    if (loaded) {
        IntList ids;
        size_t j;
        int table_idx = -1;
        int typed_table_idx = -1;
        int after_idx = -1;
        int target_idx = -1;
        int typed_idx = -1;
        int shadow_idx = -1;
        int hash_idx = -1;
        int hash_var_idx = -1;
        int state_var_idx = -1;
        int split_idx = -1;
        int split_target_idx = -1;
        int init_machine_idx = -1;
        int asm_reg_idx = -1;
        int board_extra_idx = -1;
        int asm_extra_idx = -1;
        bool built;

        intlist_init(&ids);
        project_find_symbols(&p, "guard_table", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_VARIABLE)
                table_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "guard_typed_table", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_VARIABLE)
                typed_table_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "guard_after", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_FUNCTION)
                after_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "guard_target", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_FUNCTION)
                target_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "guard_typed_target", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_FUNCTION)
                typed_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "shadow_target", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_FUNCTION)
                shadow_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "guard_hash", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_FUNCTION)
                hash_idx = (int)ids.items[j];
            if (p.syms[ids.items[j]].kind == SYM_VARIABLE)
                hash_var_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "guard_state_t", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_VARIABLE)
                state_var_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "guard_split_init", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_VARIABLE)
                split_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "guard_split_target", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_FUNCTION)
                split_target_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "init_machine", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_VARIABLE)
                init_machine_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "reg", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_VARIABLE)
                asm_reg_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "guard_board_extra", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_VARIABLE)
                board_extra_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        intlist_init(&ids);
        project_find_symbols(&p, "guard_asm_extra", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_VARIABLE)
                asm_extra_idx = (int)ids.items[j];
        }
        intlist_free(&ids);
        check(table_idx >= 0,
              "init guard: table after #ifdef __cplusplus is indexed");
        check(typed_table_idx >= 0,
              "init guard: typed table after guarded extern C is indexed");
        check(after_idx >= 0,
              "init guard: function after guarded extern C is indexed");
        check(target_idx >= 0, "init guard: plain table target found");
        check(typed_idx >= 0, "init guard: typed table target found");
        check(shadow_idx >= 0, "init guard: foreign shadow target found");
        check(hash_idx >= 0,
              "init guard: function named like a member is found");
        check(hash_var_idx < 0,
              "init guard: struct member after #endif is not a variable");
        check(state_var_idx < 0,
              "init guard: typedef after guarded extern C is not a variable");
        check(split_idx >= 0,
              "init guard: variable with #if between = and initializer");
        check(split_target_idx >= 0,
              "init guard: target of the #else initializer branch found");
        check(init_machine_idx < 0,
              "init guard: macro descriptor field is not a variable");
        check(asm_reg_idx < 0,
              "init guard: assembler macro parameter is not a variable");
        check(board_extra_idx >= 0,
              "init guard: declaration after macro descriptor is indexed");
        check(asm_extra_idx >= 0,
              "init guard: declaration after assembler macro is indexed");

        built = project_build_relations(&p, NULL, NULL, &err);
        check(built, "init guard: relations build");
        if (built && target_idx >= 0) {
            SymbolContext ctx;
            bool saw_table = false;
            bool saw_after = false;
            bool saw_split = false;

            symbol_context_init(&ctx);
            check(project_context(&p, target_idx, &ctx),
                  "init guard: plain target context");
            for (j = 0; j < ctx.callers.count; j++) {
                const char *pv = ctx.callers.items[j].preview;
                if (pv && strstr(pv, "guard_table") != NULL)
                    saw_table = true;
                if (pv && strstr(pv, "guard_after") != NULL)
                    saw_after = true;
                if (pv && strstr(pv, "guard_split_init") != NULL)
                    saw_split = true;
            }
            check(saw_table,
                  "init guard: guarded table owns the function reference");
            check(saw_after,
                  "init guard: function after the guard is in file scope");
            check(saw_split,
                  "init guard: #if initializer branch owns the ref");
            symbol_context_free(&ctx);
        }
        if (built && split_target_idx >= 0) {
            SymbolContext ctx;
            bool saw_split = false;

            symbol_context_init(&ctx);
            check(project_context(&p, split_target_idx, &ctx),
                  "init guard: split target context");
            for (j = 0; j < ctx.callers.count; j++) {
                const char *pv = ctx.callers.items[j].preview;
                if (pv && strstr(pv, "guard_split_init") != NULL)
                    saw_split = true;
            }
            check(saw_split,
                  "init guard: #else initializer branch owns the ref");
            symbol_context_free(&ctx);
        }
        if (built && typed_idx >= 0) {
            SymbolContext ctx;
            bool saw_table = false;

            symbol_context_init(&ctx);
            check(project_context(&p, typed_idx, &ctx),
                  "init guard: typed target context");
            for (j = 0; j < ctx.callers.count; j++) {
                const char *pv = ctx.callers.items[j].preview;
                if (pv && strstr(pv, "guard_typed_table") != NULL)
                    saw_table = true;
            }
            check(saw_table,
                  "init guard: function-typedef extern does not shadow ref");
            symbol_context_free(&ctx);
        }
        if (built && shadow_idx >= 0) {
            SymbolContext ctx;
            bool saw_table = false;

            symbol_context_init(&ctx);
            check(project_context(&p, shadow_idx, &ctx),
                  "init guard: shadow target context");
            for (j = 0; j < ctx.callers.count; j++) {
                const char *pv = ctx.callers.items[j].preview;
                if (pv && strstr(pv, "shadow_table") != NULL)
                    saw_table = true;
            }
            check(saw_table,
                  "init guard: foreign variable does not hide the ref");
            symbol_context_free(&ctx);
        }
        if (built && hash_idx >= 0) {
            SymbolContext ctx;
            bool saw_value = false;

            symbol_context_init(&ctx);
            check(project_context(&p, hash_idx, &ctx),
                  "init guard: member-shadowed function context");
            for (j = 0; j < ctx.callers.count; j++) {
                const char *pv = ctx.callers.items[j].preview;
                if (pv && strstr(pv, "guard_hash_value") != NULL)
                    saw_value = true;
            }
            check(saw_value,
                  "init guard: struct member does not hide the function ref");
            symbol_context_free(&ctx);
        }
        project_free(&p);
        free(err);
        err = NULL;
    }
    free(err);
    remove(header);
    remove(use_file);
    remove(impl_file);
    remove(shadow_use);
    remove(shadow_other);
    rmdir(dir);
    free(header);
    free(use_file);
    free(impl_file);
    free(shadow_use);
    free(shadow_other);
}

static void test_relation_goto_label(void)
{
    char tmpl[] = "/tmp/si-goto-label-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char *file = NULL;
    static const char text[] =
        "static int goto_target(int x)\n"
        "{\n"
        "    return x + 1;\n"
        "}\n"
        "\n"
        "static int goto_caller(int y)\n"
        "{\n"
        "    if (goto_target(y))\n"
        "        return 1;\n"
        "    goto goto_target;\n"
        "    return 0;\n"
        "goto_target:\n"
        "    return 2;\n"
        "}\n"
        "\n"
        "static int label_only(int y)\n"
        "{\n"
        "label_only:\n"
        "    return y;\n"
        "}\n"
        "\n"
        "static void value_a(void) {}\n"
        "static void value_b(void) {}\n"
        "static int value_pick(int c)\n"
        "{\n"
        "    void (*fn)(void) = c ? value_a : value_b;\n"
        "    fn();\n"
        "    return 0;\n"
        "}\n"
        "\n"
        "static int field_name(int x)\n"
        "{\n"
        "    return x;\n"
        "}\n"
        "struct field_ops { int (*field_name)(int); };\n"
        "static struct field_ops field_table = { field_name: field_name };\n";
    Project p;
    char *err = NULL;
    bool loaded = false;

    check(dir != NULL, "goto label: temp project");
    if (!dir)
        return;
    file = path_join(dir, "goto.c");
    check(file_write_atomic(file, text, strlen(text), &err),
          "goto label: write source");
    free(err);
    err = NULL;
    loaded = project_load(&p, dir, NULL, NULL, &err);
    check(loaded, "goto label: project loads");
    if (loaded) {
        IntList ids;
        size_t j;
        int caller_idx = -1;
        bool built;

        intlist_init(&ids);
        project_find_symbols(&p, "goto_caller", &ids);
        for (j = 0; j < ids.count; j++) {
            if (p.syms[ids.items[j]].kind == SYM_FUNCTION)
                caller_idx = (int)ids.items[j];
        }
        intlist_free(&ids);

        check(caller_idx >= 0, "goto label: caller is indexed");
        built = project_build_relations(&p, NULL, NULL, &err);
        check(built, "goto label: relations build");
        /*
         * One call to goto_target, two ternary function values and one
         * initializer value.  A goto/label must not add a [ref] edge and a
         * GNU designator must not reference a function of the field name.
         */
        check(project_call_edge_count(&p) == 4,
              "goto label: edges exclude goto, labels and designators");
        if (built && caller_idx >= 0) {
            SymbolContext ctx;
            bool saw_callee = false;

            symbol_context_init(&ctx);
            check(project_context(&p, caller_idx, &ctx),
                  "goto label: caller context");
            for (j = 0; j < ctx.callees.count; j++) {
                int callee = ctx.callees.items[j];
                if (callee >= 0 && (size_t)callee < p.sym_count &&
                    strcmp(p.syms[callee].name, "goto_target") == 0)
                    saw_callee = true;
            }
            check(saw_callee,
                  "goto label: call survives a goto with the same name");
            symbol_context_free(&ctx);
        }
        project_free(&p);
        free(err);
        err = NULL;
    }
    free(err);
    remove(file);
    free(file);
    rmdir(dir);
}

static int find_function_symbol(Project *p, const char *name)
{
    IntList ids;
    size_t j;
    int found = -1;

    intlist_init(&ids);
    project_find_symbols(p, name, &ids);
    for (j = 0; j < ids.count; j++) {
        if (p->syms[ids.items[j]].kind == SYM_FUNCTION) {
            found = (int)ids.items[j];
            break;
        }
    }
    intlist_free(&ids);
    return found;
}

static bool symbol_called_from_line(Project *p, int sym, int line)
{
    SymbolContext ctx;
    bool found = false;
    size_t j;

    symbol_context_init(&ctx);
    if (sym >= 0 && project_context(p, sym, &ctx)) {
        for (j = 0; j < ctx.callers.count; j++) {
            if (ctx.callers.items[j].line == line) {
                found = true;
                break;
            }
        }
    }
    symbol_context_free(&ctx);
    return found;
}

static bool symbol_referenced_by(Project *p, int sym, int line,
                                 const char *caller)
{
    SymbolContext ctx;
    bool found = false;
    size_t j;

    symbol_context_init(&ctx);
    if (sym >= 0 && project_context(p, sym, &ctx)) {
        for (j = 0; j < ctx.callers.count; j++) {
            Location *loc = &ctx.callers.items[j];
            if (loc->line == line && loc->preview &&
                strstr(loc->preview, caller) != NULL) {
                found = true;
                break;
            }
        }
    }
    symbol_context_free(&ctx);
    return found;
}

static int find_variable_symbol(Project *p, const char *name)
{
    IntList ids;
    size_t j;
    int found = -1;

    intlist_init(&ids);
    project_find_symbols(p, name, &ids);
    for (j = 0; j < ids.count; j++) {
        if (p->syms[ids.items[j]].kind == SYM_VARIABLE) {
            found = (int)ids.items[j];
            break;
        }
    }
    intlist_free(&ids);
    return found;
}

static bool variable_used_from_line(Project *p, int sym, int line)
{
    size_t j;

    if (sym < 0)
        return false;
    for (j = 0; j < p->var_use_count; j++) {
        if (p->var_uses[j].variable == sym && p->var_uses[j].line == line)
            return true;
    }
    return false;
}

static void test_relation_false_edges(void)
{
    char tmpl[] = "/tmp/si-false-edges-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char *core = NULL;
    char *header = NULL;
    char *qual = NULL;
    char *other = NULL;
    static const char core_text[] =
        "static int macro_target(int x)\n"
        "{\n"
        "    return x;\n"
        "}\n"
        "\n"
        "static int macro_user(int x)\n"
        "{\n"
        "#define macro_target(x) ((x) + 1)\n"
        "    return macro_target(x);\n"
        "}\n"
        "\n"
        "static int cond_value(int x)\n"
        "{\n"
        "    return x;\n"
        "}\n"
        "\n"
        "static int cond_user(const char *s)\n"
        "{\n"
        "    if (const char *cond_value = s)\n"
        "        return cond_value[0];\n"
        "    return 0;\n"
        "}\n"
        "\n"
        "static int assign_target(int x)\n"
        "{\n"
        "    return x;\n"
        "}\n"
        "\n"
        "static void assign_user(void)\n"
        "{\n"
        "    assign_target = 0;\n"
        "}\n"
        "\n"
        "struct tag_target {\n"
        "    int x;\n"
        "};\n"
        "\n"
        "static int tag_target(int x)\n"
        "{\n"
        "    return x;\n"
        "}\n"
        "\n"
        "static int tag_user(void)\n"
        "{\n"
        "    struct tag_target *p = 0;\n"
        "    return p != 0;\n"
        "}\n"
        "\n"
        "static int member_fn(int x)\n"
        "{\n"
        "    return x;\n"
        "}\n"
        "\n"
        "static int member_user(void)\n"
        "{\n"
        "    struct member_box {\n"
        "        int member_fn;\n"
        "        int other;\n"
        "    } box;\n"
        "    box.member_fn = 1;\n"
        "    return member_fn(2);\n"
        "}\n"
        "\n"
        "struct arrow_box {\n"
        "    int (*arrow_fn)(int);\n"
        "};\n"
        "\n"
        "static int arrow_fn(int x)\n"
        "{\n"
        "    return x;\n"
        "}\n"
        "\n"
        "static int arrow_user(struct arrow_box *b)\n"
        "{\n"
        "    return b->arrow_fn(1);\n"
        "}\n"
        "\n"
        "static int macro_shadow_value;\n"
        "static int assign_shadow_value;\n"
        "\n"
        "static int shadow_user(void)\n"
        "{\n"
        "#define macro_shadow_value(x) ((x) + 1)\n"
        "    macro_shadow_value = assign_shadow_value;\n"
        "    return macro_shadow_value + assign_shadow_value;\n"
        "}\n";
    static const char header_text[] =
        "#ifndef CMSYSTEMTOOLS_H\n"
        "#define CMSYSTEMTOOLS_H\n"
        "class cmSystemTools {\n"
        "public:\n"
        "    static bool GetErrorOccuredFlag() { return false; }\n"
        "};\n"
        "#endif\n";
    static const char qual_text[] =
        "#include \"cmSystemTools.h\"\n"
        "\n"
        "bool class_use(void)\n"
        "{\n"
        "    return cmSystemTools::GetErrorOccuredFlag();\n"
        "}\n"
        "\n"
        "int ios_use(void)\n"
        "{\n"
        "    return ios::in;\n"
        "}\n";
    static const char other_text[] =
        "int in(void)\n"
        "{\n"
        "    return 1;\n"
        "}\n";
    Project p;
    char *err = NULL;
    bool loaded = false;

    check(dir != NULL, "false edges: temp project");
    if (!dir)
        return;
    core = path_join(dir, "core.c");
    header = path_join(dir, "cmSystemTools.h");
    qual = path_join(dir, "qual.cpp");
    other = path_join(dir, "other.c");
    check(file_write_atomic(core, core_text, strlen(core_text), &err),
          "false edges: write core");
    free(err);
    err = NULL;
    check(file_write_atomic(header, header_text, strlen(header_text), &err),
          "false edges: write header");
    free(err);
    err = NULL;
    check(file_write_atomic(qual, qual_text, strlen(qual_text), &err),
          "false edges: write qualified uses");
    free(err);
    err = NULL;
    check(file_write_atomic(other, other_text, strlen(other_text), &err),
          "false edges: write other source");
    free(err);
    err = NULL;
    loaded = project_load(&p, dir, NULL, NULL, &err);
    check(loaded, "false edges: project loads");
    if (loaded) {
        bool built = project_build_relations(&p, NULL, NULL, &err);
        check(built, "false edges: relations build");
        if (built) {
            int macro = find_function_symbol(&p, "macro_target");
            int cond = find_function_symbol(&p, "cond_value");
            int assign = find_function_symbol(&p, "assign_target");
            int tag = find_function_symbol(&p, "tag_target");
            int member = find_function_symbol(&p, "member_fn");
            int arrow = find_function_symbol(&p, "arrow_fn");
            int in_fn = find_function_symbol(&p, "in");
            int header_fn = find_function_symbol(&p, "GetErrorOccuredFlag");
            int macro_var = find_variable_symbol(&p, "macro_shadow_value");
            int assign_var = find_variable_symbol(&p, "assign_shadow_value");

            check(macro_var >= 0 &&
                  variable_used_from_line(&p, macro_var, 84) &&
                  variable_used_from_line(&p, macro_var, 85),
                  "false edges: macro-shadowed variable use is kept");
            check(assign_var >= 0 &&
                  variable_used_from_line(&p, assign_var, 84) &&
                  variable_used_from_line(&p, assign_var, 85),
                  "false edges: assignment lhs variable use is kept");
            check(macro >= 0 && !symbol_called_from_line(&p, macro, 9),
                  "false edges: same-file macro is not a call");
            check(cond >= 0 && !symbol_called_from_line(&p, cond, 19) &&
                  !symbol_called_from_line(&p, cond, 20),
                  "false edges: if-condition local shadows a function");
            check(assign >= 0 && !symbol_called_from_line(&p, assign, 31),
                  "false edges: assignment target is not a reference");
            check(tag >= 0 && !symbol_called_from_line(&p, tag, 45),
                  "false edges: aggregate tag is not a function value");
            check(member >= 0 && symbol_called_from_line(&p, member, 61) &&
                  !symbol_called_from_line(&p, member, 60),
                  "false edges: aggregate member does not shadow a call");
            check(arrow >= 0 && !symbol_called_from_line(&p, arrow, 75),
                  "false edges: arrow member is not a free function");
            check(in_fn >= 0 && !symbol_called_from_line(&p, in_fn, 10),
                  "false edges: qualified constant does not bind a free function");
            check(header_fn >= 0 &&
                  symbol_called_from_line(&p, header_fn, 5),
                  "false edges: header-named qualifier resolves inline member");
        }
        project_free(&p);
        free(err);
        err = NULL;
    }
    free(err);
    remove(core);
    remove(header);
    remove(qual);
    remove(other);
    free(core);
    free(header);
    free(qual);
    free(other);
    rmdir(dir);
}

static void test_relation_function_value_args(void)
{
    char tmpl[] = "/tmp/si-fn-value-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char *core = NULL;
    static const char core_text[] =
        "static int value_handler(int x)\n"
        "{\n"
        "    return x;\n"
        "}\n"
        "\n"
        "static void take_handler(void (*fn)(int));\n"
        "\n"
        "static void value_bare(void)\n"
        "{\n"
        "    take_handler(value_handler);\n"
        "}\n"
        "\n"
        "static void value_addr(void)\n"
        "{\n"
        "    take_handler(&value_handler);\n"
        "}\n"
        "\n"
        "static void value_assign(void)\n"
        "{\n"
        "    void (*fp)(int) = value_handler;\n"
        "    (void)fp;\n"
        "}\n"
        "\n"
        "static void value_paren(void)\n"
        "{\n"
        "    take_handler((value_handler));\n"
        "}\n";
    Project p;
    char *err = NULL;
    bool loaded = false;

    check(dir != NULL, "fn value: temp project");
    if (!dir)
        return;
    core = path_join(dir, "core.c");
    check(file_write_atomic(core, core_text, strlen(core_text), &err),
          "fn value: write core");
    free(err);
    err = NULL;
    loaded = project_load(&p, dir, NULL, NULL, &err);
    check(loaded, "fn value: project loads");
    if (loaded) {
        bool built = project_build_relations(&p, NULL, NULL, &err);
        check(built, "fn value: relations build");
        if (built) {
            int handler = find_function_symbol(&p, "value_handler");
            check(handler >= 0, "fn value: handler is indexed");
            check(symbol_called_from_line(&p, handler, 10),
                  "fn value: bare call argument is a [ref]");
            check(symbol_called_from_line(&p, handler, 15),
                  "fn value: address-of call argument is a [ref]");
            check(symbol_called_from_line(&p, handler, 20),
                  "fn value: function pointer initializer is a [ref]");
            check(symbol_called_from_line(&p, handler, 26),
                  "fn value: parenthesized call argument is a [ref]");
        }
        project_free(&p);
        free(err);
        err = NULL;
    }
    free(err);
    remove(core);
    rmdir(dir);
    free(core);
}

/*
 * A local aggregate initializer is one declaration.  Its braces and commas
 * must not be scanned as independent statements: a function value inside the
 * initializer would otherwise be remembered as a local variable and hide
 * calls to that function for the rest of the body.
 */
static void test_relation_local_aggregate_initializer(void)
{
    char tmpl[] = "/tmp/si-local-init-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char *core = NULL;
    static const char core_text[] =
        "static int local_value_handler(void)\n"
        "{\n"
        "    return 0;\n"
        "}\n"
        "\n"
        "struct local_slot { const char *name; int (*fn)(void); };\n"
        "\n"
        "static int local_table_refs(void)\n"
        "{\n"
        "    struct local_slot table[] = {\n"
        "        {\"H\", local_value_handler},\n"
        "        {0, 0}\n"
        "    };\n"
        "    return local_value_handler();\n"
        "}\n"
        "\n"
        "static int local_table_oneline(void)\n"
        "{\n"
        "    struct local_slot table[] = { {\"H\", local_value_handler} };\n"
        "    return 0;\n"
        "}\n"
        "\n"
        "static void local_compound_take(struct local_slot *slot)\n"
        "{\n"
        "    (void)slot;\n"
        "}\n"
        "\n"
        "static void local_compound_arg(void)\n"
        "{\n"
        "    local_compound_take(&(struct local_slot){ \"H\", local_value_handler });\n"
        "    local_value_handler();\n"
        "}\n";
    Project p;
    char *err = NULL;
    bool loaded = false;

    check(dir != NULL, "local init: temp project");
    if (!dir)
        return;
    core = path_join(dir, "core.c");
    check(file_write_atomic(core, core_text, strlen(core_text), &err),
          "local init: write core");
    free(err);
    err = NULL;
    loaded = project_load(&p, dir, NULL, NULL, &err);
    check(loaded, "local init: project loads");
    if (loaded) {
        bool built = project_build_relations(&p, NULL, NULL, &err);
        check(built, "local init: relations build");
        if (built) {
            int handler = find_function_symbol(&p, "local_value_handler");
            check(handler >= 0, "local init: handler is indexed");
            check(symbol_called_from_line(&p, handler, 11),
                  "local init: multi-line initializer value is a [ref]");
            check(symbol_called_from_line(&p, handler, 19),
                  "local init: single-line initializer value is a [ref]");
            check(symbol_called_from_line(&p, handler, 30),
                  "local init: compound literal value is a [ref]");
            /*
             * Three initializer references, two direct calls, and the
             * local_compound_take() call are six distinct edges.
             * project_context() lists one site per caller and prefers the
             * reference edge, so count the graph directly.
             */
            check(project_call_edge_count(&p) == 6,
                  "local init: calls after initializers are kept");
        }
        project_free(&p);
        free(err);
        err = NULL;
    }
    free(err);
    remove(core);
    rmdir(dir);
    free(core);
}

/*
 * Macro-generated declarations have no trailing semicolon, so the next real
 * variable declaration shares their statement.  The macro argument (for
 * example the type in ASN1_SEQUENCE(X)) must not become a variable, and the
 * real initializer must keep its own caller.
 */
static void test_relation_macro_declaration_initializer(void)
{
    char tmpl[] = "/tmp/si-macro-decl-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char *core = NULL;
    static const char core_text[] =
        "#define ASN1_SEQUENCE(t)\n"
        "#define ASN1_SEQUENCE_END(t)\n"
        "#define IMPLEMENT_ASN1_FUNCTIONS(t)\n"
        "#define IMPLEMENT_ASN1_DUP_FUNCTION(t)\n"
        "#define ASN1_ITEM_TEMPLATE(t)\n"
        "#define ASN1_EX_TEMPLATE_TYPE(a, b, c, d)\n"
        "#define ASN1_ITEM_TEMPLATE_END(t)\n"
        "\n"
        "static int macro_decl_new(void) { return 0; }\n"
        "static void macro_decl_free(void) { }\n"
        "\n"
        "ASN1_SEQUENCE(macro_entry) = {\n"
        "    1\n"
        "} ASN1_SEQUENCE_END(macro_entry)\n"
        "\n"
        "IMPLEMENT_ASN1_FUNCTIONS(macro_entry)\n"
        "IMPLEMENT_ASN1_DUP_FUNCTION(macro_entry)\n"
        "\n"
        "ASN1_ITEM_TEMPLATE(macro_entries) =\n"
        "    ASN1_EX_TEMPLATE_TYPE(1, 2, name, macro_entry)\n"
        "ASN1_ITEM_TEMPLATE_END(macro_entries)\n"
        "\n"
        "const struct macro_ff_st macro_ff = {\n"
        "    0,\n"
        "    macro_decl_new,\n"
        "    macro_decl_free,\n"
        "};\n";
    Project p;
    char *err = NULL;
    bool loaded = false;

    check(dir != NULL, "macro decl init: temp project");
    if (!dir)
        return;
    core = path_join(dir, "core.c");
    check(file_write_atomic(core, core_text, strlen(core_text), &err),
          "macro decl init: write core");
    free(err);
    err = NULL;
    loaded = project_load(&p, dir, NULL, NULL, &err);
    check(loaded, "macro decl init: project loads");
    if (loaded) {
        bool built = project_build_relations(&p, NULL, NULL, &err);
        check(built, "macro decl init: relations build");
        if (built) {
            int var = find_variable_symbol(&p, "macro_ff");
            int newfn = find_function_symbol(&p, "macro_decl_new");
            int freefn = find_function_symbol(&p, "macro_decl_free");
            check(var >= 0, "macro decl init: real variable indexed");
            check(find_variable_symbol(&p, "macro_entry") < 0,
                  "macro decl init: macro argument is not a variable");
            check(newfn >= 0 && freefn >= 0,
                  "macro decl init: functions indexed");
            check(symbol_referenced_by(&p, newfn, 25, "macro_ff"),
                  "macro decl init: first value belongs to macro_ff");
            check(symbol_referenced_by(&p, freefn, 26, "macro_ff"),
                  "macro decl init: second value belongs to macro_ff");
            check(project_call_edge_count(&p) == 2,
                  "macro decl init: exactly two reference edges");
        }
        project_free(&p);
        free(err);
        err = NULL;
    }
    free(err);
    remove(core);
    rmdir(dir);
    free(core);
}

static void test_function_typedef_declarations(void)
{
    char tmpl[] = "/tmp/si-fn-typedef-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char *header = NULL;
    char *impl = NULL;
    static const char header_text[] =
        "typedef int fn_decl_t(void *ctx);\n"
        "typedef int (fn_paren_t)(void *ctx);\n"
        "typedef int (*fn_ptr_t)(void *ctx);\n"
        "typedef int (*fn_arr_t[2])(void *ctx);\n"
        "typedef int (WINAPI *fn_cc_t)(void *ctx);\n"
        "\n"
        "fn_decl_t fn_decl;\n"
        "fn_paren_t fn_paren;\n"
        "fn_ptr_t fn_ptr_var;\n"
        "fn_arr_t fn_arr_var;\n"
        "fn_cc_t fn_cc_var;\n";
    static const char impl_text[] =
        "#include \"fn_types.h\"\n"
        "int fn_decl(void *ctx) { return ctx != 0; }\n"
        "int fn_paren(void *ctx) { return ctx == 0; }\n"
        "static int fn_target(void *ctx) { return ctx != 0; }\n"
        "typedef void (*callback_t)(int);\n"
        "static callback_t callbacks[] = { fn_decl, fn_paren };\n"
        "fn_ptr_t fn_ptr_var = fn_target;\n"
        "fn_arr_t fn_arr_var = { fn_target, 0 };\n";
    Project p;
    char *err = NULL;
    bool loaded = false;

    check(dir != NULL, "fn typedef: temp project");
    if (!dir)
        return;
    header = path_join(dir, "fn_types.h");
    impl = path_join(dir, "fn_types.c");
    check(file_write_atomic(header, header_text, strlen(header_text), &err),
          "fn typedef: write header");
    free(err);
    err = NULL;
    check(file_write_atomic(impl, impl_text, strlen(impl_text), &err),
          "fn typedef: write source");
    free(err);
    err = NULL;
    loaded = project_load(&p, dir, NULL, NULL, &err);
    check(loaded, "fn typedef: project loads");
    if (loaded) {
        static const char *const type_names[] = {
            "fn_decl_t", "fn_paren_t", "fn_ptr_t", "fn_arr_t", "fn_cc_t"
        };
        IntList ids;
        size_t i;
        int decl_idx = -1;
        int paren_idx = -1;
        bool built;

        for (i = 0; i < SI_ARRAY_LEN(type_names); i++) {
            bool saw_typedef = false;
            size_t j;

            intlist_init(&ids);
            project_find_symbols(&p, type_names[i], &ids);
            for (j = 0; j < ids.count; j++) {
                if (p.syms[ids.items[j]].kind == SYM_TYPEDEF)
                    saw_typedef = true;
            }
            intlist_free(&ids);
            check(saw_typedef, "fn typedef: function type is indexed");
        }

        {
            bool saw_proto = false;
            bool saw_variable = false;

            intlist_init(&ids);
            project_find_symbols(&p, "fn_decl", &ids);
            for (i = 0; i < ids.count; i++) {
                if (p.syms[ids.items[i]].kind == SYM_PROTOTYPE)
                    saw_proto = true;
                if (p.syms[ids.items[i]].kind == SYM_FUNCTION)
                    decl_idx = (int)ids.items[i];
                if (p.syms[ids.items[i]].kind == SYM_VARIABLE)
                    saw_variable = true;
            }
            intlist_free(&ids);
            check(saw_proto,
                  "fn typedef: direct function declaration is a prototype");
            check(!saw_variable,
                  "fn typedef: function declaration is not a variable");
        }

        {
            bool saw_proto = false;

            intlist_init(&ids);
            project_find_symbols(&p, "fn_paren", &ids);
            for (i = 0; i < ids.count; i++) {
                if (p.syms[ids.items[i]].kind == SYM_PROTOTYPE)
                    saw_proto = true;
                if (p.syms[ids.items[i]].kind == SYM_FUNCTION)
                    paren_idx = (int)ids.items[i];
            }
            intlist_free(&ids);
            check(saw_proto,
                  "fn typedef: parenthesized type declaration is a prototype");
        }

        intlist_init(&ids);
        project_find_symbols(&p, "fn_ptr_var", &ids);
        check(ids.count > 0, "fn typedef: function pointer variable is indexed");
        for (i = 0; i < ids.count; i++) {
            check(p.syms[ids.items[i]].kind == SYM_VARIABLE,
                  "fn typedef: function pointer typedef stays a variable");
        }
        intlist_free(&ids);

        intlist_init(&ids);
        project_find_symbols(&p, "fn_arr_var", &ids);
        check(ids.count > 0, "fn typedef: function pointer array variable is indexed");
        for (i = 0; i < ids.count; i++) {
            check(p.syms[ids.items[i]].kind == SYM_VARIABLE,
                  "fn typedef: function pointer array typedef stays a variable");
        }
        intlist_free(&ids);

        intlist_init(&ids);
        project_find_symbols(&p, "fn_cc_var", &ids);
        check(ids.count > 0, "fn typedef: calling-convention variable is indexed");
        for (i = 0; i < ids.count; i++) {
            check(p.syms[ids.items[i]].kind == SYM_VARIABLE,
                  "fn typedef: calling-convention typedef stays a variable");
        }
        intlist_free(&ids);

        built = project_build_relations(&p, NULL, NULL, &err);
        check(built, "fn typedef: relations build");
        if (built) {
            int targets[2];
            size_t t;
            targets[0] = decl_idx;
            targets[1] = paren_idx;
            for (t = 0; t < 2; t++) {
                SymbolContext ctx;
                bool saw_callback = false;
                size_t j;

                if (targets[t] < 0) {
                    check(false, "fn typedef: target function indexed");
                    continue;
                }
                symbol_context_init(&ctx);
                check(project_context(&p, targets[t], &ctx),
                      "fn typedef: function context");
                for (j = 0; j < ctx.callers.count; j++) {
                    if (strstr(ctx.callers.items[j].preview, "callbacks") != NULL)
                        saw_callback = true;
                }
                check(saw_callback,
                      "fn typedef: declaration no longer shadows [ref]");
                symbol_context_free(&ctx);
            }
        }
        project_free(&p);
        free(err);
        err = NULL;
    }
    free(err);
    remove(header);
    remove(impl);
    rmdir(dir);
    free(header);
    free(impl);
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
    test_syntax_weak_macros();
    test_syntax_include_guard();
#ifndef _WIN32
    test_makefile_macros();
#endif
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
    test_include_file_index();
    test_scan_build_depth();
    test_relation_same_name_prefers_near_dir();
    test_conditional_scope_close();
    test_initializer_guard_and_shadow();
    test_function_typedef_declarations();
    test_relation_goto_label();
    test_relation_false_edges();
    test_relation_function_value_args();
    test_relation_local_aggregate_initializer();
    test_relation_macro_declaration_initializer();
#endif
    test_project(root);
    printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
