#include "si.h"
#include "syntax.h"
#include "text.h"

#include <ctype.h>

static const char *const keywords[] = {
    "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand",
    "bitor", "break", "case", "catch", "char8_t", "char16_t",
    "char32_t", "class", "co_await", "co_return", "co_yield", "compl",
    "concept", "const", "consteval", "constexpr", "constinit",
    "const_cast", "continue", "decltype", "default", "delete", "do",
    "dynamic_cast", "else", "enum", "explicit", "export", "extern",
    "false", "for", "friend", "goto", "if", "inline", "mutable",
    "namespace", "new", "noexcept", "not", "not_eq", "nullptr",
    "operator", "or", "or_eq", "private", "protected", "public",
    "register", "reinterpret_cast", "requires", "return", "sizeof",
    "static", "static_assert", "static_cast", "struct", "switch",
    "template", "this", "thread_local", "throw", "true", "try",
    "typedef", "typeid", "typename", "union", "using", "virtual",
    "volatile", "while", "xor", "xor_eq",
    "_Alignas", "_Alignof", "_Atomic", "_Bool", "_Complex", "_Generic",
    "_Imaginary", "_Noreturn", "_Static_assert", "_Thread_local"
};

static const char *const types[] = {
    "bool", "char", "double", "float", "int", "long", "short",
    "signed", "unsigned", "void", "wchar_t", "size_t", "ssize_t",
    "ptrdiff_t", "intptr_t", "uintptr_t", "intmax_t", "uintmax_t",
    "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t",
    "uint32_t", "uint64_t", "off_t", "time_t", "clock_t", "FILE",
    "DIR", "pid_t", "mode_t", "uid_t", "gid_t", "socklen_t",
    "va_list", "stdint", "uint", "ulong", "uchar", "ushort"
};

static bool name_in(const char *s, size_t len, const char *const *list,
size_t count)
{
    size_t i;
    size_t j;
    for (i = 0; i < count; i++) {
        const char *w = list[i];
        for (j = 0; j < len; j++) {
            if (!w[j] || s[j] != w[j])
            break;
        }
        if (j == len && w[j] == '\0')
        return true;
    }
    return false;
}

static bool is_keyword(const char *s, size_t len)
{
    return name_in(s, len, keywords, SI_ARRAY_LEN(keywords));
}

static bool is_type(const char *s, size_t len)
{
    return name_in(s, len, types, SI_ARRAY_LEN(types));
}

size_t syntax_keyword_count(void)
{
    return SI_ARRAY_LEN(keywords);
}

const char *syntax_keyword_at(size_t index)
{
    return index < SI_ARRAY_LEN(keywords) ? keywords[index] : NULL;
}

size_t syntax_type_count(void)
{
    return SI_ARRAY_LEN(types);
}

const char *syntax_type_at(size_t index)
{
    return index < SI_ARRAY_LEN(types) ? types[index] : NULL;
}

/* ------------------------------------------------------------------ */
/* Preprocessor conditionals                                           */
/* ------------------------------------------------------------------ */

#define SYN_MAX_COND_DEPTH 128

/* Rendering state for one line/branch. */
enum {
    COND_INACTIVE = 0,
    COND_ACTIVE = 1,
    COND_UNKNOWN = 2
};

/* Definedness of a macro name. */
enum {
    MACRO_UNDEFINED = 0,
    MACRO_DEFINED = 1,
    MACRO_UNKNOWN = 2
};

typedef struct {
    unsigned char parent;
    unsigned char active;
    unsigned char taken; /* 0 = none, 1 = definite, 2 = maybe */
} CondFrame;

typedef struct {
    char *name;
    char *value;
    unsigned char state;
} LocalMacro;

typedef struct {
    LocalMacro *items;
    size_t count;
    size_t cap;
} LocalMacroList;

typedef struct {
    const char *name;
    long value;
} PredefMacro;

static const PredefMacro predefs[] = {
    {"__STDC__", 1},
    {"__STDC_HOSTED__", 1},
    {"__LINE__", 1},
#ifdef __STDC_VERSION__
    {"__STDC_VERSION__", (long)__STDC_VERSION__},
#endif
#ifdef __GNUC__
    {"__GNUC__", __GNUC__},
    {"__GNUC_MINOR__", __GNUC_MINOR__},
    {"__GNUC_PATCHLEVEL__", __GNUC_PATCHLEVEL__},
#endif
#ifdef __clang__
    {"__clang__", 1},
    {"__clang_major__", __clang_major__},
    {"__clang_minor__", __clang_minor__},
    {"__clang_patchlevel__", __clang_patchlevel__},
#endif
#ifdef __linux__
    {"__linux__", 1},
    {"__linux", 1},
    {"linux", 1},
    {"__gnu_linux__", 1},
#endif
#ifdef __unix__
    {"__unix__", 1},
    {"__unix", 1},
    {"unix", 1},
#endif
#ifdef __APPLE__
    {"__APPLE__", 1},
    {"__MACH__", 1},
#endif
#ifdef _WIN32
    {"_WIN32", 1},
#endif
#ifdef _WIN64
    {"_WIN64", 1},
#endif
#ifdef __x86_64__
    {"__x86_64__", 1},
    {"__amd64__", 1},
    {"__amd64", 1},
#endif
#ifdef __aarch64__
    {"__aarch64__", 1},
#endif
#ifdef __arm__
    {"__arm__", 1},
#endif
#ifdef __i386__
    {"__i386__", 1},
    {"__i386", 1},
    {"i386", 1},
#endif
};

static StrList g_project_macros;
static StrList g_build_defines;
static StrList g_build_weak_defines;
static StrList g_build_undefs;
static StrList g_build_unknowns;
static uint64_t g_macro_rev = 1;

static void copy_strlist(StrList *dst, const StrList *src)
{
    size_t i;

    strlist_init(dst);
    if (!src)
        return;
    for (i = 0; i < src->count; i++)
        strlist_push(dst, src->items[i]);
}

static bool list_macro_lookup(const StrList *list, const char *name,
                              size_t len, const char **value)
{
    size_t i;

    if (!list)
        return false;
    for (i = 0; i < list->count; i++) {
        const char *entry = list->items[i];
        const char *eq = strchr(entry, '=');
        size_t entry_len = eq ? (size_t)(eq - entry) : strlen(entry);

        if (entry_len == len && memcmp(entry, name, len) == 0) {
            if (value)
                *value = eq ? eq + 1 : NULL;
            return true;
        }
    }
    return false;
}

void syntax_set_project_macros(const StrList *macros)
{
    size_t i;

    strlist_free(&g_project_macros);
    strlist_init(&g_project_macros);
    if (macros) {
        for (i = 0; i < macros->count; i++)
            strlist_push(&g_project_macros, macros->items[i]);
        strlist_sort(&g_project_macros);
    }
    g_macro_rev++;
    if (g_macro_rev == 0)
        g_macro_rev = 1;
}

void syntax_set_build_macros(const StrList *defines,
                             const StrList *weak_defines,
                             const StrList *undefs,
                             const StrList *unknowns)
{
    strlist_free(&g_build_defines);
    strlist_free(&g_build_weak_defines);
    strlist_free(&g_build_undefs);
    strlist_free(&g_build_unknowns);
    copy_strlist(&g_build_defines, defines);
    copy_strlist(&g_build_weak_defines, weak_defines);
    copy_strlist(&g_build_undefs, undefs);
    copy_strlist(&g_build_unknowns, unknowns);
    g_macro_rev++;
    if (g_macro_rev == 0)
        g_macro_rev = 1;
}

static LocalMacro *local_macro_find(LocalMacroList *l, const char *name,
                                    size_t len)
{
    size_t i;

    for (i = 0; i < l->count; i++) {
        if (strlen(l->items[i].name) == len &&
            memcmp(l->items[i].name, name, len) == 0)
            return &l->items[i];
    }
    return NULL;
}

static const LocalMacro *local_macro_find_const(const LocalMacroList *l,
                                                const char *name, size_t len)
{
    size_t i;

    for (i = 0; i < l->count; i++) {
        if (strlen(l->items[i].name) == len &&
            memcmp(l->items[i].name, name, len) == 0)
            return &l->items[i];
    }
    return NULL;
}

static LocalMacro *local_macro_slot(LocalMacroList *l, const char *name,
                                    size_t len)
{
    LocalMacro *m = local_macro_find(l, name, len);

    if (m)
        return m;
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 16;
        l->items = xrealloc(l->items, l->cap * sizeof(*l->items));
    }
    m = &l->items[l->count++];
    memset(m, 0, sizeof(*m));
    m->name = xstrndup(name, len);
    return m;
}

static void local_macro_set(LocalMacroList *l, const char *name, size_t len,
                            const char *value, size_t value_len,
                            unsigned char state)
{
    LocalMacro *m = local_macro_slot(l, name, len);

    free(m->value);
    m->value = NULL;
    m->state = state;
    if (state == MACRO_DEFINED && value && value_len > 0)
        m->value = xstrndup(value, value_len);
}

static void local_macros_free(LocalMacroList *l)
{
    size_t i;

    for (i = 0; i < l->count; i++) {
        free(l->items[i].name);
        free(l->items[i].value);
    }
    free(l->items);
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

static bool predef_lookup(const char *name, size_t len, long *value)
{
    size_t i;

    for (i = 0; i < SI_ARRAY_LEN(predefs); i++) {
        if (strlen(predefs[i].name) == len &&
            memcmp(predefs[i].name, name, len) == 0) {
            if (value)
                *value = predefs[i].value;
            return true;
        }
    }
    return false;
}

typedef struct {
    const char *p;
    const char *end;
    const LocalMacroList *local;
} PpExpr;

static void pp_skip(PpExpr *e)
{
    while (e->p < e->end && isspace((unsigned char)*e->p))
        e->p++;
}

static bool pp_read_ident(const char **pp, const char *end,
                          const char **name, size_t *len)
{
    const char *p = *pp;

    if (p >= end || !(isalpha((unsigned char)*p) || *p == '_'))
        return false;
    *name = p++;
    while (p < end && (isalnum((unsigned char)*p) || *p == '_'))
        p++;
    *len = (size_t)(p - *name);
    *pp = p;
    return true;
}

static bool parse_number(const char *s, long *out)
{
    char *end;
    long value;

    if (!s || !*s)
        return false;
    value = strtol(s, &end, 0);
    if (end == s)
        return false;
    while (*end == 'u' || *end == 'U' || *end == 'l' || *end == 'L')
        end++;
    if (*end != '\0')
        return false;
    *out = value;
    return true;
}

static unsigned char pp_macro_state(const LocalMacroList *local,
                                    const char *name, size_t len)
{
    const LocalMacro *m = local_macro_find_const(local, name, len);

    if (m)
        return m->state;
    if (list_macro_lookup(&g_build_unknowns, name, len, NULL))
        return MACRO_UNKNOWN;
    if (list_macro_lookup(&g_build_undefs, name, len, NULL))
        return MACRO_UNDEFINED;
    if (list_macro_lookup(&g_build_defines, name, len, NULL))
        return MACRO_DEFINED;
    if (list_macro_lookup(&g_build_weak_defines, name, len, NULL))
        return MACRO_DEFINED;
    if (predef_lookup(name, len, NULL))
        return MACRO_DEFINED;
    if (strlist_contains_n(&g_project_macros, name, len))
        return MACRO_DEFINED;
    return MACRO_UNKNOWN;
}

static bool pp_value_known(const LocalMacroList *local, const char *name,
                           size_t len)
{
    const LocalMacro *m = local_macro_find_const(local, name, len);
    long value;

    if (m) {
        if (m->state == MACRO_UNDEFINED)
            return true;
        if (m->state == MACRO_DEFINED)
            return parse_number(m->value, &value);
        return false;
    }
    if (list_macro_lookup(&g_build_unknowns, name, len, NULL))
        return false;
    if (list_macro_lookup(&g_build_undefs, name, len, NULL))
        return true;
    {
        const char *value_text = NULL;

        if (list_macro_lookup(&g_build_defines, name, len, &value_text))
            return !value_text || parse_number(value_text, &value);
    }
    if (list_macro_lookup(&g_build_weak_defines, name, len, NULL))
        return false;
    return predef_lookup(name, len, NULL);
}

/*
 * A condition is only safe to evaluate when every macro it references has a
 * known value.  Names that may come from the build system, a system header,
 * or a compiler flag stay unknown and must not gray either branch.
 */
static bool pp_expr_has_unknown(const char *text, size_t len,
                                const LocalMacroList *local)
{
    const char *p = text;
    const char *end = text + len;

    while (p < end) {
        const char *name = NULL;
        size_t n = 0;

        while (p < end && !(isalpha((unsigned char)*p) || *p == '_'))
            p++;
        if (p >= end || !pp_read_ident(&p, end, &name, &n))
            break;
        if (n == 7 && memcmp(name, "defined", 7) == 0) {
            const char *target = NULL;
            size_t target_len = 0;

            while (p < end && isspace((unsigned char)*p))
                p++;
            if (p < end && *p == '(') {
                p++;
                while (p < end && isspace((unsigned char)*p))
                    p++;
            }
            if (!pp_read_ident(&p, end, &target, &target_len))
                return true;
            if (pp_macro_state(local, target, target_len) == MACRO_UNKNOWN)
                return true;
            continue;
        }
        if (!pp_value_known(local, name, n))
            return true;
    }
    return false;
}

static long pp_eval_expr(PpExpr *e);

static long pp_macro_value(PpExpr *e, const char *name, size_t len)
{
    const LocalMacro *m = local_macro_find_const(e->local, name, len);
    long value;

    if (m) {
        if (m->state == MACRO_UNDEFINED)
            return 0;
        if (m->state == MACRO_DEFINED && parse_number(m->value, &value))
            return value;
        return 1;
    }
    {
        const char *value_text = NULL;

        if (list_macro_lookup(&g_build_defines, name, len, &value_text)) {
            if (value_text && parse_number(value_text, &value))
                return value;
            return 1;
        }
        if (list_macro_lookup(&g_build_undefs, name, len, NULL))
            return 0;
    }
    if (predef_lookup(name, len, &value))
        return value;
    return 1;
}

static long pp_primary(PpExpr *e)
{
    pp_skip(e);
    if (e->p >= e->end)
        return 0;
    if (*e->p == '(') {
        long value;
        e->p++;
        value = pp_eval_expr(e);
        pp_skip(e);
        if (e->p < e->end && *e->p == ')')
            e->p++;
        return value;
    }
    if (isdigit((unsigned char)*e->p)) {
        char buf[64];
        size_t n = 0;
        while (e->p < e->end &&
               (isalnum((unsigned char)*e->p) || *e->p == '\'' ||
                *e->p == '.')) {
            if (n + 1 < sizeof(buf))
                buf[n++] = *e->p;
            e->p++;
        }
        buf[n] = '\0';
        return strtol(buf, NULL, 0);
    }
    if (isalpha((unsigned char)*e->p) || *e->p == '_') {
        const char *name = NULL;
        size_t len = 0;
        if (pp_read_ident(&e->p, e->end, &name, &len)) {
            if (len == 7 && memcmp(name, "defined", 7) == 0) {
                const char *target = NULL;
                size_t target_len = 0;
                bool paren = false;
                bool known;
                pp_skip(e);
                if (e->p < e->end && *e->p == '(') {
                    paren = true;
                    e->p++;
                    pp_skip(e);
                }
                if (!pp_read_ident(&e->p, e->end, &target, &target_len))
                    return 0;
                known = pp_macro_state(e->local, target, target_len) ==
                        MACRO_DEFINED;
                pp_skip(e);
                if (paren && e->p < e->end && *e->p == ')')
                    e->p++;
                return known ? 1 : 0;
            }
            return pp_macro_value(e, name, len);
        }
    }
    e->p++;
    return 0;
}

static long pp_unary(PpExpr *e)
{
    pp_skip(e);
    if (e->p < e->end) {
        if (*e->p == '!') {
            e->p++;
            return !pp_unary(e);
        }
        if (*e->p == '~') {
            e->p++;
            return ~pp_unary(e);
        }
        if (*e->p == '-') {
            e->p++;
            return -pp_unary(e);
        }
        if (*e->p == '+') {
            e->p++;
            return pp_unary(e);
        }
    }
    return pp_primary(e);
}

enum {
    PP_OP_NONE = 0,
    PP_OP_LOR,
    PP_OP_LAND,
    PP_OP_BOR,
    PP_OP_BXOR,
    PP_OP_BAND,
    PP_OP_EQ,
    PP_OP_NE,
    PP_OP_LT,
    PP_OP_LE,
    PP_OP_GT,
    PP_OP_GE,
    PP_OP_SHL,
    PP_OP_SHR,
    PP_OP_ADD,
    PP_OP_SUB,
    PP_OP_MUL,
    PP_OP_DIV,
    PP_OP_MOD
};

static int pp_binary_op(const char *p, const char *end, int *len)
{
    *len = 0;
    if (p >= end)
        return PP_OP_NONE;
    if (p + 1 < end) {
        if (p[0] == '|' && p[1] == '|') { *len = 2; return PP_OP_LOR; }
        if (p[0] == '&' && p[1] == '&') { *len = 2; return PP_OP_LAND; }
        if (p[0] == '=' && p[1] == '=') { *len = 2; return PP_OP_EQ; }
        if (p[0] == '!' && p[1] == '=') { *len = 2; return PP_OP_NE; }
        if (p[0] == '<' && p[1] == '=') { *len = 2; return PP_OP_LE; }
        if (p[0] == '>' && p[1] == '=') { *len = 2; return PP_OP_GE; }
        if (p[0] == '<' && p[1] == '<') { *len = 2; return PP_OP_SHL; }
        if (p[0] == '>' && p[1] == '>') { *len = 2; return PP_OP_SHR; }
    }
    switch (*p) {
    case '|': *len = 1; return PP_OP_BOR;
    case '^': *len = 1; return PP_OP_BXOR;
    case '&': *len = 1; return PP_OP_BAND;
    case '<': *len = 1; return PP_OP_LT;
    case '>': *len = 1; return PP_OP_GT;
    case '+': *len = 1; return PP_OP_ADD;
    case '-': *len = 1; return PP_OP_SUB;
    case '*': *len = 1; return PP_OP_MUL;
    case '/': *len = 1; return PP_OP_DIV;
    case '%': *len = 1; return PP_OP_MOD;
    default:
        return PP_OP_NONE;
    }
}

static int pp_op_prec(int op)
{
    switch (op) {
    case PP_OP_LOR: return 1;
    case PP_OP_LAND: return 2;
    case PP_OP_BOR: return 3;
    case PP_OP_BXOR: return 4;
    case PP_OP_BAND: return 5;
    case PP_OP_EQ:
    case PP_OP_NE: return 6;
    case PP_OP_LT:
    case PP_OP_LE:
    case PP_OP_GT:
    case PP_OP_GE: return 7;
    case PP_OP_SHL:
    case PP_OP_SHR: return 8;
    case PP_OP_ADD:
    case PP_OP_SUB: return 9;
    case PP_OP_MUL:
    case PP_OP_DIV:
    case PP_OP_MOD: return 10;
    default: return 0;
    }
}

static long pp_apply(int op, long lhs, long rhs)
{
    unsigned long ulhs = (unsigned long)lhs;
    unsigned long urhs = (unsigned long)rhs;

    switch (op) {
    case PP_OP_LOR: return lhs || rhs;
    case PP_OP_LAND: return lhs && rhs;
    case PP_OP_BOR: return lhs | rhs;
    case PP_OP_BXOR: return lhs ^ rhs;
    case PP_OP_BAND: return lhs & rhs;
    case PP_OP_EQ: return lhs == rhs;
    case PP_OP_NE: return lhs != rhs;
    case PP_OP_LT: return lhs < rhs;
    case PP_OP_LE: return lhs <= rhs;
    case PP_OP_GT: return lhs > rhs;
    case PP_OP_GE: return lhs >= rhs;
    case PP_OP_SHL:
        return (rhs >= 0 && urhs < sizeof(long) * 8) ? (long)(ulhs << urhs) : 0;
    case PP_OP_SHR:
        return (rhs >= 0 && urhs < sizeof(long) * 8) ? (long)(ulhs >> urhs) : 0;
    case PP_OP_ADD: return (long)(ulhs + urhs);
    case PP_OP_SUB: return (long)(ulhs - urhs);
    case PP_OP_MUL: return (long)(ulhs * urhs);
    case PP_OP_DIV: return rhs ? lhs / rhs : 0;
    case PP_OP_MOD: return rhs ? lhs % rhs : 0;
    default: return 0;
    }
}

static long pp_binary(PpExpr *e, int min_prec)
{
    long lhs = pp_unary(e);

    for (;;) {
        int len = 0;
        int op;
        int prec;
        long rhs;
        pp_skip(e);
        op = pp_binary_op(e->p, e->end, &len);
        if (op == PP_OP_NONE)
            break;
        prec = pp_op_prec(op);
        if (prec < min_prec)
            break;
        e->p += len;
        rhs = pp_binary(e, prec + 1);
        lhs = pp_apply(op, lhs, rhs);
    }
    return lhs;
}

static long pp_eval_expr(PpExpr *e)
{
    long cond = pp_binary(e, 1);

    pp_skip(e);
    if (e->p < e->end && *e->p == '?') {
        long yes;
        long no;
        e->p++;
        yes = pp_eval_expr(e);
        pp_skip(e);
        if (e->p < e->end && *e->p == ':')
            e->p++;
        no = pp_eval_expr(e);
        return cond ? yes : no;
    }
    return cond;
}

static bool pp_eval_text(const char *text, size_t len,
                         const LocalMacroList *local)
{
    PpExpr e;

    e.p = text;
    e.end = text + len;
    e.local = local;
    return pp_eval_expr(&e) != 0;
}

static unsigned char pp_eval_cond(const char *text, size_t len,
                                  const LocalMacroList *local)
{
    if (pp_expr_has_unknown(text, len, local))
        return COND_UNKNOWN;
    return pp_eval_text(text, len, local) ? COND_ACTIVE : COND_INACTIVE;
}

static const char *skip_space_ptr(const char *p, const char *end)
{
    while (p < end && isspace((unsigned char)*p))
        p++;
    return p;
}

static bool directive_parts(Buffer *b, int line, const char **word,
                            size_t *word_len, const char **rest)
{
    size_t start = buf_line_start(b, line);
    size_t end = buf_line_content_end(b, line);
    const char *p = b->data + start;
    const char *e = b->data + end;

    p = skip_space_ptr(p, e);
    if (p >= e || *p != '#')
        return false;
    p++;
    p = skip_space_ptr(p, e);
    *word = p;
    while (p < e && (isalnum((unsigned char)*p) || *p == '_'))
        p++;
    *word_len = (size_t)(p - *word);
    *rest = p;
    return *word_len > 0;
}

static void cond_push(CondFrame *conds, int *ncond, int *ignored,
                      unsigned char parent, unsigned char active)
{
    if (*ncond < SYN_MAX_COND_DEPTH) {
        CondFrame *f = &conds[*ncond];
        f->parent = parent;
        f->active = active;
        f->taken = active == COND_ACTIVE ? 1 :
                   (active == COND_UNKNOWN ? 2 : 0);
        (*ncond)++;
    } else {
        (*ignored)++;
    }
}

static void cond_update_taken(CondFrame *f)
{
    if (f->active == COND_ACTIVE)
        f->taken = 1;
    else if (f->active == COND_UNKNOWN && f->taken != 1)
        f->taken = 2;
}

/*
 * Return the first real code character on a line, skipping whitespace and
 * comments.  *state carries an open block comment across lines.  Returns NULL
 * for blank lines and comment-only lines.
 */
static const char *line_code_start(const char *s, size_t len,
                                   unsigned char *state)
{
    size_t i = 0;

    while (i < len) {
        if (*state) {
            if (s[i] == '*' && i + 1 < len && s[i + 1] == '/') {
                *state = 0;
                i += 2;
            } else {
                i++;
            }
            continue;
        }
        if (isspace((unsigned char)s[i])) {
            i++;
            continue;
        }
        if (s[i] == '/' && i + 1 < len && s[i + 1] == '/')
            return NULL;
        if (s[i] == '/' && i + 1 < len && s[i + 1] == '*') {
            *state = 1;
            i += 2;
            continue;
        }
        return s + i;
    }
    return NULL;
}

static bool directive_at(const char *p, const char *end, const char **word,
                         size_t *word_len, const char **rest)
{
    p = skip_space_ptr(p, end);
    if (p >= end || *p != '#')
        return false;
    p++;
    p = skip_space_ptr(p, end);
    *word = p;
    while (p < end && (isalnum((unsigned char)*p) || *p == '_'))
        p++;
    *word_len = (size_t)(p - *word);
    *rest = p;
    return *word_len > 0;
}

/*
 * Recognize the usual include guard at the top of a header:
 *   #ifndef NAME           /  #if !defined(NAME)
 *   #define NAME
 * The guard must be the first directive and the define must come next.
 */
static bool include_guard_find(Buffer *b, char *name, size_t name_size,
                               int *guard_line, size_t *name_len)
{
    size_t n = buf_line_count(b);
    size_t line;
    unsigned char state = 0;
    char guard[128];
    size_t guard_len = 0;
    int stage = 0;
    int found_line = -1;

    for (line = 0; line < n; line++) {
        size_t start = buf_line_start(b, (int)line);
        size_t end = buf_line_content_end(b, (int)line);
        const char *code = line_code_start(b->data + start, end - start,
                                           &state);
        const char *word = NULL;
        const char *rest = NULL;
        const char *limit = b->data + end;
        size_t word_len = 0;

        if (!code)
            continue;
        if (!directive_at(code, limit, &word, &word_len, &rest))
            return false;
        if (stage == 0) {
            const char *p = skip_space_ptr(rest, limit);

            if (word_len == 6 && memcmp(word, "pragma", 6) == 0)
                continue;
            if (word_len == 6 && memcmp(word, "ifndef", 6) == 0) {
                if (!pp_read_ident(&p, limit, &code, &guard_len) ||
                    guard_len >= sizeof(guard))
                    return false;
                memcpy(guard, code, guard_len);
                guard[guard_len] = '\0';
                found_line = (int)line;
                stage = 1;
                continue;
            }
            if (word_len == 2 && memcmp(word, "if", 2) == 0) {
                const char *neg = NULL;
                size_t neg_len = 0;

                if (p >= limit || *p != '!')
                    return false;
                p = skip_space_ptr(p + 1, limit);
                if (!pp_read_ident(&p, limit, &neg, &neg_len) ||
                    neg_len != 7 || memcmp(neg, "defined", 7) != 0)
                    return false;
                p = skip_space_ptr(p, limit);
                if (p < limit && *p == '(') {
                    p++;
                    p = skip_space_ptr(p, limit);
                }
                if (!pp_read_ident(&p, limit, &code, &guard_len) ||
                    guard_len >= sizeof(guard))
                    return false;
                memcpy(guard, code, guard_len);
                guard[guard_len] = '\0';
                p = skip_space_ptr(p, limit);
                if (p < limit && *p == ')')
                    p++;
                p = skip_space_ptr(p, limit);
                if (p < limit && !(*p == '/' && p + 1 < limit &&
                                   (p[1] == '/' || p[1] == '*')))
                    return false;
                found_line = (int)line;
                stage = 1;
                continue;
            }
            return false;
        }
        if (stage == 1) {
            if (word_len != 6 || memcmp(word, "define", 6) != 0)
                return false;
            {
                const char *p = skip_space_ptr(rest, limit);
                const char *defined = NULL;
                size_t defined_len = 0;

                if (!pp_read_ident(&p, limit, &defined, &defined_len))
                    return false;
                if (defined_len != guard_len ||
                    memcmp(defined, guard, guard_len) != 0)
                    return false;
            }
            if (guard_len + 1 > name_size)
                return false;
            memcpy(name, guard, guard_len);
            name[guard_len] = '\0';
            *name_len = guard_len;
            *guard_line = found_line;
            return true;
        }
    }
    return false;
}

static void handle_conditional_line(Buffer *b, int line,
                                    unsigned char parent, CondFrame *conds,
                                    int *ncond, int *ignored,
                                    LocalMacroList *macros,
                                    bool force_active)
{
    const char *word = NULL;
    const char *rest = NULL;
    const char *end;
    size_t word_len = 0;

    if (!directive_parts(b, line, &word, &word_len, &rest))
        return;
    end = b->data + buf_line_content_end(b, line);

    if ((word_len == 2 && memcmp(word, "if", 2) == 0) ||
        (word_len == 5 && memcmp(word, "ifdef", 5) == 0) ||
        (word_len == 6 && memcmp(word, "ifndef", 6) == 0)) {
        unsigned char value = COND_INACTIVE;

        if (force_active) {
            value = COND_ACTIVE;
        } else if (parent != COND_INACTIVE) {
            const char *p = skip_space_ptr(rest, end);
            if (word_len == 2) {
                value = pp_eval_cond(p, (size_t)(end - p), macros);
            } else {
                const char *name = NULL;
                size_t name_len = 0;
                if (pp_read_ident(&p, end, &name, &name_len)) {
                    unsigned char state =
                        pp_macro_state(macros, name, name_len);
                    if (state == MACRO_UNKNOWN)
                        value = COND_UNKNOWN;
                    else
                        value = (word_len == 5 ?
                                 state == MACRO_DEFINED :
                                 state != MACRO_DEFINED) ?
                                COND_ACTIVE : COND_INACTIVE;
                } else {
                    value = COND_UNKNOWN;
                }
            }
            if (parent == COND_UNKNOWN && value == COND_ACTIVE)
                value = COND_UNKNOWN;
        }
        cond_push(conds, ncond, ignored, parent, value);
        return;
    }
    if (word_len == 4 && memcmp(word, "elif", 4) == 0) {
        if (*ignored == 0 && *ncond > 0) {
            CondFrame *f = &conds[*ncond - 1];
            if (f->parent == COND_INACTIVE || f->taken == 1) {
                f->active = COND_INACTIVE;
            } else {
                const char *p = skip_space_ptr(rest, end);
                unsigned char value =
                    pp_eval_cond(p, (size_t)(end - p), macros);
                if (f->parent == COND_UNKNOWN || f->taken == 2) {
                    f->active = value == COND_INACTIVE ?
                                COND_INACTIVE : COND_UNKNOWN;
                } else {
                    f->active = value;
                }
            }
            cond_update_taken(f);
        }
        return;
    }
    if (word_len == 4 && memcmp(word, "else", 4) == 0) {
        if (*ignored == 0 && *ncond > 0) {
            CondFrame *f = &conds[*ncond - 1];
            if (f->parent != COND_ACTIVE)
                f->active = f->parent;
            else if (f->taken == 1)
                f->active = COND_INACTIVE;
            else if (f->taken == 2)
                f->active = COND_UNKNOWN;
            else
                f->active = COND_ACTIVE;
            f->taken = 1;
        }
        return;
    }
    if (word_len == 5 && memcmp(word, "endif", 5) == 0) {
        if (*ignored > 0)
            (*ignored)--;
        else if (*ncond > 0)
            (*ncond)--;
        return;
    }
    if (parent == COND_INACTIVE)
        return;
    if (word_len == 6 && memcmp(word, "define", 6) == 0) {
        const char *p = skip_space_ptr(rest, end);
        const char *name = NULL;
        size_t name_len = 0;
        const char *value = NULL;
        size_t value_len = 0;
        bool function_like = false;

        if (!pp_read_ident(&p, end, &name, &name_len))
            return;
        function_like = p < end && *p == '(';
        if (!function_like) {
            p = skip_space_ptr(p, end);
            value = p;
            while (p < end) {
                if (p + 1 < end && p[0] == '/' && p[1] == '/') {
                    end = p;
                    break;
                }
                if (p + 1 < end && p[0] == '/' && p[1] == '*') {
                    end = p;
                    break;
                }
                p++;
            }
            while (end > value && isspace((unsigned char)end[-1]))
                end--;
            value_len = (size_t)(end - value);
        }
        if (parent == COND_UNKNOWN) {
            const LocalMacro *old =
                local_macro_find_const(macros, name, name_len);
            if (old && old->state == MACRO_DEFINED)
                local_macro_set(macros, name, name_len, NULL, 0,
                                MACRO_DEFINED);
            else
                local_macro_set(macros, name, name_len, NULL, 0,
                                MACRO_UNKNOWN);
            return;
        }
        local_macro_set(macros, name, name_len, value, value_len,
                        MACRO_DEFINED);
        return;
    }
    if (word_len == 5 && memcmp(word, "undef", 5) == 0) {
        const char *p = skip_space_ptr(rest, end);
        const char *name = NULL;
        size_t name_len = 0;

        if (!pp_read_ident(&p, end, &name, &name_len))
            return;
        if (parent == COND_UNKNOWN) {
            const LocalMacro *old =
                local_macro_find_const(macros, name, name_len);
            if (old && old->state == MACRO_UNDEFINED)
                local_macro_set(macros, name, name_len, NULL, 0,
                                MACRO_UNDEFINED);
            else
                local_macro_set(macros, name, name_len, NULL, 0,
                                MACRO_UNKNOWN);
            return;
        }
        local_macro_set(macros, name, name_len, NULL, 0, MACRO_UNDEFINED);
    }
}

typedef enum {
    FILE_MACRO_NONE = 0,
    FILE_MACRO_DEFINED,
    FILE_MACRO_UNDEFINED,
    FILE_MACRO_UNKNOWN
} FileMacroState;

static FileMacroState file_macro_state(Buffer *b, SyntaxCache *syn,
                                       int upto_line, const char *name,
                                       size_t len)
{
    FileMacroState result = FILE_MACRO_NONE;
    int line;

    for (line = 0; line <= upto_line; line++) {
        const char *word = NULL;
        const char *rest = NULL;
        const char *p;
        const char *end;
        const char *mname = NULL;
        size_t word_len = 0;
        size_t mlen = 0;

        if ((size_t)line >= syn->count)
            break;
        if (syn->cond && syn->cond[line] == COND_INACTIVE)
            continue;
        if (syn->states && syn->states[line])
            continue;
        if (!directive_parts(b, line, &word, &word_len, &rest))
            continue;
        if (!((word_len == 6 && memcmp(word, "define", 6) == 0) ||
              (word_len == 5 && memcmp(word, "undef", 5) == 0)))
            continue;
        p = rest;
        end = b->data + buf_line_content_end(b, line);
        p = skip_space_ptr(p, end);
        if (!pp_read_ident(&p, end, &mname, &mlen))
            continue;
        if (mlen != len || memcmp(mname, name, len) != 0)
            continue;
        if (syn->cond && syn->cond[line] == COND_UNKNOWN)
            result = FILE_MACRO_UNKNOWN;
        else
            result = word_len == 6 ?
                     FILE_MACRO_DEFINED : FILE_MACRO_UNDEFINED;
    }
    return result;
}

static unsigned char macro_state_at(Buffer *b, SyntaxCache *syn, int line,
                                    const char *name, size_t len)
{
    FileMacroState state = file_macro_state(b, syn, line - 1, name, len);

    if (state == FILE_MACRO_DEFINED)
        return MACRO_DEFINED;
    if (state == FILE_MACRO_UNDEFINED)
        return MACRO_UNDEFINED;
    if (state == FILE_MACRO_UNKNOWN)
        return MACRO_UNKNOWN;
    if (list_macro_lookup(&g_build_unknowns, name, len, NULL))
        return MACRO_UNKNOWN;
    if (list_macro_lookup(&g_build_undefs, name, len, NULL))
        return MACRO_UNDEFINED;
    if (list_macro_lookup(&g_build_defines, name, len, NULL))
        return MACRO_DEFINED;
    if (list_macro_lookup(&g_build_weak_defines, name, len, NULL))
        return MACRO_DEFINED;
    if (predef_lookup(name, len, NULL))
        return MACRO_DEFINED;
    if (strlist_contains_n(&g_project_macros, name, len))
        return MACRO_DEFINED;
    return MACRO_UNKNOWN;
}

static bool cond_syntax_word(const char *s, size_t len)
{
    return (len == 2 && memcmp(s, "if", 2) == 0) ||
           (len == 4 && memcmp(s, "elif", 4) == 0) ||
           (len == 5 && memcmp(s, "ifdef", 5) == 0) ||
           (len == 6 && memcmp(s, "ifndef", 6) == 0) ||
           (len == 7 && memcmp(s, "defined", 7) == 0);
}

static bool line_is_conditional(Buffer *b, int line)
{
    const char *word = NULL;
    const char *rest = NULL;
    size_t word_len = 0;

    if (!directive_parts(b, line, &word, &word_len, &rest))
        return false;
    return (word_len == 2 && memcmp(word, "if", 2) == 0) ||
           (word_len == 4 && memcmp(word, "elif", 4) == 0) ||
           (word_len == 5 && memcmp(word, "ifdef", 5) == 0) ||
           (word_len == 6 && memcmp(word, "ifndef", 6) == 0);
}

void syntax_init(SyntaxCache *syn)
{
    syn->states = NULL;
    syn->cond = NULL;
    syn->count = 0;
    syn->cap = 0;
    syn->rev = 0;
    syn->macro_rev = 0;
}

void syntax_free(SyntaxCache *syn)
{
    free(syn->states);
    free(syn->cond);
    syn->states = NULL;
    syn->cond = NULL;
    syn->count = 0;
    syn->cap = 0;
    syn->rev = 0;
    syn->macro_rev = 0;
}

static int scan_string(const char *s, int len, int i, char quote)
{
    i++;
    while (i < len) {
        if (s[i] == '\\') {
            i += 2;
            continue;
        }
        if (s[i] == quote)
        return i + 1;
        i++;
    }
    return len;
}

void syntax_ensure(SyntaxCache *syn, Buffer *b)
{
    size_t n = buf_line_count(b);
    size_t line;
    unsigned char state = 0;
    CondFrame conds[SYN_MAX_COND_DEPTH];
    int ncond = 0;
    int ignored = 0;
    LocalMacroList macros;
    char guard[128];
    size_t guard_len = 0;
    int guard_line = -1;

    if (syn->rev == b->rev && syn->count == n &&
        syn->macro_rev == g_macro_rev)
        return;
    if (syn->cap < n) {
        syn->cap = n + 16;
        syn->states = xrealloc(syn->states, syn->cap);
        syn->cond = xrealloc(syn->cond, syn->cap);
    }
    syn->count = n;
    memset(&macros, 0, sizeof(macros));
    include_guard_find(b, guard, sizeof(guard), &guard_line, &guard_len);

    for (line = 0; line < n; line++) {
        size_t start = buf_line_start(b, (int)line);
        size_t end = buf_line_content_end(b, (int)line);
        int i = (int)start;
        int lim = (int)end;
        unsigned char line_state = state;
        unsigned char cond_state = ncond > 0 ?
                                   conds[ncond - 1].active : COND_ACTIVE;

        syn->states[line] = state;
        syn->cond[line] = cond_state;

        while (i < lim) {
            char c = b->data[i];
            if (state) {
                if (c == '*' && i + 1 < lim && b->data[i + 1] == '/') {
                    state = 0;
                    i += 2;
                } else {
                    i++;
                }
            } else if (c == '/' && i + 1 < lim && b->data[i + 1] == '/')
            {
                break;
            } else if (c == '/' && i + 1 < lim && b->data[i + 1] == '*')
            {
                state = 1;
                i += 2;
            } else if (c == '"' || c == '\'')
            {
                i = scan_string(b->data, lim, i, c);
            } else {
                i++;
            }
        }
        if (line_state == 0)
            handle_conditional_line(b, (int)line, cond_state, conds, &ncond,
                                    &ignored, &macros,
                                    (int)line == guard_line);
    }
    syn->macro_rev = g_macro_rev;
    syn->rev = b->rev;
    local_macros_free(&macros);
}

static void emit_span(HlSpan *spans, int max, int *count,
int start, int end, HlKind kind)
{
    if (start >= end || *count >= max)
    return;
    /* Keep normal spans token-sized: the renderer later refines normal
    * identifiers into globals/locals, so it must see each identifier
    * separately rather than one merged run of whitespace + words. */
    if (kind != HL_NORMAL && *count > 0 &&
    spans[*count - 1].end == start &&
    spans[*count - 1].kind == kind)
    {
        spans[*count - 1].end = end;
        return;
    }
    spans[*count].start = start;
    spans[*count].end = end;
    spans[*count].kind = kind;
    (*count)++;
}

static bool operator_char(char c)
{
    return c && strchr("+-*/%=<>!&|^~?:", c) != NULL;
}

int syntax_line_spans(SyntaxCache *syn, Buffer *b, int line,
HlSpan *spans, int max_spans)
{
    size_t start;
    size_t end;
    int i;
    int lim;
    int count = 0;
    unsigned char state;
    bool preproc = false;
    bool cond = false;

    syntax_ensure(syn, b);
    if (line < 0 || (size_t)line >= buf_line_count(b))
    return 0;
    start = buf_line_start(b, line);
    end = buf_line_content_end(b, line);
    i = (int)start;
    lim = (int)end;
    state = (syn->states && (size_t)line < syn->count) ? syn->states[line] : 0;

    if (!state) {
        int p = i;
        while (p < lim && (b->data[p] == ' ' || b->data[p] == '\t'))
        p++;
        if (p < lim && b->data[p] == '#')
        preproc = true;
    }
    if (preproc)
        cond = line_is_conditional(b, line);
    if (!preproc && syn->cond && (size_t)line < syn->count &&
        syn->cond[line] == COND_INACTIVE) {
        int rel_end = (int)(end - start);
        if (rel_end > 0)
            emit_span(spans, max_spans, &count, 0, rel_end, HL_INACTIVE);
        return count;
    }

    while (i < lim) {
        char c = b->data[i];
        int begin = i;

        if (state) {
            while (i < lim) {
                if (b->data[i] == '*' && i + 1 < lim &&
                b->data[i + 1] == '/')
                {
                    i += 2;
                    state = 0;
                    break;
                }
                i++;
            }
            emit_span(spans, max_spans, &count, begin, i, HL_COMMENT);
            continue;
        }
        if (c == '/' && i + 1 < lim && b->data[i + 1] == '/') {
            emit_span(spans, max_spans, &count, i, lim, HL_COMMENT);
            break;
        }
        if (c == '/' && i + 1 < lim && b->data[i + 1] == '*') {
            state = 1;
            i += 2;
            while (i < lim) {
                if (b->data[i] == '*' && i + 1 < lim &&
                b->data[i + 1] == '/')
                {
                    i += 2;
                    state = 0;
                    break;
                }
                i++;
            }
            emit_span(spans, max_spans, &count, begin, i, HL_COMMENT);
            continue;
        }
        if (c == '"' || c == '\'') {
            i = scan_string(b->data, lim, i, c);
            emit_span(spans, max_spans, &count, begin, i, HL_STRING);
            continue;
        }
        if (isspace((unsigned char)c)) {
            while (i < lim && isspace((unsigned char)b->data[i]))
            i++;
            emit_span(spans, max_spans, &count, begin, i,
            preproc ? HL_PREPROC : HL_NORMAL);
            continue;
        }
        if (isalpha((unsigned char)c) || c == '_') {
            bool func = false;
            int p;
            i++;
            while (i < lim && (isalnum((unsigned char)b->data[i]) ||
            b->data[i] == '_'))
            i++;
            p = i;
            while (p < lim && (b->data[p] == ' ' || b->data[p] == '\t'))
            p++;
            func = p < lim && b->data[p] == '(';
            if (preproc) {
                HlKind kind = HL_PREPROC;
                if (cond &&
                    !cond_syntax_word(b->data + begin, (size_t)(i - begin)) &&
                    macro_state_at(b, syn, line, b->data + begin,
                                   (size_t)(i - begin)) == MACRO_UNDEFINED)
                    kind = HL_INACTIVE;
                emit_span(spans, max_spans, &count, begin, i, kind);
            } else if (is_keyword(b->data + begin, (size_t)(i - begin)))
            {
                emit_span(spans, max_spans, &count, begin, i, HL_KEYWORD);
            } else if (is_type(b->data + begin, (size_t)(i - begin)))
            {
                emit_span(spans, max_spans, &count, begin, i, HL_TYPE);
            } else if (func)
            {
                emit_span(spans, max_spans, &count, begin, i, HL_FUNC);
            } else {
                emit_span(spans, max_spans, &count, begin, i, HL_NORMAL);
            }
            continue;
        }
        if (isdigit((unsigned char)c)) {
            i++;
            while (i < lim && (isalnum((unsigned char)b->data[i]) ||
            b->data[i] == '.' || b->data[i] == '_' ||
            b->data[i] == '\''))
            i++;
            emit_span(spans, max_spans, &count, begin, i, HL_NUMBER);
            continue;
        }
        if (c == '#' && preproc) {
            i++;
            emit_span(spans, max_spans, &count, begin, i, HL_PREPROC);
            continue;
        }
        i++;
        emit_span(spans, max_spans, &count, begin, i,
        preproc ? HL_PREPROC
        : (operator_char(c) ? HL_OP : HL_NORMAL));
    }
    /* The renderer works in line-relative cells; callers should not need to
    * know the absolute file offset of the line. */
    {
        int k;
        for (k = 0; k < count; k++) {
            spans[k].start -= (int)start;
            spans[k].end -= (int)start;
        }
    }
    return count;
}
