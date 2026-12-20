#include "si.h"
#include "index.h"

#include <ctype.h>

typedef struct {
    int caller;
    int callee;
    int file_index;
    int line;
    int col;
    bool is_reference;
    bool is_indirect;
} CallEdge;

struct CallGraph {
    CallEdge *items;
    size_t count;
    size_t cap;
};

/* A call through a member of a global table, resolved after the file pass. */
typedef struct {
    int caller;
    int table;
    int file_index;
    int line;
    int col;
} IndirectCall;

/* A [ref] target registered in a table; sorted by caller for lookup. */
typedef struct {
    int caller;
    int callee;
} RefTarget;

static int cmp_ref_target(const void *a, const void *b)
{
    const RefTarget *x = a;
    const RefTarget *y = b;
    if (x->caller != y->caller)
        return x->caller < y->caller ? -1 : 1;
    if (x->callee != y->callee)
        return x->callee < y->callee ? -1 : 1;
    return 0;
}

static void callgraph_free(CallGraph *g);
static void callgraph_add(CallGraph *g, int caller, int callee, int fi,
int line, int col, bool is_reference, bool is_indirect);

/* ------------------------------------------------------------------ */
/* Lists                                                               */
/* ------------------------------------------------------------------ */

void intlist_init(IntList *l)
{
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

void intlist_free(IntList *l)
{
    free(l->items);
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

void intlist_clear(IntList *l)
{
    l->count = 0;
}

void intlist_push(IntList *l, int value)
{
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 32;
        l->items = xrealloc(l->items, l->cap * sizeof(*l->items));
    }
    l->items[l->count++] = value;
}

void loclist_init(LocationList *l)
{
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

void loclist_free(LocationList *l)
{
    size_t i;
    for (i = 0; i < l->count; i++)
    free(l->items[i].preview);
    free(l->items);
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

void loclist_clear(LocationList *l)
{
    size_t i;
    for (i = 0; i < l->count; i++)
    free(l->items[i].preview);
    l->count = 0;
}

void loclist_push_depth(LocationList *l, int file_index, int line, int col,
int depth, const char *preview)
{
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 32;
        l->items = xrealloc(l->items, l->cap * sizeof(*l->items));
    }
    l->items[l->count].file_index = file_index;
    l->items[l->count].line = line;
    l->items[l->count].col = col;
    l->items[l->count].depth = depth;
    l->items[l->count].preview = xstrdup(preview ? preview : "");
    l->count++;
}

void loclist_push(LocationList *l, int file_index, int line, int col,
const char *preview)
{
    loclist_push_depth(l, file_index, line, col, 0, preview);
}

/* ------------------------------------------------------------------ */
/* Lexer                                                               */
/* ------------------------------------------------------------------ */

typedef enum {
    TK_IDENT,
    TK_NUMBER,
    TK_STRING,
    TK_CHAR,
    TK_PREPROC,
    TK_PUNCT
} TokKind;

typedef struct {
    TokKind kind;
    int start;
    int len;
    int line;
    int col;
    int line_start;
} Tok;

typedef struct {
    const char *src;
    int len;
    Tok *toks;
    int count;
    int cap;
    int line;
    int line_start;
} Lexer;

static bool ident_start(unsigned char c)
{
    return isalpha(c) || c == '_' || c == '$';
}

static bool ident_char(unsigned char c)
{
    return isalnum(c) || c == '_' || c == '$';
}

static void lex_push(Lexer *lx, TokKind kind, int start, int end, int line,
int line_start)
{
    Tok *t;
    if (lx->count >= 2000000)
    return;
    if (lx->count == lx->cap) {
        lx->cap = lx->cap ? lx->cap * 2 : 1024;
        lx->toks = xrealloc(lx->toks, (size_t)lx->cap * sizeof(*lx->toks));
    }
    t = &lx->toks[lx->count++];
    t->kind = kind;
    t->start = start;
    t->len = end - start;
    t->line = line;
    t->col = start - line_start;
    t->line_start = line_start;
}

static void lex_skip_string(Lexer *lx, int *i, char quote)
{
    const char *s = lx->src;
    int n = lx->len;
    (*i)++;
    while (*i < n) {
        if (s[*i] == '\\') {
            int next = *i + 1;
            if (next < n && s[next] == '\r')
            next++;
            if (next < n && s[next] == '\n') {
                *i = next + 1;
                lx->line++;
                lx->line_start = *i;
            } else {
                (*i) += 2;
            }
            continue;
        }
        if (s[*i] == quote) {
            (*i)++;
            return;
        }
        if (s[*i] == '\n') {
            lx->line++;
            lx->line_start = *i + 1;
            /* A literal cannot span a newline without a backslash. */
            return;
        }
        (*i)++;
    }
}

static void lex_source(const char *src, int len, Lexer *lx)
{
    int i = 0;
    bool bol = true;

    memset(lx, 0, sizeof(*lx));
    lx->src = src;
    lx->len = len;
    lx->line = 1;
    lx->line_start = 0;

    while (i < len) {
        unsigned char c = (unsigned char)src[i];

        if (c == '\n') {
            i++;
            lx->line++;
            lx->line_start = i;
            bol = true;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            i++;
            continue;
        }
        if (c == '/' && i + 1 < len && src[i + 1] == '/') {
            while (i < len && src[i] != '\n')
            i++;
            bol = true;
            continue;
        }
        if (c == '/' && i + 1 < len && src[i + 1] == '*') {
            i += 2;
            while (i < len) {
                if (src[i] == '*' && i + 1 < len && src[i + 1] == '/') {
                    i += 2;
                    break;
                }
                if (src[i] == '\n') {
                    lx->line++;
                    lx->line_start = i + 1;
                }
                i++;
            }
            continue;
        }
        if (c == '#' && bol) {
            int start = i;
            int line = lx->line;
            int ls = lx->line_start;
            while (i < len) {
                if (src[i] == '\\') {
                    int next = i + 1;
                    if (next < len && src[next] == '\r')
                    next++;
                    if (next < len && src[next] == '\n') {
                        i = next + 1;
                        lx->line++;
                        lx->line_start = i;
                        continue;
                    }
                }
                if (src[i] == '\n')
                break;
                if (src[i] == '"' || src[i] == '\'') {
                    lex_skip_string(lx, &i, src[i]);
                    continue;
                }
                if (src[i] == '/' && i + 1 < len && src[i + 1] == '/') {
                    while (i < len && src[i] != '\n')
                    i++;
                    break;
                }
                if (src[i] == '/' && i + 1 < len && src[i + 1] == '*') {
                    int comment = i;
                    int j = i + 2;
                    int close = -1;
                    while (j + 1 < len) {
                        if (src[j] == '*' && src[j + 1] == '/') {
                            close = j;
                            break;
                        }
                        j++;
                    }
                    if (close < 0)
                    break;
                    /*
                    * A block comment may start in a directive and span
                    * several lines.  The directive itself ends at the
                    * newline inside the comment, so stop the preproc
                    * token before the opener and let the outer loop skip
                    * the comment (which keeps the line counter correct).
                    */
                    if (memchr(src + comment, '\n',
                    (size_t)(close - comment)) != NULL)
                    break;
                    i = close + 2;
                    continue;
                }
                i++;
            }
            lex_push(lx, TK_PREPROC, start, i, line, ls);
            bol = false;
            continue;
        }
        if (ident_start(c)) {
            int start = i;
            bol = false;
            i++;
            while (i < len && ident_char((unsigned char)src[i]))
            i++;
            lex_push(lx, TK_IDENT, start, i, lx->line, lx->line_start);
            continue;
        }
        if (isdigit(c)) {
            int start = i;
            bol = false;
            i++;
            while (i < len) {
                unsigned char d = (unsigned char)src[i];
                if (isalnum(d) || d == '.' || d == '_' || d == '\'')
                i++;
                else
                break;
            }
            lex_push(lx, TK_NUMBER, start, i, lx->line, lx->line_start);
            continue;
        }
        if (c == '"' || c == '\'') {
            int start = i;
            bol = false;
            lex_skip_string(lx, &i, (char)c);
            lex_push(lx, c == '"' ? TK_STRING : TK_CHAR, start, i, lx->line,
            lx->line_start);
            continue;
        }
        if (c == ':' && i + 1 < len && src[i + 1] == ':') {
            bol = false;
            lex_push(lx, TK_PUNCT, i, i + 2, lx->line, lx->line_start);
            i += 2;
            continue;
        }
        bol = false;
        lex_push(lx, TK_PUNCT, i, i + 1, lx->line, lx->line_start);
        i++;
    }
}

static void lex_free(Lexer *lx)
{
    free(lx->toks);
    lx->toks = NULL;
    lx->count = 0;
    lx->cap = 0;
}

/* ------------------------------------------------------------------ */
/* Parser helpers                                                      */
/* ------------------------------------------------------------------ */

#define SCOPE_BLOCK 100
#define SCOPE_EXTERN 101

typedef struct {
    Project *proj;
    int file_index;
    const char *src;
    int len;
    Tok *t;
    int n;
    int *match;       /* matching braces */
    int *depth;       /* brace depth before token */
    int *brace_scope; /* scope kind at '{' token, 0 if plain block */
    unsigned char *kr_decl; /* K&R parameter declaration token */
} Parser;

static bool tok_is(const Parser *ps, int i, char c)
{
    if (i < 0 || i >= ps->n)
    return false;
    return ps->t[i].kind == TK_PUNCT && ps->t[i].len == 1 &&
    ps->src[ps->t[i].start] == c;
}

static bool tok_kind(const Parser *ps, int i, TokKind k)
{
    return i >= 0 && i < ps->n && ps->t[i].kind == k;
}

static bool tok_text(const Parser *ps, int i, const char *text)
{
    size_t n = strlen(text);
    if (i < 0 || i >= ps->n)
    return false;
    return (size_t)ps->t[i].len == n &&
    memcmp(ps->src + ps->t[i].start, text, n) == 0;
}

static bool tok_ident(const Parser *ps, int i)
{
    return tok_kind(ps, i, TK_IDENT);
}

static bool rel_is_cpp(const char *rel);

static bool parser_is_cpp(const Parser *ps)
{
    if (!ps->proj || ps->file_index < 0 ||
    (size_t)ps->file_index >= ps->proj->file_count)
    return false;
    return rel_is_cpp(ps->proj->files[ps->file_index].rel);
}

static bool is_reserved_name(const Parser *ps, int i)
{
    static const char *const common[] = {
        "if", "else", "while", "for", "switch", "case", "do", "return",
        "sizeof", "alignof", "static_assert", "typeof", "__typeof__",
        "__attribute__", "__attribute", "__declspec", "alignas",
        "asm", "__asm__", "__asm", "_asm", "__volatile__", "__volatile",
        "void", "char", "short", "int", "long", "float", "double",
        "signed", "unsigned", "bool", "_Bool", "_Complex",
        "__aligned", "__aligned__", "__printf", "__printf__",
        "__scanf", "__scanf__", "__deprecated", "__section",
        "__packed", "__used", "__maybe_unused"
    };
    static const char *const cpp_only[] = {
        "decltype", "noexcept", "throw", "catch", "requires", "operator",
        "new", "delete", "and", "or", "not"
    };
    size_t k;
    for (k = 0; k < SI_ARRAY_LEN(common); k++) {
        if (tok_text(ps, i, common[k]))
        return true;
    }
    if (!parser_is_cpp(ps))
    return false;
    for (k = 0; k < SI_ARRAY_LEN(cpp_only); k++) {
        if (tok_text(ps, i, cpp_only[k]))
        return true;
    }
    return false;
}

static const char *kind_word(SymbolKind kind)
{
    switch (kind) {
        case SYM_FUNCTION:
        return "fn";
        case SYM_PROTOTYPE:
        return "proto";
        case SYM_STRUCT:
        return "struct";
        case SYM_UNION:
        return "union";
        case SYM_ENUM:
        return "enum";
        case SYM_CLASS:
        return "class";
        case SYM_NAMESPACE:
        return "namespace";
        case SYM_TYPEDEF:
        return "typedef";
        case SYM_MACRO:
        return "macro";
        case SYM_VARIABLE:
        return "var";
        case SYM_ENUMVAL:
        return "const";
        case SYM_MEMBER:
        return "member";
    }
    return "sym";
}

const char *symbol_kind_name(SymbolKind kind)
{
    switch (kind) {
        case SYM_FUNCTION:
        return "function";
        case SYM_PROTOTYPE:
        return "prototype";
        case SYM_STRUCT:
        return "struct";
        case SYM_UNION:
        return "union";
        case SYM_ENUM:
        return "enum";
        case SYM_CLASS:
        return "class";
        case SYM_NAMESPACE:
        return "namespace";
        case SYM_TYPEDEF:
        return "typedef";
        case SYM_MACRO:
        return "macro";
        case SYM_VARIABLE:
        return "variable";
        case SYM_ENUMVAL:
        return "enumerator";
        case SYM_MEMBER:
        return "struct member";
    }
    return "symbol";
}

const char *symbol_kind_short(SymbolKind kind)
{
    return kind_word(kind);
}

bool symbol_short_name(const char *signature, char *out, size_t out_size)
{
    const char *sig = signature ? signature : "";
    const char *paren = strchr(sig, '(');
    const char *name_end;
    const char *start;
    const char *q;

    if (!out || out_size == 0)
    return false;
    out[0] = '\0';
    if (!paren)
    paren = sig + strlen(sig);
    name_end = paren;
    while (name_end > sig && isspace((unsigned char)name_end[-1]))
    name_end--;
    start = name_end;
    while (start > sig &&
    (isalnum((unsigned char)start[-1]) || start[-1] == '_'))
    start--;
    if (start == name_end) {
        snprintf(out, out_size, "%s", sig);
        return out[0] != '\0';
    }
    if (start > sig && start[-1] == '~')
    start--;
    while (start > sig) {
        q = start;
        while (q > sig && isspace((unsigned char)q[-1]))
        q--;
        if (q - sig < 2 || q[-1] != ':' || q[-2] != ':')
        break;
        q -= 2;
        while (q > sig && isspace((unsigned char)q[-1]))
        q--;
        {
            const char *ident_end = q;
            while (q > sig &&
            (isalnum((unsigned char)q[-1]) || q[-1] == '_'))
            q--;
            if (q == ident_end)
            break;
        }
        if (q > sig && q[-1] == '~')
        q--;
        start = q;
    }
    {
        size_t n = (size_t)(name_end - start);
        if (n >= out_size)
        n = out_size - 1;
        memcpy(out, start, n);
        out[n] = '\0';
    }
    return out[0] != '\0';
}

static bool signature_qualifier(const char *signature, char *out,
size_t out_size)
{
    char full[256];
    const char *sep;
    size_t n;

    if (!out || out_size == 0)
    return false;
    out[0] = '\0';
    if (!symbol_short_name(signature, full, sizeof(full)))
    return false;
    sep = strrchr(full, ':');
    if (!sep || sep == full || sep[-1] != ':')
    return false;
    n = (size_t)(sep - 1 - full);
    if (n == 0)
    return false;
    if (n >= out_size)
    n = out_size - 1;
    memcpy(out, full, n);
    out[n] = '\0';
    return true;
}

static int add_symbol_raw(Parser *ps, SymbolKind kind, int name_tok,
const char *signature, int end_line)
{
    Symbol *s;

    if (name_tok < 0 || name_tok >= ps->n)
    return -1;
    if (ps->proj->sym_count >= SI_MAX_SYMBOLS)
    return -1;
    if (ps->proj->sym_count == ps->proj->sym_cap) {
        ps->proj->sym_cap = ps->proj->sym_cap ? ps->proj->sym_cap * 2 : 256;
        ps->proj->syms = xrealloc(ps->proj->syms,
        ps->proj->sym_cap * sizeof(*ps->proj->syms));
    }
    s = &ps->proj->syms[ps->proj->sym_count++];
    memset(s, 0, sizeof(*s));
    s->name = xstrndup(ps->src + ps->t[name_tok].start,
    (size_t)ps->t[name_tok].len);
    s->signature = xstrdup(signature && *signature ? signature : s->name);
    s->file_index = ps->file_index;
    s->line = ps->t[name_tok].line;
    s->col = ps->t[name_tok].col;
    s->end_line = end_line > 0 ? end_line : s->line;
    s->kind = kind;
    return (int)ps->proj->sym_count - 1;
}

static int add_symbol(Parser *ps, SymbolKind kind, int name_tok,
int sig_start, int sig_end, int end_line)
{
    Str sig;
    int i;
    char prev = '\0';
    int rc;

    if (name_tok < 0 || name_tok >= ps->n)
    return -1;

    str_init(&sig);
    if (sig_start < 0)
    sig_start = name_tok;
    if (sig_end < sig_start)
    sig_end = sig_start;
    for (i = sig_start; i <= sig_end && i < ps->n; i++) {
        const char *text = ps->src + ps->t[i].start;
        int len = ps->t[i].len;
        char first;
        bool need_space = false;
        if (len <= 0)
        continue;
        first = text[0];
        if (sig.len > 0) {
            bool prev_word = isalnum((unsigned char)prev) || prev == '_';
            bool cur_word = isalnum((unsigned char)first) || first == '_';
            if (prev == ',')
            need_space = true;
            else if (prev_word && cur_word)
            need_space = true;
            else if (prev == ')' && cur_word)
            need_space = true;
            else if ((first == '*' || first == '&') && prev_word)
            need_space = true;
            else if (first == '{' || first == '}' || first == ';')
            need_space = true;
        }
        if (need_space && sig.len + 1 < 200)
        str_putc(&sig, ' ');
        if (sig.len + (size_t)len > 190)
        len = (int)(190 - sig.len);
        if (len > 0)
        str_append(&sig, text, (size_t)len);
        if (sig.len >= 190)
        break;
        prev = text[len - 1];
    }
    if (sig.len == 0)
    str_putc(&sig, '?');
    rc = add_symbol_raw(ps, kind, name_tok, sig.data, end_line);
    str_free(&sig);
    return rc;
}

static int matching_brace(const Parser *ps, int open)
{
    if (open < 0 || open >= ps->n)
    return -1;
    return ps->match[open];
}

static int find_close_paren(const Parser *ps, int open)
{
    int depth = 0;
    int i;

    for (i = open; i >= 0 && i < ps->n; i++) {
        if (tok_is(ps, i, '('))
            depth++;
        else if (tok_is(ps, i, ')') && --depth == 0)
            return i;
    }
    return -1;
}

static int find_open_paren(const Parser *ps, int close)
{
    int depth = 0;
    int i;
    for (i = close; i >= 0; i--) {
        if (tok_is(ps, i, ')'))
        depth++;
        else if (tok_is(ps, i, '(')) {
            depth--;
            if (depth == 0)
            return i;
        }
    }
    return -1;
}

static bool is_scope_aggregate(int scope)
{
    return scope == SYM_STRUCT || scope == SYM_UNION || scope == SYM_CLASS ||
    scope == SYM_NAMESPACE;
}

/*
* Macro invocations are conventionally upper case.  A function name can be
* upper case too, so only use this to reject candidates in macro-like
* positions (no return type before them, or a chained macro after them).
*/
static bool tok_all_upper(const Parser *ps, int i)
{
    const char *s = ps->src + ps->t[i].start;
    int n = ps->t[i].len;
    bool letter = false;
    int k;

    for (k = 0; k < n; k++) {
        unsigned char c = (unsigned char)s[k];
        if (c >= 'a' && c <= 'z')
        return false;
        if (c >= 'A' && c <= 'Z')
        letter = true;
    }
    return letter;
}

static bool name_has_type_prefix(const Parser *ps, int name)
{
    if (name <= 0)
    return false;
    return !(tok_is(ps, name - 1, ';') || tok_is(ps, name - 1, '{') ||
             tok_is(ps, name - 1, '}') || tok_is(ps, name - 1, ':') ||
             tok_text(ps, name - 1, "::") ||
             tok_is(ps, name - 1, ')') || tok_is(ps, name - 1, ']') ||
             tok_kind(ps, name - 1, TK_PREPROC));
}

/*
 * Declaration specifiers and qualifiers may precede a mixed-case
 * return-type macro:
 *   static ElfW(Addr) obj_symbol_final_value(struct obj_file *f, ...)
 * The macro group is not at the start of the statement, but it is still
 * part of the return type when everything before it is a specifier.
 */
static bool declaration_specifier(const Parser *ps, int i)
{
    static const char *const specs[] = {
        "static", "extern", "const", "volatile", "inline", "register",
        "auto", "_Thread_local", "__thread", "signed", "unsigned", "long",
        "short", "struct", "union", "enum", "restrict", "__restrict",
        "__restrict__", "_Atomic", "__extension__", "__inline", "__inline__"
    };
    size_t k;

    for (k = 0; k < SI_ARRAY_LEN(specs); k++) {
        if (tok_text(ps, i, specs[k]))
            return true;
    }
    return false;
}

static bool signature_type_token(const Parser *ps, int i);

static bool declaration_prefix_boundary(const Parser *ps, int i)
{
    while (i >= 0 && declaration_specifier(ps, i))
        i--;
    return i < 0 || tok_is(ps, i, ';') || tok_is(ps, i, '}') ||
           tok_is(ps, i, '{') || tok_is(ps, i, ':') ||
           tok_kind(ps, i, TK_PREPROC);
}

static bool tok_double_underscore(const Parser *ps, int i)
{
    return i >= 0 && i < ps->n && ps->t[i].len >= 2 &&
           ps->src[ps->t[i].start] == '_' &&
           ps->src[ps->t[i].start + 1] == '_';
}

/*
 * Sparse annotations sit between the return type and the name:
 *   static void __acquires(agg_queue) f(...)
 * The declaration boundary is before the type words, not immediately
 * before the group.  Relax the boundary only for annotation-style (__)
 * names: without that restriction `int g(int x) attr(1) {}` would treat
 * g's parameter list as a return-type macro and index attr as a function.
 */
static bool declaration_prefix_after_type_boundary(const Parser *ps, int i)
{
    while (i >= 0 &&
           (declaration_specifier(ps, i) || signature_type_token(ps, i)))
        i--;
    return i < 0 || tok_is(ps, i, ';') || tok_is(ps, i, '}') ||
           tok_is(ps, i, '{') || tok_is(ps, i, ':') ||
           tok_kind(ps, i, TK_PREPROC);
}

static void parse_macro(Parser *ps, int idx)
{
    const char *s = ps->src;
    int i = ps->t[idx].start + 1;
    int end = ps->t[idx].start + ps->t[idx].len;
    int name_start;
    int name_end;
    Str sig;
    char prev = '\0';

    while (i < end && (s[i] == ' ' || s[i] == '\t'))
    i++;
    if (i + 6 > end || memcmp(s + i, "define", 6) != 0)
    return;
    i += 6;
    if (i < end && ident_char((unsigned char)s[i]))
    return;
    while (i < end && (s[i] == ' ' || s[i] == '\t'))
    i++;
    if (i >= end || !ident_start((unsigned char)s[i]))
    return;
    name_start = i;
    while (i < end && ident_char((unsigned char)s[i]))
    i++;
    name_end = i;

    str_init(&sig);
    for (i = ps->t[idx].start; i < end; i++) {
        if (s[i] == '\\') {
            int next = i + 1;
            if (next < end && s[next] == '\r')
            next++;
            if (next < end && s[next] == '\n') {
                i = next;
                continue;
            }
        }
        if (isspace((unsigned char)s[i])) {
            if (sig.len > 0 && sig.data[sig.len - 1] != ' ')
            str_putc(&sig, ' ');
            continue;
        }
        str_putc(&sig, s[i]);
        if (sig.len >= 180)
        break;
        prev = s[i];
    }
    (void)prev;
    while (sig.len > 0 && sig.data[sig.len - 1] == ' ')
    sig.data[--sig.len] = '\0';

    if (ps->proj->sym_count >= SI_MAX_SYMBOLS) {
        str_free(&sig);
        return;
    }
    if (ps->proj->sym_count == ps->proj->sym_cap) {
        ps->proj->sym_cap = ps->proj->sym_cap ? ps->proj->sym_cap * 2 : 256;
        ps->proj->syms = xrealloc(ps->proj->syms,
        ps->proj->sym_cap * sizeof(*ps->proj->syms));
    }
    {
        Symbol *sym = &ps->proj->syms[ps->proj->sym_count++];
        int line = ps->t[idx].line;
        int col = ps->t[idx].col + (name_start - ps->t[idx].start);
        memset(sym, 0, sizeof(*sym));
        sym->name = xstrndup(s + name_start, (size_t)(name_end - name_start));
        sym->signature = sig.data ? sig.data : xstrdup(sym->name);
        sym->file_index = ps->file_index;
        sym->line = line;
        sym->col = col;
        sym->end_line = line;
        sym->kind = SYM_MACRO;
    }
}

static void parse_enum_values(Parser *ps, int open, int close)
{
    int i = open + 1;
    bool expect = true;
    int paren = 0;
    int brack = 0;

    while (i < close) {
        if (expect && tok_ident(ps, i)) {
            add_symbol(ps, SYM_ENUMVAL, i, i, i, ps->t[i].line);
            expect = false;
            i++;
            continue;
        }
        if (tok_is(ps, i, '('))
        paren++;
        else if (tok_is(ps, i, ')') && paren > 0)
        paren--;
        else if (tok_is(ps, i, '['))
        brack++;
        else if (tok_is(ps, i, ']') && brack > 0)
        brack--;
        else if (tok_is(ps, i, ',') && paren == 0 && brack == 0) {
            expect = true;
            i++;
            continue;
        } else if (tok_is(ps, i, '=') && paren == 0 && brack == 0)
        {
            /* Skip the initializer expression. */
            i++;
            while (i < close) {
                if (tok_is(ps, i, '('))
                paren++;
                else if (tok_is(ps, i, ')') && paren > 0)
                paren--;
                else if (tok_is(ps, i, '['))
                brack++;
                else if (tok_is(ps, i, ']') && brack > 0)
                brack--;
                else if (tok_is(ps, i, ',') && paren == 0 && brack == 0)
                break;
                i++;
            }
            continue;
        }
        i++;
    }
}

static void parse_members(Parser *ps, int open, int close);

static void parse_aggregates(Parser *ps)
{
    int i;
    for (i = 0; i < ps->n; i++) {
        SymbolKind kind;
        int j;
        int name = -1;
        int open = -1;
        int close;

        if (!tok_ident(ps, i))
        continue;
        if (tok_text(ps, i, "struct"))
        kind = SYM_STRUCT;
        else if (tok_text(ps, i, "union"))
        kind = SYM_UNION;
        else if (tok_text(ps, i, "enum"))
        kind = SYM_ENUM;
        else if (tok_text(ps, i, "class"))
        kind = SYM_CLASS;
        else if (tok_text(ps, i, "namespace")) {
            kind = SYM_NAMESPACE;
        } else if (tok_text(ps, i, "extern") && i + 2 < ps->n &&
        tok_kind(ps, i + 1, TK_STRING) &&
        ps->t[i + 1].len == 3 &&
        memcmp(ps->src + ps->t[i + 1].start, "\"C\"", 3) == 0 &&
        tok_is(ps, i + 2, '{'))
        {
            ps->brace_scope[i + 2] = SCOPE_EXTERN;
            continue;
        } else {
            continue;
        }

        if (kind == SYM_NAMESPACE) {
            j = i + 1;
            if (tok_ident(ps, j))
            name = j++;
            while (j < ps->n && !tok_is(ps, j, '{') &&
            !tok_is(ps, j, ';') && !tok_is(ps, j, '='))
            j++;
            if (j < ps->n && tok_is(ps, j, '{'))
            open = j;
        } else {
            j = i + 1;
            if (kind == SYM_ENUM && (tok_text(ps, j, "class") ||
            tok_text(ps, j, "struct")))
            j++;
            if (tok_ident(ps, j) && !tok_text(ps, j, "final"))
            name = j++;
            while (j < ps->n && !tok_is(ps, j, '{') &&
            !tok_is(ps, j, ';') && !tok_is(ps, j, '=') &&
            !tok_is(ps, j, ')') && !tok_is(ps, j, '}'))
            {
                j++;
            }
            if (j < ps->n && tok_is(ps, j, '{'))
            open = j;
        }
        if (open < 0)
        continue;
        close = matching_brace(ps, open);
        if (close < 0)
        continue;
        ps->brace_scope[open] = (int)kind;
        if (name >= 0) {
            int sig_start = i;
            int sig_end = name;
            if (kind == SYM_NAMESPACE)
            sig_end = name;
            add_symbol(ps, kind, name, sig_start, sig_end,
            ps->t[close].line);
        }
        if (kind == SYM_ENUM)
        parse_enum_values(ps, open, close);
        else
        parse_members(ps, open, close);
    }
}

static void parse_typedefs(Parser *ps)
{
    int i;
    for (i = 0; i < ps->n; i++) {
        int j;
        int semi = -1;
        int depth;
        int alias = -1;
        int first = -1;
        bool is_typedef = tok_text(ps, i, "typedef");
        bool is_using = tok_text(ps, i, "using");

        if (!is_typedef && !is_using)
        continue;
        depth = ps->depth[i];
        for (j = i + 1; j < ps->n; j++) {
            if (tok_is(ps, j, '{'))
            depth++;
            else if (tok_is(ps, j, '}'))
            depth--;
            else if (tok_is(ps, j, ';') && depth == ps->depth[i]) {
                semi = j;
                break;
            }
        }
        if (semi < 0)
        continue;

        if (is_using) {
            /* using Alias = Type; (skip using namespace / using Base::name) */
            if (!tok_ident(ps, i + 1) || i + 2 >= ps->n ||
            !tok_is(ps, i + 2, '='))
            continue;
            add_symbol(ps, SYM_TYPEDEF, i + 1, i, semi - 1,
            ps->t[semi].line);
            continue;
        }

        /* Function pointer typedef: typedef int (*cb)(int);
         * A calling-convention macro may sit before the star:
         * typedef int (CALLBACK *cb)(int); */
        for (j = i + 1; j + 2 < semi; j++) {
            int star;
            int name;
            int after;
            if (ps->depth[j] != depth)
                continue;
            if (!tok_is(ps, j, '('))
                continue;
            star = j + 1;
            if (tok_ident(ps, star) && tok_is(ps, star + 1, '*'))
                star++;
            if (!tok_is(ps, star, '*') || !tok_ident(ps, star + 1))
                continue;
            name = star + 1;
            after = star + 2;
            if (tok_is(ps, after, '[')) {
                int brackets = 1;
                after++;
                while (after < semi && brackets > 0) {
                    if (tok_is(ps, after, '['))
                        brackets++;
                    else if (tok_is(ps, after, ']'))
                        brackets--;
                    after++;
                }
            }
            if (!tok_is(ps, after, ')'))
                continue;
            after++;
            if (tok_ident(ps, after) && tok_is(ps, after + 1, '('))
                after++; /* parameter-list macro such as OF(...) */
            if (!tok_is(ps, after, '('))
                continue;
            alias = name;
            break;
        }
        /* Parenthesized function type: typedef int (fn)(void); */
        if (alias < 0) {
            for (j = i + 1; j + 3 < semi; j++) {
                if (ps->depth[j] != depth)
                    continue;
                if (tok_is(ps, j, '(') && tok_ident(ps, j + 1) &&
                tok_is(ps, j + 2, ')') && tok_is(ps, j + 3, '('))
                {
                    alias = j + 1;
                    break;
                }
            }
        }
        /* Direct function type: typedef int fn(void); */
        if (alias < 0) {
            for (j = i + 1; j < semi; j++) {
                int prev;
                if (ps->depth[j] != depth)
                    continue;
                if (!tok_is(ps, j, '('))
                    continue;
                prev = j - 1;
                while (prev > i && (tok_is(ps, prev, '*') ||
                tok_is(ps, prev, '&')))
                prev--;
                if (tok_ident(ps, prev) &&
                !signature_type_token(ps, prev) &&
                !tok_text(ps, prev, "struct") &&
                !tok_text(ps, prev, "union") &&
                !tok_text(ps, prev, "enum") &&
                !tok_text(ps, prev, "class"))
                    alias = prev;
                break;
            }
        }
        if (alias < 0) {
            for (j = semi - 1; j > i; j--) {
                if (tok_ident(ps, j)) {
                    alias = j;
                    break;
                }
            }
        }
        if (alias < 0)
        continue;
        first = i;
        add_symbol(ps, SYM_TYPEDEF, alias, first, semi - 1, ps->t[semi].line);
    }
}

static bool signature_type_token(const Parser *ps, int i)
{
    static const char *const words[] = {
        "const", "volatile", "restrict", "__restrict", "__restrict__",
        "static", "extern", "register", "inline", "__inline", "__inline__",
        "auto", "signed", "unsigned", "short", "long", "int", "char",
        "float", "double", "void", "bool", "_Bool", "_Complex",
        "struct", "union", "enum", "class", "typename",
        "size_t", "ssize_t", "ptrdiff_t", "wchar_t"
    };
    size_t k;

    for (k = 0; k < SI_ARRAY_LEN(words); k++) {
        if (tok_text(ps, i, words[k]))
            return true;
    }
    return false;
}

static bool preproc_is(const Parser *ps, int i, const char *word);

static bool signature_prefix(Parser *ps, int name, bool in_aggregate,
int *start_out)
{
    int i = name - 1;
    bool has_prefix = false;
    bool seen_equal = false;
    int steps = 0;

    if (i >= 0 && tok_is(ps, i, ']'))
    return false;
    while (i >= 0 && steps < 60) {
        if (tok_is(ps, i, ';') || tok_is(ps, i, '{') || tok_is(ps, i, '}'))
        break;
        if (tok_kind(ps, i, TK_PREPROC)) {
            /*
             * Conditional calling-convention qualifiers split the return
             * type and the name:
             *   void **
             *   #ifdef __BORLANDC__
             *   __stdcall
             *   #else
             *   __cdecl
             *   #endif
             *   OPENSSL_Applink(void)
             * Skip conditional directives while scanning the prefix.
             */
            if (preproc_is(ps, i, "if") || preproc_is(ps, i, "ifdef") ||
                preproc_is(ps, i, "ifndef") || preproc_is(ps, i, "else") ||
                preproc_is(ps, i, "elif") || preproc_is(ps, i, "endif")) {
                i--;
                steps++;
                continue;
            }
            break;
        }
        if (tok_is(ps, i, ')')) {
            /*
            * Return-type macros wrap the type in a call:
            *   U14API(short) U14TypeOf1401(short hand)
            *   DLLEXPORT(int) foo(void)
            * Skip the balanced argument list and keep scanning; the
            * identifier before it is part of the declaration prefix.
            */
            int depth = 0;
            int j = i;
            for (; j >= 0; j--) {
                if (tok_is(ps, j, ')'))
                depth++;
                else if (tok_is(ps, j, '(') && --depth == 0)
                break;
            }
            if (j <= 0 || !tok_ident(ps, j - 1))
            return false;
            /*
             * Lower-case groups in this position are usually a preceding
             * declarator or an attribute:
             *   static int foo(void) __releases(lock)
             * A return-type macro is conventionally upper case
             * (U14API(short), DEMO_API(int)), but real headers also use
             * lower-case annotations at the start of a declaration:
             *   __apicdebuginit(void) print_APIC_field(int base)
             * Accept the group when its name starts a statement and it is
             * immediately followed by the candidate name; otherwise treat
             * it as an attribute and keep the signature after it.
             */
            if (!tok_all_upper(ps, j - 1)) {
                bool at_boundary = j <= 1 ||
                    declaration_prefix_boundary(ps, j - 2);
                /*
                 * `static void __acquires(lock) f(...)`: the sparse
                 * annotation follows the return type, so the statement
                 * boundary lies before the type words.  Restrict the
                 * relaxed form to __ names; otherwise a preceding
                 * lowercase function's parameter list would look like a
                 * return-type macro.
                 */
                if (!at_boundary && i == name - 1 &&
                    tok_double_underscore(ps, j - 1))
                    at_boundary =
                        declaration_prefix_after_type_boundary(ps, j - 2);
                if (!at_boundary || i != name - 1)
                    break;
            }
            /*
             * A macro statement without a trailing ';' can precede a
             * declaration:
             *   libc_hidden_def(herror)
             *   const char *hstrerror(int err)
             * The group is not a return-type macro when a type token
             * follows it; start the signature after the group instead of
             * swallowing the group and the real declaration.
             */
            if (i + 1 < ps->n && tok_ident(ps, i + 1) &&
                signature_type_token(ps, i + 1))
                break;
            has_prefix = true;
            steps += i - j + 1;
            i = j - 2;
            continue;
        }
        if (tok_is(ps, i, '='))
        seen_equal = true;
        if (tok_text(ps, i, "namespace"))
            return false;
        if (tok_is(ps, i, '>')) {
            /*
             * Skip a complete template parameter list instead of
             * scanning its default arguments.  Those defaults contain
             * '=' and template-id qualifiers:
             *   template<class T = int>
             *   template<class T, class R = typename Pick<T>::type>
             * Treating the '=' as an initializer rejected the real
             * function declaration.
             */
            int depth = 0;
            int j = i;
            for (; j >= 0; j--) {
                if (tok_is(ps, j, '>'))
                    depth++;
                else if (tok_is(ps, j, '<') && --depth == 0)
                    break;
            }
            if (j > 0 && tok_text(ps, j - 1, "template")) {
                has_prefix = true;
                steps += i - j + 3;
                i = j - 2;
                continue;
            }
        }
        if (tok_text(ps, i, "::")) {
            /*
             * The lexer keeps '::' as one token.  It is a scope
             * qualifier, not the start of a bit-field or label; keep the
             * qualified name in the signature and continue to the
             * enclosing prefix.
             */
            if (i > 1 && tok_is(ps, i - 1, '>')) {
                /*
                 * A template-qualified definition puts a template
                 * argument list before the scope token:
                 *   template<class T>
                 *   void Box<T>::
                 *   clear() { ... }
                 * Step over the balanced argument list so the prefix
                 * scan reaches the return type instead of stopping at
                 * '>'.
                 */
                int depth = 0;
                int j = i - 1;
                for (; j >= 0; j--) {
                    if (tok_is(ps, j, '>'))
                        depth++;
                    else if (tok_is(ps, j, '<') && --depth == 0)
                        break;
                }
                if (j < 0)
                    break;
                has_prefix = true;
                steps += i - j + 1;
                i = j - 1;
                continue;
            }
            if (i > 0 && tok_ident(ps, i - 1)) {
                i -= 2;
                has_prefix = true;
                steps += 2;
                continue;
            }
            break;
        }
        if (tok_is(ps, i, ':')) {
            break;
        }
        if (tok_ident(ps, i) || tok_is(ps, i, '*') || tok_is(ps, i, '&') ||
        tok_is(ps, i, '~') || tok_is(ps, i, '<') || tok_is(ps, i, '>'))
        {
            has_prefix = true;
        }
        i--;
        steps++;
    }
    *start_out = i + 1;
    /*
     * Skipping a conditional directive while scanning backwards must not
     * pull a preceding "#endif" into the signature:
     *   #endif
     *   static int foo(void)
     * Start after the directive run instead.
     */
    while (*start_out < name && tok_kind(ps, *start_out, TK_PREPROC))
        (*start_out)++;
    if (seen_equal)
    return false;
    if (!has_prefix && !in_aggregate)
    return false;
    return true;
}

static bool preproc_is(const Parser *ps, int i, const char *word);
static bool preproc_condition_zero(const Parser *ps, int i);
static bool starts_function_declarator(const Parser *ps, int open);

static bool starts_new_declaration(const Parser *ps, int i)
{
    static const char *const words[] = {
        "void", "char", "short", "int", "long", "float", "double",
        "signed", "unsigned", "bool", "_Bool", "_Complex",
        "struct", "union", "enum", "class", "typename",
        "static", "extern", "register", "inline", "auto",
        "size_t", "ssize_t", "ptrdiff_t", "wchar_t"
    };
    size_t k;

    for (k = 0; k < SI_ARRAY_LEN(words); k++) {
        if (tok_text(ps, i, words[k]))
            return true;
    }
    return false;
}

static bool followed_by_declaration(const Parser *ps, int start)
{
    int i;

    if (start >= ps->n || !starts_new_declaration(ps, start))
        return false;
    for (i = start + 1; i < ps->n && i < start + 180; i++) {
        if (tok_is(ps, i, '('))
            return true;
        if (tok_is(ps, i, ';') || tok_is(ps, i, '{') ||
            tok_is(ps, i, '}') || tok_is(ps, i, '='))
            return false;
    }
    return false;
}

/*
 * A macro invocation at file scope may be followed by the real
 * declaration:
 *   IMPLEMENT_LHASH_COMP_FN(engine_pile_cmp, const ENGINE_PILE *)
 *   static int int_table_check(ENGINE_TABLE **t, int create)
 *   IF_DESKTOP(long long) int FAST_FUNC bz_write(...)
 * The macro's parenthesis is not a function parameter list.  Recognize a
 * declaration prefix after the parenthesis (type tokens, an upper-case
 * annotation macro, then "name(") and reject the macro candidate.
 *
 * A real K&R definition puts parameter declarations after its parameter
 * list instead:
 *   int foo(a)
 *   int a;
 *   { ... }
 * Those declarations end in ';' before the body and are not matched.
 */
/*
 * A K&R definition puts its parameter declarations between the
 * parameter list and the body:
 *   int foo(a)
 *   int a;
 *   { ... }
 * When an identifier after the parameter list is followed by ';', the
 * declaration may end in such a body.  A '(' before the '{' means the
 * semicolon ended a prototype or a macro prefix instead.
 */
/*
 * Annotation macros follow a declarator: `void (*done) __P((void *));`,
 * `int f(...) __THROW;`.  A name that merely starts with `__` and follows
 * a type is a new function declarator (`__strtol(...)`), not an annotation.
 */
static bool annotation_after_declarator(const Parser *ps, int name)
{
    const char *nm;
    int nl;

    if (name <= 0)
        return false;
    if (!tok_is(ps, name - 1, ')') && !tok_is(ps, name - 1, ']'))
        return false;
    nm = ps->src + ps->t[name].start;
    nl = ps->t[name].len;
    return tok_all_upper(ps, name) ||
           (nl >= 2 && nm[0] == '_' && nm[1] == '_');
}

static bool body_follows_semicolon(const Parser *ps, int semi)
{
    int j = semi + 1;
    int steps = 0;
    bool type_definition = false;

    while (j >= 0 && j < ps->n && steps < 80) {
        if (tok_kind(ps, j, TK_PREPROC)) {
            j++;
            steps++;
            continue;
        }
        if (tok_is(ps, j, '{'))
            return !type_definition;
        if (tok_is(ps, j, '(')) {
            /*
             * K&R parameter declarations may contain a function pointer
             * wrapped in an annotation macro:
             *   int (*done) __P((void *));
             * Skip the balanced group.  A new function declarator before
             * the body means the semicolon ended a prototype or a macro
             * prefix instead.
             */
            if (starts_function_declarator(ps, j) &&
                !annotation_after_declarator(ps, j - 1))
                return false;
            {
                int close = find_close_paren(ps, j);
                if (close > j) {
                    j = close + 1;
                    steps += 2;
                    continue;
                }
            }
            return false;
        }
        if (tok_is(ps, j, '}') || tok_is(ps, j, '='))
            return false;
        if (tok_text(ps, j, "struct") || tok_text(ps, j, "union") ||
            tok_text(ps, j, "enum") || tok_text(ps, j, "typedef"))
            type_definition = true;
        if (tok_is(ps, j, ';'))
            type_definition = false;
        j++;
        steps++;
    }
    return false;
}

/*
 * A K&R parameter declaration may continue past an array declarator or a
 * function pointer and end at a later ';':
 *   void f(hash, other)
 *   unsigned char hash[], *other;
 *   { ... }
 * Find the declaration's terminator, skipping balanced groups, then check
 * whether a body follows.  Without a body the candidate is a normal
 * prototype followed by a prefixed declarator.
 */
static bool kr_declaration_has_body(const Parser *ps, int start)
{
    int j = start;
    int steps = 0;

    while (j >= 0 && j < ps->n && steps < 120) {
        if (tok_kind(ps, j, TK_PREPROC)) {
            j++;
            steps++;
            continue;
        }
        if (tok_is(ps, j, '(')) {
            int close;
            if (starts_function_declarator(ps, j) &&
                !annotation_after_declarator(ps, j - 1))
                return false;   /* a new function declarator follows */
            close = find_close_paren(ps, j);
            if (close <= j)
                return false;
            j = close + 1;
            steps += 2;
            continue;
        }
        if (tok_is(ps, j, '[')) {
            int depth = 0;
            while (j < ps->n && steps < 120) {
                if (tok_is(ps, j, '[')) {
                    depth++;
                } else if (tok_is(ps, j, ']')) {
                    depth--;
                    if (depth == 0) {
                        j++;
                        steps++;
                        break;
                    }
                }
                j++;
                steps++;
            }
            continue;
        }
        if (tok_is(ps, j, ';'))
            return body_follows_semicolon(ps, j);
        if (tok_is(ps, j, '{') || tok_is(ps, j, '}') ||
            tok_is(ps, j, '='))
            return false;
        j++;
        steps++;
    }
    return false;
}

static bool prefixed_declarator_after(const Parser *ps, int close,
                                      bool has_prefix)
{
    static const char *const attrs[] = {
        "__attribute", "__attribute__", "__declspec",
        "alignas", "_Alignas", "asm", "__asm__", "__asm"
    };
    int j = close + 1;
    bool saw_type = false;
    bool saw_star = false;
    int steps = 0;

    while (j >= 0 && j < ps->n && steps < 60) {
        size_t k;
        bool attr = false;

        if (tok_kind(ps, j, TK_PREPROC)) {
            /*
             * Alternative branch headers are handled by the conditional
             * body scan.  Do not treat a declaration in the #else branch
             * as the return type of the first branch's header.
             */
            if (preproc_is(ps, j, "else") || preproc_is(ps, j, "elif"))
                return false;
            j++;
            steps++;
            continue;
        }
        /*
         * Member-function suffix qualifiers may follow the parameter
         * list: "size_type max_size() const throw() { ... }".  They
         * belong to the current declarator, not to a following
         * declaration; without this, "throw(" looked like the start of
         * a prefixed declarator and the real member was rejected.
         */
        {
            static const char *const suffix[] = {
                "const", "volatile", "throw", "noexcept",
                "override", "final", "mutable"
            };
            bool is_suffix = false;

            for (k = 0; k < SI_ARRAY_LEN(suffix); k++) {
                if (tok_text(ps, j, suffix[k])) {
                    is_suffix = true;
                    break;
                }
            }
            if (is_suffix) {
                j++;
                steps++;
                continue;
            }
        }
        for (k = 0; k < SI_ARRAY_LEN(attrs); k++) {
            if (tok_text(ps, j, attrs[k])) {
                attr = true;
                break;
            }
        }
        if (attr) {
            if (j + 1 < ps->n && tok_is(ps, j + 1, '(') &&
                ps->match[j + 1] > 0) {
                j = ps->match[j + 1] + 1;
                steps += 2;
            } else {
                j++;
                steps++;
            }
            continue;
        }
        if (signature_type_token(ps, j)) {
            saw_type = true;
            j++;
            steps++;
            continue;
        }
        if (tok_is(ps, j, '*') || tok_is(ps, j, '&')) {
            saw_star = true;
            j++;
            steps++;
            continue;
        }
        if (tok_ident(ps, j)) {
            /*
             * A mixed-case return-type macro is followed by the real
             * declarator:
             *   static ElfW(Addr) obj_symbol_final_value(...)
             * Reject the macro candidate instead of treating the real
             * parameter list as a K&R body.  Uppercase and "__" names
             * are usually attributes after a genuine declarator.
             */
            const char *nm = ps->src + ps->t[j].start;
            int nl = ps->t[j].len;
            bool annotation = tok_all_upper(ps, j) ||
                (nl >= 2 && nm[0] == '_' && nm[1] == '_');
            if (j + 1 < ps->n && tok_is(ps, j + 1, '(')) {
                /*
                 * An annotation macro may carry arguments after the
                 * declarator:
                 *   extern int f(...) __nonnull ((1, 2));
                 * Skip its argument list and keep looking for the ';'.
                 */
                int close_paren = annotation ?
                    find_close_paren(ps, j + 1) : -1;
                if (close_paren > j + 1) {
                    j = close_paren + 1;
                    steps += 2;
                    continue;
                }
                /*
                 * Any other identifier followed by a parameter list is
                 * a new declarator.  The candidate was a macro
                 * invocation before a real declaration:
                 *   IMPLEMENT_LHASH_COMP_FN(...)
                 *   static int table_check(...)
                 *   STACK_OF(X509) *foo(...)
                 */
                return true;
            }
            if (j + 1 < ps->n &&
                (tok_is(ps, j + 1, ';') || tok_is(ps, j + 1, '['))) {
                if (annotation) {
                    j++;
                    steps++;
                    continue;
                }
                /*
                 * A trailing annotation macro belongs to the current
                 * declarator, while a typed declarator after a macro
                 * invocation starts a new declaration:
                 *   extern int inet_addr(...) __THROW;
                 *   gchar *g_strdup(...) internal_function;
                 *   int table_check(...) new_table[4];
                 */
                if ((tok_is(ps, j + 1, ';') ||
                     tok_is(ps, j + 1, '[')) &&
                    kr_declaration_has_body(ps, j + 1))
                    return false;   /* K&R parameter declaration */
                /*
                 * Without a return type the identifier is a declarator
                 * after a type macro (DemoElfW(Word) field;), not a
                 * trailing annotation on a function.
                 */
                return saw_type || saw_star || !has_prefix;
            }
            if (annotation) {
                /*
                 * A type macro in a K&R parameter declaration is
                 * followed by the parameter name:
                 *   MD4Init(MDp)
                 *   MD_CTX *MDp;
                 *   { ... }
                 * Do not scan past it: the declaration belongs to the
                 * candidate, not to a following declarator.
                 */
                if (j + 1 < ps->n &&
                    (tok_is(ps, j + 1, '*') || tok_is(ps, j + 1, '&') ||
                     tok_is(ps, j + 1, '{') || tok_is(ps, j + 1, '}')))
                    return false;
                j++;
                steps++;
                continue;
            }
            return false;
        }
        return false;
    }
    return false;
}

static bool starts_function_declarator(const Parser *ps, int open)
{
    int prev = open - 1;

    if (!tok_ident(ps, prev) || signature_type_token(ps, prev))
        return false;
    /* An array dimension such as arr[SIZE(x)] is not a declarator. */
    if (prev > 0 && tok_is(ps, prev - 1, '['))
        return false;
    return true;
}

static bool preceded_by_attribute(const Parser *ps, int name)
{
    static const char *const attrs[] = {
        "__attribute", "__attribute__", "__declspec",
        "alignas", "_Alignas"
    };
    int close = name - 1;
    int open;
    size_t k;

    if (close < 0 || !tok_is(ps, close, ')'))
        return false;
    open = find_open_paren(ps, close);
    if (open <= 0)
        return false;
    for (k = 0; k < SI_ARRAY_LEN(attrs); k++) {
        if (tok_text(ps, open - 1, attrs[k]))
            return true;
    }
    return false;
}

static void parse_functions(Parser *ps)
{
    int *scope_stack = xmalloc((size_t)(ps->n + 1) * sizeof(*scope_stack));
    int cond_paren[64];
    bool cond_zero[64];
    bool cond_had_else[64];
    int cond_top = -1;
    int top = -1;
    int paren_depth = 0;
    int i;
    bool in_typedef = false;
    int typedef_depth = 0;
    int ctor_init_until = -1;

    for (i = 0; i < ps->n; i++) {
        int open;
        int close;
        int name;
        int sig_name;
        bool paren_declarator = false;
        int k;
        int depth_paren = 0;
        int depth_brack = 0;
        bool def = false;
        bool proto = false;
        bool seen_colon = false;
        int body = -1;
        bool in_aggregate;
        bool in_extern;
        int sig_start;
        int end_line;

        /*
         * Take the scope from the global brace pass instead of replaying
         * conditional branches here.  A '#if' branch may close a brace the
         * '#else' branch leaves open, so a private stack drifts one level
         * and hides every later declaration at file scope.  ps->depth[] has
         * already resolved those branches.
         */
        top = tok_is(ps, i, '{') ? ps->depth[i] : ps->depth[i] - 1;

        if (tok_is(ps, i, '(')) {
            paren_depth++;
            continue;
        }
        if (!in_typedef && tok_text(ps, i, "typedef")) {
            in_typedef = true;
            typedef_depth = ps->depth[i];
        }
        if (in_typedef && tok_is(ps, i, ';') &&
        ps->depth[i] <= typedef_depth)
        in_typedef = false;
        if (preproc_is(ps, i, "if") || preproc_is(ps, i, "ifdef") ||
        preproc_is(ps, i, "ifndef"))
        {
            if (cond_top + 1 < (int)SI_ARRAY_LEN(cond_paren)) {
                cond_top++;
                cond_paren[cond_top] = paren_depth;
                cond_zero[cond_top] = preproc_condition_zero(ps, i);
                cond_had_else[cond_top] = false;
            }
            continue;
        }
        if (preproc_is(ps, i, "else") || preproc_is(ps, i, "elif")) {
            if (cond_top >= 0) {
                /*
                 * A parenthesis opened in the previous branch does not
                 * carry over: conditionals sometimes split an 'if (' so
                 * each branch has its own opening and shares the closing
                 * ')'.  Restore the depth saved at '#if' before scanning
                 * the alternative branch.
                 */
                paren_depth = cond_paren[cond_top];
                cond_had_else[cond_top] = true;
            }
            continue;
        }
        if (preproc_is(ps, i, "endif")) {
            if (cond_top >= 0) {
                /*
                * '#if 0' is inactive: parentheses opened inside the branch
                * cannot continue past '#endif'.
                */
                if (cond_zero[cond_top] && !cond_had_else[cond_top])
                    paren_depth = cond_paren[cond_top];
                cond_top--;
            }
            continue;
        }
        if (tok_is(ps, i, '{')) {
            int scope = ps->brace_scope[i];
            scope_stack[top] = scope ? scope : SCOPE_BLOCK;
            continue;
        }
        if (tok_is(ps, i, '}')) {
            /*
             * A stray quote in invalid source (for example an intentionally
             * multi-line usage string) can leave '(' without its matching
             * ')' at the lexer level.  Parentheses never legitimately cross
             * a closing brace, so recover here instead of treating every
             * later function's parameter list as nested.
             */
            paren_depth = 0;
            continue;
        }
        if (!tok_is(ps, i, ')'))
        continue;
        if (paren_depth == 0)
        continue;
        paren_depth--;
        /* Member initializers in a C++ constructor are not functions. */
        if (i < ctor_init_until)
        continue;
        /*
         * Only the outermost parameter list can declare a function.  A
         * candidate nested inside a multi-line macro invocation such as
         *   DECLARE_EVENT_CLASS(x,
         *       TP_fast_assign(
         *           if (cond) memcpy(dst, src, n);
         *       ))
         * is code in a macro argument, not a prototype.  Its closing
         * parenthesis is at depth >= 2.
         */
        /*
         * A function may return a pointer to a function (or array):
         *   int (*name(void))(int);
         * The named parameter list is nested in the declarator group,
         * but it is still the function's parameter list.  A normal
         * nested parameter list has no ')' + '(' after it.
         */
        if (paren_depth != 0) {
            int group_open = find_open_paren(ps, i);
            bool returns_pointer =
                paren_depth == 1 && group_open > 2 &&
                tok_ident(ps, group_open - 1) &&
                (tok_is(ps, group_open - 2, '*') ||
                 tok_is(ps, group_open - 2, '&')) &&
                tok_is(ps, group_open - 3, '(') &&
                i + 2 < ps->n && tok_is(ps, i + 1, ')') &&
                (tok_is(ps, i + 2, '(') || tok_is(ps, i + 2, '['));
            if (!returns_pointer)
                continue;
        }

        in_aggregate = top >= 0 && is_scope_aggregate(scope_stack[top]);
        in_extern = top >= 0 && scope_stack[top] == SCOPE_EXTERN;
        if (top >= 0 && !in_aggregate && !in_extern)
        continue;
        if (top < 0 && ps->depth[i] != 0)
        continue;

        open = find_open_paren(ps, i);
        if (open <= 0)
        continue;
        name = open - 1;
        /*
         * Portable prototypes wrap parameters in an upper-case macro:
         *   extern voidp malloc OF((uInt size));
         *   extern int hcreate __P ((size_t nel));
         * The real function name precedes the macro.  Require the doubled
         * parenthesis so a normal call argument list is not mistaken for
         * a declarator wrapper.
         */
        if (tok_all_upper(ps, name) && tok_ident(ps, name) &&
            name > 0 && tok_ident(ps, name - 1) &&
            open + 1 < ps->n && tok_is(ps, open + 1, '(') &&
            !is_reserved_name(ps, name - 1))
            name--;
        sig_name = name;
        /*
         * A parenthesized declarator name keeps a function-like macro from
         * expanding:
         *   gboolean
         *   (g_once_init_enter) (volatile void *location)
         * The inner identifier is the real function name; the parameter
         * list that follows the group belongs to it.
         */
        if (open + 2 == i && tok_ident(ps, open + 1) &&
            i + 1 < ps->n && tok_is(ps, i + 1, '(') &&
            find_close_paren(ps, i + 1) > i + 1) {
            int real_open = i + 1;
            int real_close = find_close_paren(ps, real_open);
            sig_name = name;
            name = open + 1;
            i = real_close;
            open = real_open;
            paren_declarator = true;
        }
        if (!tok_ident(ps, name) || is_reserved_name(ps, name))
        continue;
        /*
        * Attribute macros contain calls such as
        * __attribute__((aligned(16))).  Their arguments are not function
        * declarations; a real function name is not directly preceded by
        * '(' (a parenthesized declarator is rejected below because its
        * group is followed by another parameter list).
        */
        if (!paren_declarator && name > 0 && tok_is(ps, name - 1, '('))
        continue;
        /*
         * A call used as an array dimension or initializer is not a
         * function declaration.  The same pattern appears in class
         * member initializers and in macro arguments such as
         * DEFINE(name, offsetof(struct X, field)).  Reject those
         * candidates before they become bogus prototypes.
         */
        if (name > 0) {
            if (tok_is(ps, name - 1, '=') || tok_is(ps, name - 1, ',') ||
                tok_is(ps, name - 1, '[') || tok_is(ps, name - 1, '.') ||
                tok_is(ps, name - 1, '?'))
                continue;
            if (tok_is(ps, name - 1, '>') && name > 1 &&
                tok_is(ps, name - 2, '-'))
                continue;
        }
        if (i + 1 < ps->n && tok_is(ps, i + 1, ']'))
            continue;
        /* A typedef can declare a function type or a function pointer, but
        * never a function body.  Its name(s) belong to the typedef parser. */
        if (in_typedef)
        continue;
        if (prefixed_declarator_after(ps, i,
                                      name_has_type_prefix(ps, name)))
        continue;

        {
            /*
             * A conditional may put alternative function headers before a
             * shared body:
             *   #ifdef L_atexit
             *   int atexit(...)
             *   #else
             *   int old_atexit(...);
             *   int old_atexit(...)
             *   #endif
             *   { ... }
             * Tokens in the alternative branch do not end the first
             * candidate's declaration.  Skip that branch so the first
             * definition owns the shared body.
             */
            bool cond_skip = false;
            int cond_level = 0;

            for (k = i + 1; k < ps->n && k < i + 180; k++) {
                if (tok_kind(ps, k, TK_PREPROC)) {
                    if (preproc_is(ps, k, "if") ||
                        preproc_is(ps, k, "ifdef") ||
                        preproc_is(ps, k, "ifndef")) {
                        if (cond_skip)
                            cond_level++;
                    } else if (preproc_is(ps, k, "else") ||
                               preproc_is(ps, k, "elif")) {
                        if (!cond_skip) {
                            cond_skip = true;
                            cond_level = 0;
                        } else if (cond_level > 0) {
                            cond_level--;
                        } else {
                            cond_skip = false;
                        }
                    } else if (preproc_is(ps, k, "endif")) {
                        if (cond_skip) {
                            if (cond_level > 0) {
                                cond_level--;
                            } else {
                                int nxt = k + 1;
                                cond_skip = false;
                                while (nxt < ps->n &&
                                       tok_kind(ps, nxt, TK_PREPROC))
                                    nxt++;
                                if (nxt < ps->n && tok_is(ps, nxt, '{')) {
                                    def = true;
                                    body = nxt;
                                } else if (nxt < ps->n) {
                                    /*
                                     * Conditional attributes may sit
                                     * between a parameter list and its
                                     * semicolon:
                                     *   extern void f(void)
                                     *   #ifdef X
                                     *       attr("...")
                                     *   #else
                                     *       other("...")
                                     *   #endif
                                     *   ;
                                     * Keep scanning for the terminator.
                                     */
                                    int d = 0;
                                    for (; nxt < ps->n && nxt < k + 60;
                                         nxt++) {
                                        if (tok_is(ps, nxt, '(')) {
                                            d++;
                                        } else if (tok_is(ps, nxt, ')')) {
                                            if (d > 0)
                                                d--;
                                        } else if (d == 0 &&
                                                   tok_is(ps, nxt, ';')) {
                                            proto = true;
                                            break;
                                        } else if (d == 0 &&
                                                   tok_is(ps, nxt, '{')) {
                                            def = true;
                                            body = nxt;
                                            break;
                                        } else if (d == 0 &&
                                                   (tok_is(ps, nxt, '=') ||
                                                    tok_is(ps, nxt, '}'))) {
                                            break;
                                        }
                                    }
                                }
                                break;
                            }
                        }
                    }
                    continue;
                }
                if (cond_skip)
                    continue;
                if (tok_is(ps, k, '(')) {
                    depth_paren++;
                } else if (tok_is(ps, k, ')'))
                {
                    if (depth_paren > 0)
                        depth_paren--;
                } else if (tok_is(ps, k, '['))
                {
                    depth_brack++;
                } else if (tok_is(ps, k, ']'))
                {
                    if (depth_brack > 0)
                        depth_brack--;
                } else if (depth_paren == 0 && depth_brack == 0)
                {
                    if (tok_is(ps, k, '{')) {
                        def = true;
                        body = k;
                        break;
                    }
                    if (tok_is(ps, k, ';')) {
                        proto = true;
                        break;
                    }
                    /*
                     * name(...) = initializer is a macro declaring an object,
                     * not a function declaration.  Treating it as a prototype
                     * creates a bogus symbol (e.g. DEFINE_PCI_DEVICE_TABLE).
                     */
                    if (tok_is(ps, k, '='))
                        break;
                    if (tok_is(ps, k, ':')) {
                        seen_colon = true;
                    } else if (tok_is(ps, k, ',') && !seen_colon)
                    {
                        /*
                         * A K&R parameter declaration may declare several
                         * parameters at once:
                         *   static void f(a, b)
                         *   char *a, *b;
                         *   { ... }
                         * The top-level comma belongs to that declaration,
                         * not to a second declarator of the candidate.
                         */
                        if (!(top < 0 && ps->depth[i] == 0 &&
                              name_has_type_prefix(ps, name) &&
                              kr_declaration_has_body(ps, k)))
                            break;
                    } else if (tok_is(ps, k, '}'))
                    {
                        break;
                    }
                }
            }
        }
        if (!def && !proto)
        continue;
        /*
         * K&R definitions put the parameter declarations between the
         * parameter list and the body:
         *   void func(a, b)
         *   int a;
         *   int b;
         *   { ... }
         * The first ';' found by the forward scan is a declaration, not the
         * end of a prototype.  If the next code token opens a body, treat
         * the declaration sequence as part of a function definition.
         */
        if (proto && top < 0 && ps->depth[i] == 0) {
            int nxt = k + 1;
            while (nxt < ps->n) {
                if (tok_kind(ps, nxt, TK_PREPROC)) {
                    nxt++;
                    continue;
                }
                /*
                 * A new declarator has its own parameter list or
                 * initializer; a struct body contains a '{' too.
                 */
                if (tok_is(ps, nxt, '(')) {
                    /*
                     * K&R parameter declarations may contain a function
                     * pointer, whose parentheses are not a new function
                     * declarator:
                     *   int foo(cb, x)
                     *   int (*cb)(int);
                     *   int x;
                     *   { ... }
                     * An annotation macro may wrap the parameter list:
                     *   void (*done) __P((void *));
                     * Skip the macro's balanced argument list instead of
                     * treating it as the next declarator.
                     */
                    if (starts_function_declarator(ps, nxt) &&
                        !annotation_after_declarator(ps, nxt - 1))
                        break;
                    {
                        int close = find_close_paren(ps, nxt);
                        if (close > nxt) {
                            nxt = close + 1;
                            continue;
                        }
                    }
                }
                if (tok_is(ps, nxt, '=') || tok_is(ps, nxt, '}'))
                    break;
                if (tok_is(ps, nxt, '{')) {
                    /*
                     * A K&R body starts after the last parameter
                     * declaration.  A struct/union/enum body follows a
                     * tag, not a ';', and must not be mistaken for it.
                     */
                    int prev = nxt - 1;
                    while (prev > 0 && tok_kind(ps, prev, TK_PREPROC))
                        prev--;
                    if (tok_is(ps, prev, ';')) {
                        proto = false;
                        def = true;
                        body = nxt;
                    }
                    break;
                }
                nxt++;
            }
        }
        {
            bool have_sig;
            sig_start = name;
            have_sig = signature_prefix(ps, sig_name, in_aggregate,
                                        &sig_start);
            /*
             * The return type of a parenthesized declarator may be a
             * single typedef name:
             *   gboolean
             *   (g_once_init_enter) (volatile void *location)
             * signature_prefix() scans before that name and would stop at
             * the previous function's closing brace.  The name itself is
             * the return type, so keep it as the signature start.
             */
            if (!have_sig && paren_declarator) {
                sig_start = sig_name;
                have_sig = true;
            }
            /*
             * Old K&R code omits the return type:
             *   main()
             *   { ... }
             * A body at file scope makes the candidate a definition even
             * without a return-type prefix.
             */
            if (!have_sig) {
                bool plain_definition =
                    def && top < 0 && ps->depth[i] == 0 &&
                    (name == 0 || tok_is(ps, name - 1, ';') ||
                     tok_is(ps, name - 1, '}') ||
                     tok_is(ps, name - 1, ':') ||
                     tok_text(ps, name - 1, "::") ||
                     tok_kind(ps, name - 1, TK_PREPROC));
                /*
                 * Reject a file-scope macro statement whose closing ')'
                 * is followed by another declaration and then a body:
                 *   libc_hidden_def(herror)
                 *   const char *hstrerror(int err) { ... }
                 * The forward scan sees that body, but the macro call is
                 * not a K&R function definition.
                 */
                if (plain_definition) {
                    int m = i + 1;
                    for (; m < body; m++) {
                        if (tok_is(ps, m, '(')) {
                            plain_definition = false;
                            break;
                        }
                    }
                }
                /*
                 * An attribute on its own line may precede an untyped
                 * implicit-int definition:
                 *   __attribute ((always_inline))
                 *   open_dir_stream (struct data *d) { ... }
                 */
                if (!plain_definition &&
                    preceded_by_attribute(ps, sig_name))
                    plain_definition = true;
                if (!plain_definition)
                    continue;
            }
        }

        close = i;
        /*
         * Doxygen-only prototypes such as
         *   void *tevent_req_data(struct tevent_req *req, #type);
         * use '#' inside the parameter list.  They are not real C, and
         * indexing them creates bogus call targets for the same-named
         * macro.  Reject the whole candidate.
         */
        for (k = open; k <= close; k++) {
            if (tok_is(ps, k, '#'))
            break;
        }
        if (k <= close)
        continue;
        /*
         * An annotation macro before a real declaration can look like a
         * function:
         *   static __printf(3, 4)
         *   void _ldm_printk(...) { ... }
         * The candidate's ')' is followed by the return type of the next
         * declaration, so it is not the function name.
         */
        if (!def && followed_by_declaration(ps, i + 1))
        continue;
        /*
         * An upper-case macro invocation at the start of a declaration is
         * a type or annotation, not a function name:
         *   DECLARE_STACK_OF(X509)
         *   STACK_OF(X509) *foo(void)
         * A real upper-case function name normally has a return type
         * before it, so keep those.
         */
        if (tok_all_upper(ps, name) && !name_has_type_prefix(ps, name))
        continue;
        /*
         * OF((args)) is an annotation macro around a parameter list, not a
         * function.  A real parameter list does not start with '('.
         */
        if (tok_all_upper(ps, name) && open + 1 < ps->n &&
            tok_is(ps, open + 1, '('))
        continue;
        /*
         * A type macro used as a return type is followed by '*' or '&'
         * and then the real declarator:
         *   STACK_OF(X509) *TS_REQ_get_exts(...)
         * The macro name is not the function.
         */
        if (i + 1 < ps->n &&
            (tok_is(ps, i + 1, '*') || tok_is(ps, i + 1, '&')))
        continue;
        /*
         * Chained macro invocations and leading type macros put another
         * identifier right after the parameter list:
         *   DECLARE_STACK_OF(X) DECLARE_ASN1_SET_OF(X)
         *   TYPE_MACRO(X) real_name(...)
         * Only upper-case candidates are rejected: mixed-case functions
         * can legitimately be followed by a trailing annotation macro.
         */
        if (tok_all_upper(ps, name) && i + 1 < ps->n &&
            tok_ident(ps, i + 1)) {
            const char *nt = ps->src + ps->t[i + 1].start;
            int nl = ps->t[i + 1].len;
            int j = i + 2;
            bool qualifier =
                (nl == 5 && memcmp(nt, "const", 5) == 0) ||
                (nl == 8 && memcmp(nt, "volatile", 8) == 0) ||
                (nl == 8 && memcmp(nt, "noexcept", 8) == 0) ||
                (nl == 8 && memcmp(nt, "override", 8) == 0) ||
                (nl == 5 && memcmp(nt, "final", 5) == 0) ||
                (nl == 5 && memcmp(nt, "throw", 5) == 0) ||
                (nl == 8 && memcmp(nt, "requires", 8) == 0) ||
                (nl >= 2 && nt[0] == '_' && nt[1] == '_');
            if (!qualifier) {
                if (j < ps->n &&
                    (tok_is(ps, j, '(') || tok_is(ps, j, '*') ||
                     tok_is(ps, j, '&') || tok_is(ps, j, ';') ||
                     tok_is(ps, j, '[') || tok_is(ps, j, '=') ||
                     tok_is(ps, j, ',')))
                    continue;
                if (tok_text(ps, i + 1, "typedef") ||
                    tok_text(ps, i + 1, "struct") ||
                    tok_text(ps, i + 1, "union") ||
                    tok_text(ps, i + 1, "enum") ||
                    tok_text(ps, i + 1, "class") ||
                    tok_text(ps, i + 1, "namespace") ||
                    tok_text(ps, i + 1, "template") ||
                    tok_text(ps, i + 1, "extern") ||
                    tok_text(ps, i + 1, "static"))
                    continue;
            }
        }
        /*
        * A function-pointer declarator such as
        *   size_t (*save)(int);
        *   enum PixelFormat (*get_format)(...);
        * has its real name inside the declarator group.  The identifier
        * before the first '(' is a type name, not a function.  The actual
        * parameter list or array dimensions follow the group, so a '(' or
        * '[' after the closing ')' means this candidate is a type or
        * declarator, not the function name.
        */
        if (i + 1 < ps->n && (tok_is(ps, i + 1, '(') ||
        tok_is(ps, i + 1, '[')))
        continue;
        if (def && body >= 0) {
            int body_close = matching_brace(ps, body);
            if (body_close < 0) {
                /*
                 * A conditional that wraps only the opening brace leaves
                 * the first branch's brace unmatched:
                 *   #if MULTI
                 *   int cli_main(...) {
                 *   #else
                 *   int main(...) {
                 *   #endif
                 *       ...
                 *   }
                 * Both definitions share the body selected by the last
                 * branch.  Use the next alternative brace's match so the
                 * first definition gets a real body range.
                 */
                int alt = body + 1;
                while (alt < ps->n) {
                    if (tok_kind(ps, alt, TK_PREPROC)) {
                        alt++;
                        continue;
                    }
                    if (tok_is(ps, alt, '{')) {
                        int alt_close = matching_brace(ps, alt);
                        if (alt_close > alt) {
                            body_close = alt_close;
                            break;
                        }
                    } else if (tok_is(ps, alt, '}') ||
                               tok_is(ps, alt, ';')) {
                        break;
                    }
                    alt++;
                }
            }
            if (body_close >= 0)
            end_line = ps->t[body_close].line;
            else
            end_line = ps->t[body].line;
        } else {
            end_line = ps->t[close].line;
        }
        /*
         * A constructor's parameter list is followed by ':' and member
         * initializers:
         *   PartInfo(): Enabled(false) {}
         * Only the constructor itself is a function; skip candidates in
         * the initializer list until its body.
         */
        if (def && body >= 0 && i + 1 < ps->n &&
            tok_is(ps, i + 1, ':'))
            ctor_init_until = body;
        /*
         * K&R parameter declarations sit between the parameter list and the
         * body.  They declare the function's parameters, not file-scope
         * variables, so parse_variables() must not index them globally:
         *   static void f(a, b)
         *   char *a, *b;
         *   int count;
         *   { ... }
         * Mark the whole gap; annotations and conditional alternatives in
         * it are declarations without file-scope objects as well.
         */
        if (def && body > i + 1)
            memset(ps->kr_decl + i + 1, 1, (size_t)(body - i - 1));
        add_symbol(ps, def ? SYM_FUNCTION : SYM_PROTOTYPE, name, sig_start,
        close, end_line);
    }
    free(scope_stack);
}

static int first_top_level_equal(const Parser *ps, int start, int end)
{
    int i;
    int paren = 0;
    int brack = 0;
    int brace = 0;

    for (i = start; i < end; i++) {
        if (tok_is(ps, i, '('))
        paren++;
        else if (tok_is(ps, i, ')') && paren > 0)
        paren--;
        else if (tok_is(ps, i, '['))
        brack++;
        else if (tok_is(ps, i, ']') && brack > 0)
        brack--;
        else if (tok_is(ps, i, '{'))
        brace++;
        else if (tok_is(ps, i, '}') && brace > 0)
        brace--;
        else if (tok_is(ps, i, '=') && paren == 0 && brack == 0 &&
        brace == 0)
        return i;
    }
    return -1;
}

static int first_top_level_comma(const Parser *ps, int start, int end)
{
    int i;
    int paren = 0;
    int brack = 0;
    int brace = 0;

    for (i = start; i < end; i++) {
        if (tok_is(ps, i, '('))
        paren++;
        else if (tok_is(ps, i, ')') && paren > 0)
        paren--;
        else if (tok_is(ps, i, '['))
        brack++;
        else if (tok_is(ps, i, ']') && brack > 0)
        brack--;
        else if (tok_is(ps, i, '{'))
        brace++;
        else if (tok_is(ps, i, '}') && brace > 0)
        brace--;
        else if (tok_is(ps, i, ',') && paren == 0 && brack == 0 &&
        brace == 0)
        return i;
    }
    return -1;
}

static bool has_call_before_equal(const Parser *ps, int start, int end)
{
    int eq = first_top_level_equal(ps, start, end);
    int stop = eq >= 0 ? eq : end;
    int i;
    int brace = 0;

    /*
    * A top-level '=' makes this a declaration.  Parentheses before the '='
    * are then declarator syntax (a function pointer such as
    * int (*fp)(void) = handler) or attribute macros, not a bare call.
    */
    if (eq >= 0)
    return false;
    for (i = start; i < stop; i++) {
        if (tok_is(ps, i, '{')) {
            brace++;
        } else if (tok_is(ps, i, '}') && brace > 0)
        {
            brace--;
        } else if (brace == 0 && tok_is(ps, i, '('))
        {
            return true;
        }
    }
    return false;
}

static int last_ident_before(const Parser *ps, int start, int end)
{
    int i = end - 1;

    while (i >= start && !tok_ident(ps, i))
    i--;
    return i >= start ? i : -1;
}

static bool type_suffix_token(const Parser *ps, int i)
{
    return tok_is(ps, i, '*') || tok_is(ps, i, '&') ||
    tok_text(ps, i, "const") || tok_text(ps, i, "volatile") ||
    tok_text(ps, i, "restrict") || tok_text(ps, i, "_Atomic") ||
    tok_text(ps, i, "__restrict") || tok_text(ps, i, "__restrict__");
}

static void sig_append_range(Parser *ps, Str *sig, int start, int end)
{
    int i;

    for (i = start; i <= end && i < ps->n; i++) {
        int len;
        if (i < 0 || ps->t[i].len <= 0 || sig->len >= 190)
        continue;
        if (sig->len > 0)
        str_putc(sig, ' ');
        len = ps->t[i].len;
        if (sig->len + (size_t)len > 190)
        len = (int)(190 - sig->len);
        if (len > 0)
        str_append(sig, ps->src + ps->t[i].start, (size_t)len);
    }
}

static int declarator_signature_end(Parser *ps, int name, int end)
{
    int q = name + 1;

    while (q < end && tok_is(ps, q, '[')) {
        int depth = 1;
        q++;
        while (q < end && depth > 0) {
            if (tok_is(ps, q, '['))
            depth++;
            else if (tok_is(ps, q, ']'))
            depth--;
            q++;
        }
    }
    return q - 1;
}

/*
* Find the identifier declared by a function-pointer declarator in the
* range [seg, limit):  ( * name )( ... )  or  ( * name [N] )( ... ).
* The parentheses make the last identifier before '=' the parameter type,
* not the variable, so callers need this helper.  fp_open receives the
* index of the opening '(' that starts the declarator, or -1.
*/
static int function_pointer_name(const Parser *ps, int seg, int limit,
int *fp_open)
{
    int i;
    int paren = 0;
    if (fp_open)
    *fp_open = -1;
    for (i = seg; i < limit; i++) {
        int name;
        int q;
        int depth;
        if (tok_is(ps, i, ')')) {
            if (paren > 0)
            paren--;
            continue;
        }
        if (!tok_is(ps, i, '('))
        continue;
        if (paren > 0 || i + 1 >= limit || !tok_is(ps, i + 1, '*')) {
            paren++;
            continue;
        }
        paren++;
        q = i + 1;
        q++;
        while (q < limit && (tok_text(ps, q, "const") ||
        tok_text(ps, q, "volatile") ||
        tok_text(ps, q, "restrict") ||
        tok_text(ps, q, "__restrict") ||
        tok_text(ps, q, "__restrict__")))
        q++;
        if (q >= limit || !tok_ident(ps, q) || is_reserved_name(ps, q))
        continue;
        name = q;
        depth = 1;
        for (q = name + 1; q < limit && depth > 0; q++) {
            if (tok_is(ps, q, '('))
            depth++;
            else if (tok_is(ps, q, ')'))
            depth--;
        }
        if (depth == 0) {
            if (fp_open)
            *fp_open = i;
            return name;
        }
    }
    return -1;
}

/*
* Name of an ordinary (non function-pointer) declarator in [seg, limit).
* Trailing attribute macros are not part of the name:
*   static const char table[] ALIGN1 = ...
*   static int counters[] __attribute__((aligned(16))) = ...
* The last identifier alone would be ALIGN1 or aligned, so walk back over
* the attribute suffix and then over a '[...]' array declarator.
*/
/*
 * Kernel code often puts a section/init annotation macro after the
 * declarator:
 *   static struct rtnl_link_ops link_ops __read_mostly = { ... };
 *   struct alpha_machine_vector alcor_mv __initmv = { ... };
 * The macro is not the variable.  Skip only known annotations: a broad
 * "identifier starts with __" rule would rename real variables such as
 * __gss_krb5_... to their type name.
 */
static bool trailing_annotation(const Parser *ps, int i)
{
    static const char *const names[] = {
        "__read_mostly", "__write_mostly", "__ro_after_init", "__ro_mostly",
        "__initmv", "__initdata", "__initconst", "__init", "__exit",
        "__devinit", "__devexit", "__cpuinit", "__meminit",
        "__devinitdata", "__devexitdata", "__cpuinitdata", "__meminitdata",
        "__devinitconst", "__devexitconst", "__cpuinitconst",
        "__meminitconst", "__initdata_refok", "__initconst_refok",
        "__exitdata", "__refdata", "__refconst", "__latent_entropy",
        "__visible", "__used", "__unused", "__weak", "__packed",
        "__aligned", "__section", "__maybe_unused", "__must_check",
        "__deprecated", "__designated_init", "__randomize_layout",
        "__no_randomize_layout", "__nonstring", "__counted_by",
        "__guarded_by", "__pt_guarded_by", "__sized_by",
        "__cacheline_aligned", "____cacheline_aligned",
        "__cacheline_aligned_in_smp", "____cacheline_aligned_in_smp",
        "__nocfi", "__no_sanitize_address", "__no_sanitize_thread",
        "__no_kcsan", "__no_instrument_function", "__flatten"
    };
    size_t k;

    if (!tok_ident(ps, i))
        return false;
    for (k = 0; k < SI_ARRAY_LEN(names); k++) {
        if (tok_text(ps, i, names[k]))
            return true;
    }
    return false;
}

static int variable_declarator_name(const Parser *ps, int seg, int limit)
{
    int end = limit;
    int name;
    int guard = 0;

    while (end > seg && guard++ < 8) {
        int last = end - 1;
        int open;
        if (!tok_is(ps, last, ')'))
        break;
        open = find_open_paren(ps, last);
        if (open <= seg || !tok_ident(ps, open - 1))
        break;
        /* int (name) = 3; -- the group itself is the declarator. */
        if (open + 1 < last && tok_ident(ps, open + 1) &&
        open + 2 == last && !is_reserved_name(ps, open + 1))
        return open + 1;
        end = open - 1;
    }
    name = last_ident_before(ps, seg, end);
    /*
     * Strip trailing section annotations (possibly more than one) while a
     * real declarator remains before them.  Do not touch unknown names:
     * extern const gss_OID_desc __gss_foo; keeps __gss_foo.
     */
    for (;;) {
        int alt;
        if (name < seg || !trailing_annotation(ps, name))
            break;
        alt = last_ident_before(ps, seg, name);
        if (alt < seg || alt == name || is_reserved_name(ps, alt))
            break;
        name = alt;
    }
    /*
     * An identifier inside an array dimension is not the declarator:
     *   static handler_t table[MAX_HANDLERS] = { ... };
     *   static binding_t bindings[MAX - MIN + 1] = { ... };
     * last_ident_before() sees MAX_HANDLERS / MIN, which made the call graph
     * attribute the initializer's [ref] edges to a dimension macro.  When the
     * candidate sits inside brackets, take the last identifier at bracket
     * depth zero instead.  Parentheses are left alone: a function-pointer
     * declarator such as (MS_FAR *callback) has its own naming rules.
     */
    if (name > seg) {
        int q;
        int depth = 0;
        int alt = -1;
        for (q = seg; q < name; q++) {
            if (tok_is(ps, q, '[')) {
                depth++;
            } else if (tok_is(ps, q, ']') && depth > 0) {
                depth--;
            }
        }
        if (depth > 0) {
            int d = 0;
            for (q = seg; q < limit; q++) {
                if (tok_is(ps, q, '[')) {
                    d++;
                } else if (tok_is(ps, q, ']')) {
                    if (d > 0)
                        d--;
                } else if (d == 0 && tok_ident(ps, q) &&
                           !is_reserved_name(ps, q)) {
                    alt = q;
                }
            }
            if (alt >= 0)
                name = alt;
        }
    }
    if (name > seg && tok_is(ps, name - 1, ']')) {
        int q = name - 1;
        int depth = 0;
        while (q >= seg) {
            if (tok_is(ps, q, ']')) {
                depth++;
            } else if (tok_is(ps, q, '[')) {
                depth--;
                if (depth == 0)
                break;
            }
            q--;
        }
        if (q > seg) {
            int alt = last_ident_before(ps, seg, q);
            if (alt >= 0 && !is_reserved_name(ps, alt))
            name = alt;
        }
    }
    return name;
}

static void variable_segment(Parser *ps, int seg, int end,
int base_start, int base_end,
bool first_seg, bool aggregate_tail)
{
    int limit = first_top_level_equal(ps, seg, end);
    int name;
    int sig_end;
    int fp_name;
    int fp_open = -1;
    Str sig;

    if (limit < 0)
    limit = end;
    if (limit <= seg)
    return;
    fp_name = function_pointer_name(ps, seg, limit, &fp_open);
    if (fp_name >= 0) {
        if (first_seg || aggregate_tail) {
            add_symbol(ps, SYM_VARIABLE, fp_name, base_start, limit - 1,
            ps->t[fp_name].line);
        } else {
            Str fsig;
            (void)fp_open;
            str_init(&fsig);
            sig_append_range(ps, &fsig, base_start, base_end);
            sig_append_range(ps, &fsig, seg, limit - 1);
            if (fsig.len == 0)
            str_putc(&fsig, '?');
            add_symbol_raw(ps, SYM_VARIABLE, fp_name, fsig.data,
            ps->t[fp_name].line);
            str_free(&fsig);
        }
        return;
    }
    name = variable_declarator_name(ps, seg, limit);
    if (name < 0)
    return;
    sig_end = declarator_signature_end(ps, name, limit);
    if (first_seg && !aggregate_tail) {
        /* The first declarator keeps its original token range, including
        * pointer stars before the name. */
        if (name == seg)
        return;
        add_symbol(ps, SYM_VARIABLE, name, base_start, sig_end,
        ps->t[name].line);
        return;
    }
    if (base_end < base_start)
    return;
    str_init(&sig);
    sig_append_range(ps, &sig, base_start, base_end);
    sig_append_range(ps, &sig, seg, sig_end);
    if (sig.len == 0)
    str_putc(&sig, '?');
    add_symbol_raw(ps, SYM_VARIABLE, name, sig.data, ps->t[name].line);
    str_free(&sig);
}

static void member_segment(Parser *ps, int seg, int end, bool first_seg)
{
    int limit = end;
    int q;
    int name;

    if (end <= seg)
    return;
    for (q = seg; q < end; q++) {
        if (tok_is(ps, q, '=')) {
            limit = q;
            break;
        }
    }
    if (limit <= seg)
    return;
    for (q = seg; q < limit; q++) {
        /* Function pointers and nested aggregate bodies are skipped:
        * choosing their "last identifier" would name the wrong token. */
        if (tok_is(ps, q, '(') || tok_is(ps, q, '{') ||
        tok_is(ps, q, '}'))
        return;
    }
    q = limit - 1;
    if (q >= seg && tok_is(ps, q, ']')) {
        while (q >= seg && !tok_is(ps, q, '['))
        q--;
        q--;
    }
    while (q >= seg && !tok_ident(ps, q))
    q--;
    if (q < seg || is_reserved_name(ps, q))
    return;
    if (first_seg && q == seg)
    return;
    name = q;
    add_symbol(ps, SYM_MEMBER, name, seg, limit - 1,
    ps->t[name].line);
}

static void parse_members(Parser *ps, int open, int close)
{
    int i = open + 1;
    int seg = open + 1;
    int depth = 0;

    while (i < close) {
        if (tok_is(ps, i, '{')) {
            depth++;
        } else if (tok_is(ps, i, '}'))
        {
            if (depth > 0)
            depth--;
        } else if (tok_is(ps, i, ';') && depth == 0)
        {
            int j;
            int start = seg;
            int paren = 0;
            int brack = 0;
            bool first = true;
            for (j = seg; j < i; j++) {
                if (tok_is(ps, j, '(')) {
                    paren++;
                } else if (tok_is(ps, j, ')') && paren > 0)
                {
                    paren--;
                } else if (tok_is(ps, j, '['))
                {
                    brack++;
                } else if (tok_is(ps, j, ']') && brack > 0)
                {
                    brack--;
                } else if (tok_is(ps, j, ',') && paren == 0 &&
                brack == 0)
                {
                    member_segment(ps, start, j, first);
                    first = false;
                    start = j + 1;
                }
            }
            member_segment(ps, start, i, first);
            seg = i + 1;
        }
        i++;
    }
}

/*
 * True when [start, end) holds a top-level '=', i.e. a declaration whose
 * initializer may span a #if/#else/#endif chain.  Such a directive must not
 * reset the statement start, or the declaration name is lost.  The
 * initializer need not start with '{': a macro call can follow the guard:
 *   static const T table[] = {
 *   #if A
 *       one,
 *   #endif
 *   };
 *   static struct kobj_attribute attr =
 *   #ifdef DEBUG
 *   __ATTR(name, 0644, show, store);
 *   #else
 *   __ATTR(name, 0444, show, NULL);
 *   #endif
 *
 * An assembler '.macro name reg=0' or a macro-based descriptor such as
 *   DT_MACHINE_START(board, "...")
 *       .init_machine = board_init,
 *   MACHINE_END
 * also carries a top-level '=', but it is not a declaration.  A top-level
 * '.' is a reliable marker for both forms; keeping the statement open
 * across the following directive would index assembly operands and
 * designated fields as globals.
 */
static bool statement_has_open_initializer(const Parser *ps, int start, int end)
{
    int i;

    for (i = start; i < end; i++) {
        if (ps->depth[i] != 0)
            continue;
        if (tok_is(ps, i, '.'))
            return false;
        if (tok_is(ps, i, '='))
            return true;
    }
    return false;
}

/*
 * A macro-generated declaration such as
 *   ASN1_SEQUENCE(Type) = { ... } ASN1_SEQUENCE_END(Type)
 * has no semicolon of its own.  The next real declaration shares the same
 * statement, so parsing from the macro name would index its argument as a
 * variable and attribute the later initializer to it.  Detect a top-level
 * '=' whose declarator is an upper-case macro invocation and start at the
 * last real declarator instead.
 */
static bool macro_style_equal(const Parser *ps, int eq)
{
    int close, open;

    if (!tok_is(ps, eq, '='))
        return false;
    close = eq - 1;
    if (!tok_is(ps, close, ')'))
        return false;
    open = find_open_paren(ps, close);
    return open > 0 && tok_ident(ps, open - 1) &&
           tok_all_upper(ps, open - 1);
}

static int macro_decl_start(const Parser *ps, int start, int end)
{
    int i;
    int paren = 0;
    int brack = 0;
    int brace = 0;
    int last_real = -1;
    bool macro = false;

    for (i = start; i < end; i++) {
        if (tok_is(ps, i, '(')) {
            paren++;
        } else if (tok_is(ps, i, ')') && paren > 0) {
            paren--;
        } else if (tok_is(ps, i, '[')) {
            brack++;
        } else if (tok_is(ps, i, ']') && brack > 0) {
            brack--;
        } else if (tok_is(ps, i, '{')) {
            brace++;
        } else if (tok_is(ps, i, '}') && brace > 0) {
            brace--;
        } else if (tok_is(ps, i, '=') && paren == 0 && brack == 0 &&
                   brace == 0) {
            if (macro_style_equal(ps, i))
                macro = true;
            else
                last_real = i;
        }
    }
    if (!macro || last_real < 0)
        return start;

    paren = 0;
    brack = 0;
    brace = 0;
    for (i = last_real - 1; i >= start; i--) {
        if (tok_is(ps, i, ')')) {
            if (paren == 0 && brack == 0 && brace == 0) {
                int open = find_open_paren(ps, i);
                if (open > start && tok_ident(ps, open - 1) &&
                    tok_all_upper(ps, open - 1))
                    return i + 1;
            }
            paren++;
        } else if (tok_is(ps, i, '(')) {
            if (paren > 0)
                paren--;
        } else if (tok_is(ps, i, ']')) {
            brack++;
        } else if (tok_is(ps, i, '[')) {
            if (brack > 0)
                brack--;
        } else if (tok_is(ps, i, '}')) {
            if (paren == 0 && brack == 0 && brace == 0)
                return i + 1;
            brace++;
        } else if (tok_is(ps, i, '{')) {
            if (brace > 0)
                brace--;
        } else if (tok_is(ps, i, ';') && paren == 0 && brack == 0 &&
                   brace == 0) {
            return i + 1;
        }
    }
    return start;
}

static void parse_variables(Parser *ps)
{
    int i;
    int stmt = 0;
    int *braces;
    int nbraces = 0;

    /*
     * Track the open braces so a directive can tell whether it sits inside
     * an aggregate body.  compute_braces() may virtually close a branch at
     * '#endif' (for example the inactive extern "C" of a C file), so the
     * depth at the directive alone is not enough.
     */
    braces = xmalloc((size_t)(ps->n + 1) * sizeof(*braces));

    for (i = 0; i < ps->n; i++) {
        int start;
        int end;
        int k;

        if (tok_kind(ps, i, TK_PREPROC)) {
            /*
             * A directive inside a brace cannot start or continue a
             * file-scope declaration.  Advancing the statement start here
             * would make a struct member after '#endif' look like a global
             * variable and a type name after a guarded aggregate would be
             * indexed as one.  Keep the enclosing declaration only while
             * the directive is inside an aggregate body; an inactive
             * extern "C" block must still reset it.
             */
            if (!statement_has_open_initializer(ps, stmt, i)) {
                bool aggregate = false;
                for (k = 0; k < nbraces; k++) {
                    int scope = ps->brace_scope[braces[k]];
                    if (scope == SYM_STRUCT || scope == SYM_UNION ||
                        scope == SYM_ENUM || scope == SYM_CLASS) {
                        aggregate = true;
                        break;
                    }
                }
                if (!aggregate)
                    stmt = i + 1;
            }
            continue;
        }
        if (tok_is(ps, i, '{')) {
            braces[nbraces++] = i;
            continue;
        }
        if (tok_is(ps, i, '}')) {
            while (nbraces > 0 &&
                   ps->match[braces[nbraces - 1]] != i)
                nbraces--;
            if (nbraces > 0)
                nbraces--;
        }
        if (tok_is(ps, i, '}') && ps->depth[i] == 1) {
            int open = ps->match[i];
            int scope = open >= 0 ? ps->brace_scope[open] : 0;
            bool aggregate = scope == SYM_STRUCT || scope == SYM_UNION ||
            scope == SYM_ENUM || scope == SYM_CLASS;
            bool initializer = false;
            if (!aggregate && open >= 0) {
                int q;
                for (q = open - 1; q >= stmt; q--) {
                    if (tok_is(ps, q, '=')) {
                        initializer = true;
                        break;
                    }
                    if (tok_is(ps, q, ';') || tok_is(ps, q, '{') ||
                    tok_is(ps, q, '}'))
                    break;
                }
            }
            if (!aggregate && !initializer)
            stmt = i + 1;
            continue;
        }
        if (!tok_is(ps, i, ';') || ps->depth[i] != 0)
        continue;

        start = macro_decl_start(ps, stmt, i);
        end = i;
        stmt = i + 1;
        if (end - start <= 1)
        continue;
        /*
         * A K&R parameter declaration is part of a function definition.
         * The first declaration may share its statement with the function
         * header, so check the terminating semicolon as well as the start.
         */
        if (ps->kr_decl[start] || ps->kr_decl[end])
        continue;
        if (tok_text(ps, start, "typedef") || tok_text(ps, start, "using") ||
        tok_text(ps, start, "template") ||
        tok_text(ps, start, "namespace") ||
        tok_text(ps, start, "static_assert"))
        continue;
        if (has_call_before_equal(ps, start, end))
        continue;

        {
            bool aggregate_stmt = tok_text(ps, start, "struct") ||
            tok_text(ps, start, "union") ||
            tok_text(ps, start, "enum") ||
            tok_text(ps, start, "class");
            int body_open = -1;
            int body_close = -1;
            int decl_start = start;
            int base_end = -1;

            /*
             * A definition may be preceded by storage or qualifier keywords:
             *   static struct { int a; } table[] = { ... };
             * Look for the aggregate brace instead of relying on the first
             * token, but ignore a compound literal such as
             *   struct Foo x = (struct Foo){ ... };
             * whose brace also carries an aggregate scope.
             */
            for (k = start; k < end; k++) {
                int scope;
                if (!tok_is(ps, k, '{'))
                continue;
                scope = ps->brace_scope[k];
                if ((scope == SYM_STRUCT || scope == SYM_UNION ||
                scope == SYM_ENUM || scope == SYM_CLASS) &&
                first_top_level_equal(ps, start, k) < 0)
                {
                    body_open = k;
                    break;
                }
            }
            if (body_open >= 0) {
                body_close = ps->match[body_open];
                if (body_close < 0 || body_close >= end)
                continue;
                base_end = body_open - 1;
                decl_start = body_close + 1;
                if (decl_start >= end)
                continue;
            } else if (aggregate_stmt) {
                {
                    int first = start + 1;
                    int ident_count = 0;
                    bool opaque_enum = false;
                    if (tok_text(ps, start, "enum") && first < end &&
                    (tok_text(ps, first, "class") ||
                    tok_text(ps, first, "struct")))
                    first++;
                    for (k = first; k < end; k++) {
                        if (tok_ident(ps, k))
                        ident_count++;
                        if (tok_text(ps, start, "enum") &&
                        tok_is(ps, k, ':'))
                        opaque_enum = true;
                    }
                    /* struct Foo; / enum class Foo; are declarations. */
                    if (opaque_enum || ident_count < 2)
                    continue;
                }
            }

            if (base_end < 0) {
                int eq = first_top_level_equal(ps, decl_start, end);
                int limit = eq >= 0 ? eq : end;
                int comma = first_top_level_comma(ps, decl_start, limit);
                int fp_open = -1;
                int fp_name = -1;
                if (comma >= 0)
                limit = comma;
                if (eq >= 0)
                fp_name = function_pointer_name(ps, decl_start, limit,
                &fp_open);
                if (fp_name >= 0 && fp_open > decl_start) {
                    base_end = fp_open - 1;
                } else {
                    int first_name =
                    last_ident_before(ps, decl_start, limit);
                    if (first_name < 0)
                    continue;
                    if (first_name == decl_start && !aggregate_stmt)
                    continue;
                    base_end = first_name - 1;
                }
                while (base_end >= start && type_suffix_token(ps, base_end))
                base_end--;
                if (base_end < start)
                continue;
            }

            {
                int seg = decl_start;
                int paren = 0;
                int brack = 0;
                int brace = 0;
                bool first = true;
                for (k = decl_start; k <= end; k++) {
                    bool split = k == end;
                    if (!split) {
                        if (tok_is(ps, k, '(')) {
                            paren++;
                        } else if (tok_is(ps, k, ')') && paren > 0)
                        {
                            paren--;
                        } else if (tok_is(ps, k, '['))
                        {
                            brack++;
                        } else if (tok_is(ps, k, ']') && brack > 0)
                        {
                            brack--;
                        } else if (tok_is(ps, k, '{'))
                        {
                            brace++;
                        } else if (tok_is(ps, k, '}') && brace > 0)
                        {
                            brace--;
                        } else if (tok_is(ps, k, ',') && paren == 0 &&
                        brack == 0 && brace == 0)
                        {
                            split = true;
                        }
                    }
                    if (split) {
                        variable_segment(ps, seg, k, start, base_end, first,
                        body_open >= 0);
                        first = false;
                        seg = k + 1;
                    }
                }
            }
        }
    }
    free(braces);
}

static bool tok_preproc_is(const char *src, const Tok *t, const char *word)
{
    const char *s;
    int len;
    int p;
    size_t n;

    if (!t || t->kind != TK_PREPROC)
    return false;
    s = src + t->start;
    len = t->len;
    p = 0;
    while (p < len && (s[p] == ' ' || s[p] == '\t'))
    p++;
    if (p >= len || s[p] != '#')
    return false;
    p++;
    while (p < len && (s[p] == ' ' || s[p] == '\t'))
    p++;
    n = strlen(word);
    if ((size_t)(p + (int)n) > (size_t)len || memcmp(s + p, word, n) != 0)
    return false;
    if (p + (int)n < len &&
    (isalnum((unsigned char)s[p + n]) || s[p + n] == '_'))
    return false;
    return true;
}

static bool preproc_is(const Parser *ps, int i, const char *word)
{
    if (i < 0 || i >= ps->n)
    return false;
    return tok_preproc_is(ps->src, &ps->t[i], word);
}

/*
 * Detect a literal '#if 0' directive.  Such a branch is guaranteed to be
 * inactive, so braces inside it must not shift the brace depth of the code
 * after '#endif'.  Realtek sources often comment out half of an if/else
 * inside '#if 0', leaving one unmatched brace behind.
 */
static bool preproc_condition_zero(const Parser *ps, int i)
{
    const Tok *t;
    const char *s;
    int p;
    int len;

    if (!preproc_is(ps, i, "if"))
    return false;
    t = &ps->t[i];
    s = ps->src + t->start;
    len = t->len;
    p = 0;
    while (p < len && (s[p] == ' ' || s[p] == '\t'))
    p++;
    if (p >= len || s[p] != '#')
    return false;
    p++;
    while (p < len && (s[p] == ' ' || s[p] == '\t'))
    p++;
    if (p + 2 > len || memcmp(s + p, "if", 2) != 0)
    return false;
    p += 2;
    while (p < len && (s[p] == ' ' || s[p] == '\t'))
    p++;
    if (p >= len || s[p] != '0')
    return false;
    p++;
    if (p < len && (isalnum((unsigned char)s[p]) || s[p] == '_' ||
    s[p] == '.'))
    return false;
    return true;
}

typedef struct {
    int saved_top;   /* top open-brace token at '#if' */
    int saved_d;     /* brace depth at '#if' */
    int if_tok;      /* token index of the '#if' directive */
    int branch1_top; /* previous branch's top, for depth comparison */
    int branch1_d;
    int *branch_opens;   /* saved-chain opens and their previous matches */
    int *branch_matches;
    int branch_count;
    bool had_else;
    bool zero;       /* definite '#if 0' */
    bool inactive_first; /* first branch is provably inactive */
    bool cplusplus_fork; /* '#ifdef __cplusplus' language fork */
    bool top_close;  /* this branch closed a brace opened before '#if' at depth 0 */
    bool reopened;   /* this branch opened another scope after top_close */
} BraceCond;

/*
 * The __cplusplus branch usually wraps an 'extern "C" {' that would put all
 * following C declarations at depth 1.  preproc_cplusplus_inactive() marks
 * the branch that the current language cannot compile, and '#endif' then
 * restores the depth saved at '#if'.  The branch-preference heuristics below
 * stay disabled for the fork: they compare branch shapes, and the inactive
 * branch is discarded unconditionally instead.
 */
static bool preproc_cplusplus_fork(const Parser *ps, int i)
{
    const char *s = ps->src + ps->t[i].start;
    int len = ps->t[i].len;
    int p;

    for (p = 0; p + 11 <= len; p++) {
        if (memcmp(s + p, "__cplusplus", 11) != 0)
            continue;
        if (p > 0 && (isalnum((unsigned char)s[p - 1]) || s[p - 1] == '_'))
            continue;
        if (p + 11 < len &&
            (isalnum((unsigned char)s[p + 11]) || s[p + 11] == '_'))
            continue;
        return true;
    }
    return false;
}

/*
 * In a C translation unit '#ifdef __cplusplus' guards C++-only code such as
 * 'extern "C" {', while in C++ the '#ifndef __cplusplus' alternative is the
 * inactive one.  Such a branch must not change the brace depth: the
 * 'extern "C" {' pair usually encloses the whole file, so keeping it would
 * put every following declaration one level deep and hide file-scope
 * variables (and their initializers) from the index.
 */
static bool preproc_cplusplus_inactive(const Parser *ps, int i)
{
    bool cpp = parser_is_cpp(ps);

    if (!preproc_cplusplus_fork(ps, i))
        return false;
    if (preproc_is(ps, i, "ifdef"))
        return !cpp;
    if (preproc_is(ps, i, "ifndef"))
        return cpp;
    return false;
}

/*
 * Restore the brace stack to the state saved at '#if'.  The stack is a
 * linked list through 'parent[]' (an open token points at the previous
 * open), so popping a brace does not overwrite the saved chain.  Clear
 * the conditional branch's matches on saved opens: those braces are open
 * again after the restore and must not keep a match to a branch-only '}'.
 */
static void brace_cond_restore(Parser *ps, const int *parent, BraceCond *cf,
int *top, int *d)
{
    int t;

    for (t = cf->saved_top; t >= 0; t = parent[t]) {
        int c = ps->match[t];

        if (c >= 0) {
            if (ps->match[c] == t)
                ps->match[c] = -1;
            ps->match[t] = -1;
        }
    }
    *top = cf->saved_top;
    *d = cf->saved_d;
}

/*
 * Keep the first branch of a conditional whose alternative branch did not
 * preserve its brace effect.  Both directions occur in vendor sources:
 * one branch opens a shared body the alternative omits, or one branch
 * closes a scope the alternative leaves open.  Either way the branch that
 * matches the surrounding text must win or the rest of the file is parsed
 * at the wrong depth.
 */
static void brace_cond_prefer_first(Parser *ps, BraceCond *cf, int *top,
int *d)
{
    int k;

    for (k = 0; k < cf->branch_count; k++) {
        int t = cf->branch_opens[k];
        int m = cf->branch_matches[k];
        int cur = ps->match[t];

        if (cur >= 0 && ps->match[cur] == t)
            ps->match[cur] = -1;
        ps->match[t] = m;
        if (m >= 0)
            ps->match[m] = t;
    }
    *top = cf->branch1_top;
    *d = cf->branch1_d;
}

static void compute_braces(Parser *ps)
{
    int *parent = xmalloc((size_t)(ps->n + 1) * sizeof(*parent));
    BraceCond *cond = xmalloc(64 * sizeof(*cond));
    int cond_cap = 64;
    int cond_top = -1;
    int top = -1;
    int d = 0;
    int i;

    for (i = 0; i < ps->n; i++) {
        ps->depth[i] = d;
        ps->match[i] = -1;
        if (preproc_is(ps, i, "if") || preproc_is(ps, i, "ifdef") ||
        preproc_is(ps, i, "ifndef"))
        {
            BraceCond *cf;

            if (cond_top + 1 >= cond_cap) {
                cond_cap *= 2;
                cond = xrealloc(cond, (size_t)cond_cap * sizeof(*cond));
            }
            cf = &cond[++cond_top];
            memset(cf, 0, sizeof(*cf));
            cf->saved_top = top;
            cf->saved_d = d;
            cf->if_tok = i;
            cf->zero = preproc_condition_zero(ps, i);
            cf->inactive_first = cf->zero ||
                preproc_cplusplus_inactive(ps, i);
            cf->cplusplus_fork = preproc_cplusplus_fork(ps, i);
        } else if (preproc_is(ps, i, "else") ||
        preproc_is(ps, i, "elif"))
        {
            /*
             * Branches may each open the same scope or initializer and
             * share one closing brace.  Drop the previous branch and
             * restart the alternative from the '#if' state.
             */
            if (cond_top >= 0) {
                BraceCond *cf = &cond[cond_top];
                int t;
                int k = 0;

                /*
                 * Remember the branch that just ended.  A later branch
                 * may open fewer shared-body braces; '#endif' can then
                 * keep the deeper branch (see ntfs-3g's KERNELPERMS
                 * conditional 'if ... { ... #else ... #endif body }').
                 */
                cf->branch1_top = top;
                cf->branch1_d = d;
                free(cf->branch_opens);
                free(cf->branch_matches);
                cf->branch_count = 0;
                for (t = cf->saved_top; t >= 0; t = parent[t])
                    cf->branch_count++;
                cf->branch_opens = xmalloc((size_t)(cf->branch_count + 1) *
                sizeof(*cf->branch_opens));
                cf->branch_matches = xmalloc((size_t)(cf->branch_count + 1) *
                sizeof(*cf->branch_matches));
                for (t = cf->saved_top; t >= 0; t = parent[t]) {
                    cf->branch_opens[k] = t;
                    cf->branch_matches[k] = ps->match[t];
                    k++;
                }
                brace_cond_restore(ps, parent, cf, &top, &d);
                cf->had_else = true;
                cf->top_close = false;
                cf->reopened = false;
            }
        } else if (preproc_is(ps, i, "endif"))
        {
            if (cond_top >= 0) {
                BraceCond *cf = &cond[cond_top];

                /*
                 * '#if 0' never contributes code.  Also drop a branch
                 * that conditionally closes the function's top-level
                 * brace and then opens a replacement scope:
                 *   #if ALT
                 *       } else {
                 *   #endif
                 * Keeping such a branch would end the enclosing
                 * function early.  Normal chains inside a function
                 * close braces at depth > 0 and are retained.
                 */
                if (!cf->zero && !cf->cplusplus_fork && cf->had_else &&
                    cf->branch1_d > d &&
                    cf->branch1_d > cf->saved_d &&
                    d >= cf->saved_d) {
                    /*
                     * The first branch opened a shared-body scope that
                     * the alternative does not open, and the alternative
                     * did not close a scope opened before '#if'.  Prefer
                     * the first branch in that case.
                     */
                    brace_cond_prefer_first(ps, cf, &top, &d);
                } else if (!cf->zero && !cf->cplusplus_fork &&
                           cf->had_else && cf->branch1_d < cf->saved_d &&
                           cf->branch1_d > 0 && d >= cf->saved_d) {
                    /*
                     * The first branch closed a scope opened before '#if'
                     * and the alternative left it open.  Vendor sources
                     * commonly conditionally close a loop or switch brace
                     * this way; keeping the alternative would shift every
                     * later declaration one level deeper and hide it.
                     * Do not prefer a branch that closes back to file
                     * scope: that would end the enclosing function, while
                     * the alternative usually continues its if/else chain
                     * (see boa's fmget.c).
                     */
                    brace_cond_prefer_first(ps, cf, &top, &d);
                } else if ((cf->inactive_first && !cf->had_else) ||
                    (cf->top_close && cf->reopened)) {
                    brace_cond_restore(ps, parent, cf, &top, &d);
                }
                free(cf->branch_opens);
                free(cf->branch_matches);
                cf->branch_opens = NULL;
                cf->branch_matches = NULL;
                cond_top--;
            }
        } else if (tok_is(ps, i, '{')) {
            parent[i] = top;
            top = i;
            d++;
            if (cond_top >= 0 && cond[cond_top].top_close)
                cond[cond_top].reopened = true;
        } else if (tok_is(ps, i, '}')) {
            if (top >= 0) {
                int open = top;

                top = parent[open];
                if (d > 0)
                    d--;
                ps->match[open] = i;
                ps->match[i] = open;
                if (cond_top >= 0 && open < cond[cond_top].if_tok &&
                    ps->depth[open] == 0)
                    cond[cond_top].top_close = true;
            }
        }
    }
    free(parent);
    for (i = 0; i <= cond_top; i++) {
        free(cond[i].branch_opens);
        free(cond[i].branch_matches);
    }
    free(cond);
}

/* ------------------------------------------------------------------ */
/* Code folding                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    int start_line;
} FoldOpen;

typedef struct {
    bool alt;
    FoldOpen one;
    FoldOpen *members;
    size_t count;
    size_t cap;
    int cond_level;
} FoldStackItem;

typedef struct {
    int line; /* 0-based #if line */
    int level;
    FoldOpen *pending;
    size_t count;
    size_t cap;
} FoldCond;

typedef struct {
    FoldRange *items;
    size_t count;
    size_t cap;
} FoldBuild;

static int fold_range_cmp(const void *pa, const void *pb);

static void fold_open_push(FoldOpen **items, size_t *count, size_t *cap,
                           FoldOpen value)
{
    if (*count == *cap) {
        *cap = *cap ? *cap * 2 : 16;
        *items = xrealloc(*items, *cap * sizeof(**items));
    }
    (*items)[(*count)++] = value;
}

static FoldStackItem *fold_stack_push(FoldStackItem **items, size_t *count,
                                      size_t *cap)
{
    FoldStackItem *item;

    if (*count == *cap) {
        *cap = *cap ? *cap * 2 : 16;
        *items = xrealloc(*items, *cap * sizeof(**items));
    }
    item = &(*items)[(*count)++];
    memset(item, 0, sizeof(*item));
    return item;
}

static void fold_cond_push(FoldCond **items, size_t *count, size_t *cap,
                           int line, int level)
{
    FoldCond *cf;

    if (*count == *cap) {
        *cap = *cap ? *cap * 2 : 8;
        *items = xrealloc(*items, *cap * sizeof(**items));
    }
    cf = &(*items)[(*count)++];
    memset(cf, 0, sizeof(*cf));
    cf->line = line;
    cf->level = level;
}

static void fold_build_add(FoldBuild *fb, int start, int end,
                           int hide_end, int line_count)
{
    FoldRange *r;

    if (start < 0)
        start = 0;
    if (end >= line_count)
        end = line_count - 1;
    if (hide_end > end)
        hide_end = end;
    if (end <= start || hide_end <= start)
        return;
    if (fb->count == fb->cap) {
        fb->cap = fb->cap ? fb->cap * 2 : 32;
        fb->items = xrealloc(fb->items, fb->cap * sizeof(*fb->items));
    }
    r = &fb->items[fb->count++];
    r->start_line = start;
    r->end_line = end;
    r->hide_end_line = hide_end;
    r->chain_start_line = -1;
    r->chain_end_line = -1;
    r->guide_col = 0;
    r->guide_top_line = -1;
    r->guide_bottom_line = -1;
    r->chain_guide_col = 0;
    r->chain_top_line = -1;
    r->chain_bottom_line = -1;
    r->folded = false;
}

/*
 * If a control header spans lines, put the marker on the "if"/"for"/...
 * token rather than on the last condition line.  Function signatures keep
 * the previous-token fallback below.
 */
static int fold_control_line(const Parser *ps, int close_index)
{
    static const char *const words[] = { "if", "for", "while", "switch",
                                         "catch" };
    int depth = 0;
    int i;

    for (i = close_index; i >= 0; i--) {
        char c;

        if (ps->t[i].kind != TK_PUNCT)
            continue;
        c = ps->src[ps->t[i].start];
        if (c == ')') {
            depth++;
        } else if (c == '(') {
            depth--;
            if (depth == 0) {
                if (i > 0 && ps->t[i - 1].kind == TK_IDENT) {
                    const Tok *kw = &ps->t[i - 1];
                    const char *s = ps->src + kw->start;
                    size_t k;

                    for (k = 0; k < SI_ARRAY_LEN(words); k++) {
                        size_t n = strlen(words[k]);

                        if ((size_t)kw->len == n &&
                            memcmp(s, words[k], n) == 0)
                            return kw->line - 1;
                    }
                }
                return -1;
            }
        }
    }
    return -1;
}

/*
 * Walk back to the first token of the statement or declaration that owns
 * the opening brace.  A wrapped function signature may put the declaration
 * start several lines above the closing ")"; its scope guide should still
 * begin on the first declaration line.
 */
static int fold_statement_start_line(const Parser *ps, int tok_index)
{
    int i;

    for (i = tok_index - 1; i >= 0; i--) {
        if (ps->t[i].kind == TK_PREPROC)
            break;
        if (ps->t[i].kind == TK_PUNCT) {
            char c = ps->src[ps->t[i].start];
            if (c == ';' || c == '{' || c == '}')
                break;
        }
    }
    if (i + 1 < tok_index)
        return ps->t[i + 1].line - 1;
    return ps->t[tok_index].line - 1;
}

/*
 * The marker belongs to the statement/declaration line, not necessarily to
 * the line that carries the opening brace.  ANSI-style code puts "{" on its
 * own line; in that case use the start of the enclosing statement.
 */
static int fold_header_line(const Parser *ps, int tok_index)
{
    const Tok *t = &ps->t[tok_index];
    int line = t->line - 1;
    int p;
    bool blank = true;

    for (p = t->line_start; p < t->start; p++) {
        unsigned char c = (unsigned char)ps->src[p];
        if (c != ' ' && c != '\t' && c != '\r') {
            blank = false;
            break;
        }
    }
    if (!blank)
        return line;
    if (tok_index > 0) {
        const Tok *prev = &ps->t[tok_index - 1];
        char pc = ps->src[prev->start];

        if (prev->kind != TK_PREPROC && prev->line < t->line &&
            !(prev->kind == TK_PUNCT &&
              (pc == ';' || pc == '{' || pc == '}'))) {
            if (prev->kind == TK_PUNCT && pc == ')') {
                int ctl = fold_control_line(ps, tok_index - 1);

                if (ctl >= 0)
                    return ctl;
            }
            return fold_statement_start_line(ps, tok_index);
        }
    }
    return line;
}

static void fold_item_move(FoldStackItem *item, FoldCond *cf)
{
    size_t i;

    if (item->alt) {
        for (i = 0; i < item->count; i++)
            fold_open_push(&cf->pending, &cf->count, &cf->cap,
                           item->members[i]);
        free(item->members);
    } else {
        fold_open_push(&cf->pending, &cf->count, &cf->cap, item->one);
    }
    memset(item, 0, sizeof(*item));
}

/*
 * Remove unmatched braces that were opened inside the current #if branch.
 * They are kept as alternatives for #endif instead of being thrown away,
 * because many projects open one brace per branch and share the closing
 * brace after #endif.
 */
static void fold_cond_collect(FoldStackItem *stack, size_t *nstack,
                              FoldCond *cf)
{
    while (*nstack > 0 && stack[*nstack - 1].cond_level >= cf->level) {
        FoldStackItem item = stack[--(*nstack)];

        fold_item_move(&item, cf);
    }
}

static void fold_ranges_compute(const char *src, size_t len, FoldBuild *fb)
{
    Lexer lx;
    Parser ps;
    FoldStackItem *stack = NULL;
    size_t nstack = 0;
    size_t cstack = 0;
    FoldCond *conds = NULL;
    size_t nconds = 0;
    size_t cconds = 0;
    int level = 0;
    int line_count = 1;
    size_t k;
    int i;

    for (k = 0; k < len; k++) {
        if (src[k] == '\n')
            line_count++;
    }
    lex_source(src, (int)len, &lx);
    if (lx.count == 0) {
        lex_free(&lx);
        return;
    }
    memset(&ps, 0, sizeof(ps));
    ps.src = src;
    ps.len = (int)len;
    ps.t = lx.toks;
    ps.n = lx.count;

    for (i = 0; i < ps.n; i++) {
        if (preproc_is(&ps, i, "if") || preproc_is(&ps, i, "ifdef") ||
            preproc_is(&ps, i, "ifndef")) {
            fold_cond_push(&conds, &nconds, &cconds, ps.t[i].line - 1,
                           level + 1);
            level++;
            continue;
        }
        if (preproc_is(&ps, i, "else") || preproc_is(&ps, i, "elif")) {
            if (nconds > 0)
                fold_cond_collect(stack, &nstack, &conds[nconds - 1]);
            continue;
        }
        if (preproc_is(&ps, i, "endif")) {
            if (nconds > 0) {
                FoldCond *cf = &conds[nconds - 1];

                fold_cond_collect(stack, &nstack, cf);
                fold_build_add(fb, cf->line, ps.t[i].line - 1,
                               ps.t[i].line - 1, line_count);
                if (cf->count > 0) {
                    FoldStackItem *item =
                        fold_stack_push(&stack, &nstack, &cstack);

                    item->alt = true;
                    item->members = cf->pending;
                    item->count = cf->count;
                    item->cap = cf->cap;
                    item->cond_level = level - 1;
                    cf->pending = NULL;
                    cf->count = 0;
                    cf->cap = 0;
                }
                nconds--;
            }
            if (level > 0)
                level--;
            continue;
        }
        if (tok_is(&ps, i, '{')) {
            FoldStackItem *item =
                fold_stack_push(&stack, &nstack, &cstack);

            item->one.start_line = fold_header_line(&ps, i);
            item->cond_level = level;
            continue;
        }
        if (tok_is(&ps, i, '}')) {
            if (nstack > 0) {
                FoldStackItem item = stack[--nstack];
                int close = ps.t[i].line - 1;
                int hide_end = close;

                /* Keep "} else {", "};", and "} while (...)" visible: the
                 * closing line carries the next block/statement. */
                if (i + 1 < ps.n && ps.t[i + 1].line == ps.t[i].line)
                    hide_end = close - 1;
                if (item.alt) {
                    size_t j;

                    for (j = 0; j < item.count; j++)
                        fold_build_add(fb, item.members[j].start_line, close,
                                       hide_end, line_count);
                    free(item.members);
                } else {
                    fold_build_add(fb, item.one.start_line, close, hide_end,
                                   line_count);
                }
            }
            continue;
        }
    }
    for (k = 0; k < nstack; k++)
        free(stack[k].members);
    free(stack);
    for (k = 0; k < nconds; k++)
        free(conds[k].pending);
    free(conds);
    lex_free(&lx);

    if (fb->count > 1)
        qsort(fb->items, fb->count, sizeof(*fb->items), fold_range_cmp);
    if (fb->count > 1) {
        size_t w = 1;

        for (k = 1; k < fb->count; k++) {
            if (fb->items[k].start_line ==
                fb->items[w - 1].start_line)
                continue;
            fb->items[w++] = fb->items[k];
        }
        fb->count = w;
    }
}

static int fold_range_cmp(const void *pa, const void *pb)
{
    const FoldRange *a = pa;
    const FoldRange *b = pb;

    if (a->start_line != b->start_line)
        return a->start_line < b->start_line ? -1 : 1;
    if (a->end_line != b->end_line)
        return a->end_line > b->end_line ? -1 : 1;
    return 0;
}

static void fold_hides_rebuild(Buffer *b)
{
    int line_count = (int)buf_line_count(b);
    size_t i;
    size_t n = 0;

    if (b->cfold_hides < b->nfolds) {
        b->cfold_hides = b->nfolds < 16 ? 16 : b->nfolds;
        b->fold_hides = xrealloc(b->fold_hides,
                                 b->cfold_hides * sizeof(*b->fold_hides));
    }
    for (i = 0; i < b->nfolds; i++) {
        FoldRange *f = &b->folds[i];
        int start;
        int end;

        if (!f->folded)
            continue;
        start = f->start_line + 1;
        end = f->hide_end_line;
        if (end >= line_count)
            end = line_count - 1;
        if (start > end)
            continue;
        if (n > 0 && start <= b->fold_hides[n - 1].end + 1) {
            if (end > b->fold_hides[n - 1].end)
                b->fold_hides[n - 1].end = end;
        } else {
            b->fold_hides[n].start = start;
            b->fold_hides[n].end = end;
            n++;
        }
    }
    b->nfold_hides = n;
}

static size_t fold_lower_bound(Buffer *b, int line);

static const char *fold_line_trim(Buffer *b, int line, const char **end_out)
{
    size_t start;
    size_t end;

    if (!b || line < 0 || line >= (int)buf_line_count(b)) {
        if (end_out)
            *end_out = NULL;
        return NULL;
    }
    start = buf_line_start(b, line);
    end = buf_line_content_end(b, line);
    while (start < end &&
           (b->data[start] == ' ' || b->data[start] == '\t' ||
            b->data[start] == '\r'))
        start++;
    if (end_out)
        *end_out = b->data + end;
    return b->data + start;
}

static bool fold_text_word(const char *p, const char *end, const char *word)
{
    size_t n = strlen(word);

    if (!p || !end || (size_t)(end - p) < n)
        return false;
    if (memcmp(p, word, n) != 0)
        return false;
    if (p + n < end && (isalnum((unsigned char)p[n]) || p[n] == '_'))
        return false;
    return true;
}

static bool fold_line_starts_with(Buffer *b, int line, const char *word)
{
    const char *end;
    const char *p = fold_line_trim(b, line, &end);

    return fold_text_word(p, end, word);
}

static bool fold_line_starts_else(Buffer *b, int line)
{
    const char *end;
    const char *p = fold_line_trim(b, line, &end);

    if (!p || p >= end)
        return false;
    if (*p == '}') {
        p++;
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r'))
            p++;
    }
    return fold_text_word(p, end, "else");
}

static bool fold_line_brace_only(Buffer *b, int line)
{
    const char *end;
    const char *p = fold_line_trim(b, line, &end);

    if (!p || p >= end || *p != '}')
        return false;
    p++;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r'))
        p++;
    return p == end;
}

static int fold_starting_at(Buffer *b, int line)
{
    size_t idx = fold_lower_bound(b, line);

    if (idx < b->nfolds && b->folds[idx].start_line == line)
        return (int)idx;
    return -1;
}

static int fold_next_branch(Buffer *b, size_t idx)
{
    int end = b->folds[idx].end_line;
    int next;

    if (fold_line_starts_else(b, end)) {
        next = fold_starting_at(b, end);
        return next == (int)idx ? -1 : next;
    }
    if (!fold_line_brace_only(b, end))
        return -1;
    for (next = end + 1; next < (int)buf_line_count(b); next++) {
        const char *line_end;
        const char *p = fold_line_trim(b, next, &line_end);

        if (!p || p == line_end)
            continue;
        if (p + 1 < line_end && p[0] == '/' && p[1] == '/')
            continue;
        if (!fold_line_starts_else(b, next))
            return -1;
        return fold_starting_at(b, next);
    }
    return -1;
}

/*
 * An if/else-if/else chain is not one brace pair, but users still expect to
 * see its full vertical scope.  Mark every braced branch with the range from
 * the first "if" line to the last branch's closing brace.
 */
static void fold_chains_build(Buffer *b)
{
    size_t i;

    for (i = 0; i < b->nfolds; i++) {
        b->folds[i].chain_start_line = -1;
        b->folds[i].chain_end_line = -1;
    }
    for (i = 0; i < b->nfolds; i++) {
        size_t *seq = NULL;
        size_t count = 0;
        size_t cap = 0;
        size_t cur = i;
        int next;

        if (b->folds[i].chain_start_line >= 0)
            continue;
        if (!fold_line_starts_with(b, b->folds[i].start_line, "if"))
            continue;
        for (;;) {
            if (count == cap) {
                cap = cap ? cap * 2 : 8;
                seq = xrealloc(seq, cap * sizeof(*seq));
            }
            seq[count++] = cur;
            next = fold_next_branch(b, cur);
            if (next < 0 || (size_t)next == cur || count > b->nfolds)
                break;
            cur = (size_t)next;
        }
        if (count >= 2) {
            int start = b->folds[seq[0]].start_line;
            int end = b->folds[seq[count - 1]].end_line;
            size_t k;

            for (k = 0; k < count; k++) {
                b->folds[seq[k]].chain_start_line = start;
                b->folds[seq[k]].chain_end_line = end;
            }
        }
        free(seq);
    }
}

static int fold_line_indent_col(Buffer *b, int line)
{
    size_t indent = buf_leading_indent(b, line);
    return buf_visual_col(b, buf_line_start(b, line) + indent);
}

/*
 * Indentation column used by the code-area scope guides.  On a body line,
 * every enclosing scope draws a vertical line at its header's indent.  The
 * header and closing lines carry the ┌ and └ corners, so every scope is
 * visible from its first to its last line.  Top-level scopes use column -1:
 * the gap between the editor separator and the first code column.
 */
static void fold_guides_build(Buffer *b)
{
    size_t i;

    for (i = 0; i < b->nfolds; i++) {
        FoldRange *f = &b->folds[i];
        int start_indent = fold_line_indent_col(b, f->start_line);

        f->guide_col = start_indent > 0 ? start_indent - 1 : -1;
        f->guide_top_line = f->start_line;
        f->guide_bottom_line = f->end_line;
    }

    /* The complete if/else-if/else chain is its own guide scope. */
    for (i = 0; i < b->nfolds; i++) {
        FoldRange *f = &b->folds[i];
        int start_indent;

        if (f->chain_start_line < 0 ||
            f->start_line != f->chain_start_line)
            continue;
        start_indent = fold_line_indent_col(b, f->chain_start_line);
        f->chain_guide_col = start_indent > 0 ? start_indent - 1 : -1;
        f->chain_top_line = f->chain_start_line;
        f->chain_bottom_line = f->chain_end_line;
    }
}

void buffer_folds_ensure(Buffer *b)
{
    FoldBuild fb;
    FoldRange *old;
    size_t old_count;
    size_t i;

    if (!b || b->folds_valid)
        return;
    memset(&fb, 0, sizeof(fb));
    fold_ranges_compute(b->data, b->len, &fb);

    old = b->folds;
    old_count = b->nfolds;
    for (i = 0; i < fb.count; i++) {
        size_t lo = 0;
        size_t hi = old_count;

        /* Preserve collapsed state across edits that did not change this
         * block's header/end lines.  Old ranges are sorted by start line. */
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;

            if (old[mid].start_line < fb.items[i].start_line)
                lo = mid + 1;
            else
                hi = mid;
        }
        while (lo < old_count &&
               old[lo].start_line == fb.items[i].start_line) {
            if (old[lo].end_line == fb.items[i].end_line &&
                old[lo].folded) {
                fb.items[i].folded = true;
                break;
            }
            if (old[lo].end_line < fb.items[i].end_line)
                break;
            lo++;
        }
    }
    free(old);
    b->folds = fb.items;
    b->nfolds = fb.count;
    b->cfolds = fb.cap;
    b->folds_valid = true;
    fold_chains_build(b);
    fold_guides_build(b);
    fold_hides_rebuild(b);
}

static int fold_hide_at(Buffer *b, int line)
{
    size_t lo = 0;
    size_t hi = b->nfold_hides;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;

        if (b->fold_hides[mid].end < line)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < b->nfold_hides && b->fold_hides[lo].start <= line)
        return (int)lo;
    return -1;
}

static size_t fold_lower_bound(Buffer *b, int line)
{
    size_t lo = 0;
    size_t hi = b->nfolds;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;

        if (b->folds[mid].start_line < line)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

bool buffer_fold_range(Buffer *b, int line, int *start_line, int *end_line,
                       bool *folded)
{
    size_t idx;

    if (!b)
        return false;
    buffer_folds_ensure(b);
    idx = fold_lower_bound(b, line);
    if (idx < b->nfolds && b->folds[idx].start_line == line) {
        FoldRange *f = &b->folds[idx];

        if (start_line)
            *start_line = f->start_line;
        if (end_line)
            *end_line = f->end_line;
        if (folded)
            *folded = f->folded;
        return true;
    }
    return false;
}

bool buffer_fold_containing(Buffer *b, int line, int *start_line,
                            int *end_line, bool *folded)
{
    size_t idx;
    size_t best = SIZE_MAX;
    size_t i;

    if (!b)
        return false;
    buffer_folds_ensure(b);
    idx = fold_lower_bound(b, line);
    if (idx < b->nfolds && b->folds[idx].start_line == line) {
        best = idx;
    } else {
        /* Folds are sorted by start line; the last containing range is the
         * innermost one.  Header lines were handled above. */
        for (i = 0; i < b->nfolds; i++) {
            FoldRange *f = &b->folds[i];

            if (f->start_line >= line)
                break;
            if (line <= f->end_line)
                best = i;
        }
    }
    if (best == SIZE_MAX)
        return false;
    if (start_line)
        *start_line = b->folds[best].start_line;
    if (end_line)
        *end_line = b->folds[best].end_line;
    if (folded)
        *folded = b->folds[best].folded;
    return true;
}

bool buffer_fold_chain(Buffer *b, int line, int *start_line, int *end_line)
{
    size_t i;
    size_t best = SIZE_MAX;

    if (!b)
        return false;
    buffer_folds_ensure(b);
    for (i = 0; i < b->nfolds; i++) {
        FoldRange *f = &b->folds[i];

        if (f->start_line > line)
            break;
        if (line <= f->end_line && f->chain_start_line >= 0)
            best = i;
    }
    if (best == SIZE_MAX)
        return false;
    if (start_line)
        *start_line = b->folds[best].chain_start_line;
    if (end_line)
        *end_line = b->folds[best].chain_end_line;
    return true;
}

size_t buffer_fold_guides(Buffer *b, int line, FoldGuide *out, size_t max)
{
    size_t i;
    size_t n = 0;

    if (!b || !out || max == 0)
        return 0;
    buffer_folds_ensure(b);
    for (i = 0; i < b->nfolds; i++) {
        FoldRange *f = &b->folds[i];
        FoldGuide guide;
        int active_end;
        size_t j;

        if (f->start_line > line)
            break;
        if (f->chain_start_line >= 0) {
            if (f->start_line != f->chain_start_line)
                continue; /* branch bracket is part of the chain bracket */
            active_end = f->chain_end_line;
        } else {
            active_end = f->end_line;
        }
        if (line > active_end)
            continue;
        if (f->chain_start_line >= 0) {
            guide.col = f->chain_guide_col;
            if (line == f->chain_bottom_line)
                guide.kind = FOLD_GUIDE_BOTTOM;
            else if (line == f->chain_top_line)
                guide.kind = FOLD_GUIDE_TOP;
            else
                guide.kind = FOLD_GUIDE_VERTICAL;
        } else {
            guide.col = f->guide_col;
            if (line == f->guide_bottom_line)
                guide.kind = FOLD_GUIDE_BOTTOM;
            else if (line == f->guide_top_line)
                guide.kind = FOLD_GUIDE_TOP;
            else
                guide.kind = FOLD_GUIDE_VERTICAL;
        }
        j = 0;
        while (j < n && out[j].col < guide.col)
            j++;
        if (j < n && out[j].col == guide.col) {
            if (guide.kind == FOLD_GUIDE_TOP)
                out[j].kind = FOLD_GUIDE_TOP;
            else if (out[j].kind == FOLD_GUIDE_VERTICAL &&
                     guide.kind == FOLD_GUIDE_BOTTOM)
                out[j].kind = FOLD_GUIDE_BOTTOM;
            continue;
        }
        if (n >= max)
            continue;
        memmove(&out[j + 1], &out[j], (n - j) * sizeof(*out));
        out[j] = guide;
        n++;
    }
    return n;
}

bool buffer_fold_toggle(Buffer *b, int line)
{
    size_t idx;

    if (!b)
        return false;
    buffer_folds_ensure(b);
    idx = fold_lower_bound(b, line);
    if (idx < b->nfolds && b->folds[idx].start_line == line) {
        b->folds[idx].folded = !b->folds[idx].folded;
        fold_hides_rebuild(b);
        return true;
    }
    return false;
}

bool buffer_unfold_line(Buffer *b, int line)
{
    size_t i;
    bool changed = false;

    if (!b)
        return false;
    buffer_folds_ensure(b);
    for (i = 0; i < b->nfolds; i++) {
        FoldRange *f = &b->folds[i];

        if (f->start_line > line)
            break;
        if (f->folded && line > f->start_line && line <= f->end_line) {
            f->folded = false;
            changed = true;
        }
    }
    if (changed)
        fold_hides_rebuild(b);
    return changed;
}

bool buffer_line_visible(Buffer *b, int line)
{
    if (!b)
        return false;
    buffer_folds_ensure(b);
    return fold_hide_at(b, line) < 0;
}

int buffer_next_visible_line(Buffer *b, int line)
{
    int count;
    int idx;

    if (!b)
        return line;
    buffer_folds_ensure(b);
    count = (int)buf_line_count(b);
    if (line < 0)
        line = 0;
    if (line >= count)
        return count;
    idx = fold_hide_at(b, line);
    if (idx >= 0)
        line = b->fold_hides[idx].end + 1;
    return line > count ? count : line;
}

int buffer_prev_visible_line(Buffer *b, int line)
{
    int count;
    int idx;

    if (!b)
        return line;
    buffer_folds_ensure(b);
    count = (int)buf_line_count(b);
    if (line >= count)
        line = count - 1;
    if (line < 0)
        return -1;
    idx = fold_hide_at(b, line);
    if (idx >= 0)
        line = b->fold_hides[idx].start - 1;
    return line;
}

int buffer_visible_index(Buffer *b, int line)
{
    size_t i;
    int hidden = 0;

    if (!b)
        return line;
    buffer_folds_ensure(b);
    for (i = 0; i < b->nfold_hides; i++) {
        FoldHide *h = &b->fold_hides[i];
        int end;

        if (h->start >= line)
            break;
        end = h->end < line ? h->end : line - 1;
        if (end >= h->start)
            hidden += end - h->start + 1;
    }
    return line - hidden;
}

int buffer_visible_line_at(Buffer *b, int start_line, int offset)
{
    int count;
    int line;

    if (!b)
        return start_line + offset;
    buffer_folds_ensure(b);
    count = (int)buf_line_count(b);
    line = buffer_next_visible_line(b, start_line);
    while (offset > 0 && line < count) {
        line = buffer_next_visible_line(b, line + 1);
        offset--;
    }
    return line;
}

int buffer_visible_line_before(Buffer *b, int line, int steps)
{
    int cur = line;

    if (!b)
        return line - steps;
    buffer_folds_ensure(b);
    while (steps > 0) {
        int prev = buffer_prev_visible_line(b, cur - 1);

        if (prev < 0)
            return buffer_next_visible_line(b, 0);
        cur = prev;
        steps--;
    }
    return cur;
}

static void parse_source(Project *p, int file_index, const char *src, int len)
{
    Parser ps;
    Lexer lx;
    int i;

    lex_source(src, len, &lx);
    if (lx.count == 0) {
        lex_free(&lx);
        return;
    }
    memset(&ps, 0, sizeof(ps));
    ps.proj = p;
    ps.file_index = file_index;
    ps.src = src;
    ps.len = len;
    ps.t = lx.toks;
    ps.n = lx.count;
    ps.match = xmalloc((size_t)ps.n * sizeof(*ps.match));
    ps.depth = xmalloc((size_t)ps.n * sizeof(*ps.depth));
    ps.brace_scope = xcalloc((size_t)ps.n, sizeof(*ps.brace_scope));
    ps.kr_decl = xcalloc((size_t)ps.n, sizeof(*ps.kr_decl));

    compute_braces(&ps);
    for (i = 0; i < ps.n; i++) {
        if (tok_kind(&ps, i, TK_PREPROC))
        parse_macro(&ps, i);
    }
    parse_aggregates(&ps);
    parse_typedefs(&ps);
    parse_functions(&ps);
    parse_variables(&ps);

    free(ps.match);
    free(ps.depth);
    free(ps.brace_scope);
    free(ps.kr_decl);
    lex_free(&lx);
}

/* ------------------------------------------------------------------ */
/* Aggregate members (for editor completion)                           */
/* ------------------------------------------------------------------ */

void project_member_list_init(ProjectMemberList *l)
{
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

void project_member_list_free(ProjectMemberList *l)
{
    size_t i;
    for (i = 0; i < l->count; i++) {
        free(l->items[i].name);
        free(l->items[i].type);
        free(l->items[i].signature);
    }
    free(l->items);
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

static void member_list_add(ProjectMemberList *l, const char *name,
const char *type, const char *signature,
bool is_array, bool is_method, bool is_static,
bool is_type)
{
    size_t i;
    ProjectMember *m;

    if (!name || !*name)
    return;
    for (i = 0; i < l->count; i++) {
        if (strcmp(l->items[i].name, name) == 0)
        return;
    }
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 16;
        l->items = xrealloc(l->items, l->cap * sizeof(*l->items));
    }
    m = &l->items[l->count++];
    m->name = xstrdup(name);
    m->type = xstrdup(type ? type : "");
    m->signature = xstrdup(signature ? signature : name);
    m->is_array = is_array;
    m->is_method = is_method;
    m->is_static = is_static;
    m->is_type = is_type;
}

static bool type_word_qualifier(const char *s, size_t n)
{
    static const char *const words[] = {
        "const", "volatile", "static", "extern", "register", "auto",
        "restrict", "inline", "_Atomic", "mutable", "typename",
        "__restrict", "__restrict__"
    };
    size_t i;
    for (i = 0; i < SI_ARRAY_LEN(words); i++) {
        if (strlen(words[i]) == n && memcmp(words[i], s, n) == 0)
        return true;
    }
    return false;
}

static bool type_word_builtin(const char *s, size_t n)
{
    static const char *const words[] = {
        "void", "char", "short", "int", "long", "float", "double",
        "signed", "unsigned", "_Bool", "bool", "size_t", "ssize_t",
        "wchar_t", "ptrdiff_t", "intptr_t", "uintptr_t", "intmax_t",
        "uintmax_t", "int8_t", "int16_t", "int32_t", "int64_t",
        "uint8_t", "uint16_t", "uint32_t", "uint64_t", "off_t",
        "time_t", "clock_t", "FILE", "DIR", "pid_t", "mode_t", "uid_t",
        "gid_t", "socklen_t", "va_list", "stdint", "uint", "ulong",
        "uchar", "ushort"
    };
    size_t i;
    for (i = 0; i < SI_ARRAY_LEN(words); i++) {
        if (strlen(words[i]) == n && memcmp(words[i], s, n) == 0)
        return true;
    }
    return false;
}

static bool type_word_aggregate_keyword(const char *s, size_t n)
{
    static const char *const words[] = {
        "struct", "union", "enum", "class"
    };
    size_t i;
    for (i = 0; i < SI_ARRAY_LEN(words); i++) {
        if (strlen(words[i]) == n && memcmp(words[i], s, n) == 0)
        return true;
    }
    return false;
}

bool project_type_aggregate_key(const char *type_text,
char *out, size_t out_size)
{
    const char *p;
    const char *key = NULL;
    size_t key_len = 0;

    if (!type_text || !out || out_size == 0)
    return false;
    for (p = type_text; *p; p++) {
        if (*p == '{' || *p == '(')
        return false;
    }
    p = type_text;
    while (*p) {
        const char *start;
        size_t n;
        if (!isalpha((unsigned char)*p) && *p != '_') {
            p++;
            continue;
        }
        start = p;
        p++;
        while (isalnum((unsigned char)*p) || *p == '_')
        p++;
        n = (size_t)(p - start);
        if (type_word_qualifier(start, n) ||
        type_word_builtin(start, n) ||
        type_word_aggregate_keyword(start, n))
        continue;
        key = start;
        key_len = n;
    }
    if (!key || key_len == 0)
    return false;
    if (key_len >= out_size)
    key_len = out_size - 1;
    memcpy(out, key, key_len);
    out[key_len] = '\0';
    return true;
}

static bool tok_is_punct(const char *src, const Tok *t, char c)
{
    return t->kind == TK_PUNCT && t->len == 1 && src[t->start] == c;
}

static bool tok_is_scope(const char *src, const Tok *t)
{
    return t->kind == TK_PUNCT && t->len == 2 &&
    src[t->start] == ':' && src[t->start + 1] == ':';
}

static bool tok_is_arrow(const char *src, const Tok *t)
{
    return t->kind == TK_PUNCT && t->len == 2 &&
    src[t->start] == '-' && src[t->start + 1] == '>';
}

static bool tok_is_text(const char *src, const Tok *t, const char *text)
{
    size_t n = strlen(text);
    return (size_t)t->len == n && memcmp(src + t->start, text, n) == 0;
}

static bool tok_is_ident(const Tok *t)
{
    return t->kind == TK_IDENT;
}

static int tok_matching_brace(const char *src, const Tok *t, int n, int open)
{
    int i;
    int depth = 0;
    for (i = open; i < n; i++) {
        if (tok_is_punct(src, &t[i], '{'))
        depth++;
        else if (tok_is_punct(src, &t[i], '}')) {
            depth--;
            if (depth == 0)
            return i;
        }
    }
    return -1;
}

static int tok_find_symbol(const char *src, const Tok *t, int n,
const Symbol *s)
{
    int i;
    for (i = 0; i < n; i++) {
        if (t[i].line != s->line || t[i].col != s->col)
        continue;
        if (tok_is_text(src, &t[i], s->name))
        return i;
    }
    return -1;
}

static int *tok_depths(const char *src, const Tok *t, int n)
{
    int *depth = xmalloc((size_t)n * sizeof(*depth));
    int d = 0;
    int i;
    for (i = 0; i < n; i++) {
        depth[i] = d;
        if (tok_is_punct(src, &t[i], '{'))
        d++;
        else if (tok_is_punct(src, &t[i], '}') && d > 0)
        d--;
    }
    return depth;
}

static char *tok_range_text(const char *src, const Tok *t,
int start, int end)
{
    Str s;
    int i;

    str_init(&s);
    for (i = start; i <= end; i++) {
        if (i < 0 || t[i].len <= 0)
        continue;
        if (s.len > 0)
        str_putc(&s, ' ');
        str_append(&s, src + t[i].start, (size_t)t[i].len);
        if (s.len >= 190)
        break;
    }
    if (s.len == 0) {
        str_free(&s);
        return xstrdup("");
    }
    return s.data;
}

static bool member_type_suffix(const char *src, const Tok *t, int i)
{
    return tok_is_punct(src, &t[i], '*') || tok_is_punct(src, &t[i], '&') ||
    tok_is_text(src, &t[i], "const") ||
    tok_is_text(src, &t[i], "volatile") ||
    tok_is_text(src, &t[i], "restrict") ||
    tok_is_text(src, &t[i], "_Atomic") ||
    tok_is_text(src, &t[i], "__restrict") ||
    tok_is_text(src, &t[i], "__restrict__");
}

static int member_name_index(const char *src, const Tok *t, int start, int end)
{
    int i;
    int cut = end;
    int paren = 0;
    int brack = 0;
    int brace = 0;

    for (i = start; i < end; i++) {
        if (tok_is_punct(src, &t[i], '(')) {
            paren++;
        } else if (tok_is_punct(src, &t[i], ')') && paren > 0)
        {
            paren--;
        } else if (tok_is_punct(src, &t[i], '['))
        {
            brack++;
        } else if (tok_is_punct(src, &t[i], ']') && brack > 0)
        {
            brack--;
        } else if (tok_is_punct(src, &t[i], '{'))
        {
            brace++;
        } else if (tok_is_punct(src, &t[i], '}') && brace > 0)
        {
            brace--;
        } else if (paren == 0 && brack == 0 && brace == 0 &&
        (tok_is_punct(src, &t[i], '=') ||
        tok_is_punct(src, &t[i], ':')))
        {
            cut = i;
            break;
        }
    }
    i = cut - 1;
    while (i >= start && !tok_is_ident(&t[i]))
    i--;
    return i >= start ? i : -1;
}

static bool member_has_array(const char *src, const Tok *t, int name,
int end)
{
    int i;
    int paren = 0;
    int brack = 0;
    int brace = 0;

    for (i = name + 1; i < end; i++) {
        if (tok_is_punct(src, &t[i], '(')) {
            paren++;
        } else if (tok_is_punct(src, &t[i], ')') && paren > 0)
        {
            paren--;
        } else if (tok_is_punct(src, &t[i], '['))
        {
            if (paren == 0 && brace == 0)
            return true;
            brack++;
        } else if (tok_is_punct(src, &t[i], ']') && brack > 0)
        {
            brack--;
        } else if (tok_is_punct(src, &t[i], '{'))
        {
            brace++;
        } else if (tok_is_punct(src, &t[i], '}') && brace > 0)
        {
            brace--;
        } else if (paren == 0 && brack == 0 && brace == 0 &&
        (tok_is_punct(src, &t[i], '=') ||
        tok_is_punct(src, &t[i], ':')))
        {
            break;
        }
    }
    return false;
}

static void member_segment_add(const char *src, const Tok *t,
ProjectMemberList *out, int base_start,
int base_end, int seg, int end, bool first,
bool is_static)
{
    int name = member_name_index(src, t, seg, end);
    bool is_array;
    char *type;
    char *signature;
    char *name_text;

    if (name < 0)
    return;
    is_array = member_has_array(src, t, name, end);
    if (first) {
        type = tok_range_text(src, t, base_start, name - 1);
    } else {
        Str s;
        char *base = tok_range_text(src, t, base_start, base_end);
        char *prefix = tok_range_text(src, t, seg, name - 1);
        str_init(&s);
        if (base[0])
        str_puts(&s, base);
        if (prefix[0]) {
            if (s.len > 0)
            str_putc(&s, ' ');
            str_puts(&s, prefix);
        }
        free(base);
        free(prefix);
        if (s.len > 0) {
            type = s.data;
        } else {
            str_free(&s);
            type = xstrdup("");
        }
    }
    signature = tok_range_text(src, t, seg, name);
    name_text = tok_range_text(src, t, name, name);
    member_list_add(out, name_text, type, signature, is_array, false,
    is_static, false);
    free(name_text);
    free(type);
    free(signature);
}

static bool member_control_name(const char *src, const Tok *t, int i)
{
    static const char *const words[] = {
        "if", "for", "while", "switch", "return", "sizeof", "catch"
    };
    size_t k;
    for (k = 0; k < SI_ARRAY_LEN(words); k++) {
        if (tok_is_text(src, &t[i], words[k]))
        return true;
    }
    return false;
}

static char *member_return_type(const char *src, const Tok *t, int start,
int name)
{
    if (name <= start)
    return xstrdup("");
    return tok_range_text(src, t, start, name - 1);
}

static void process_member_statement(const char *src, const Tok *t, int n,
int start, int end,
ProjectMemberList *out)
{
    int i;
    int paren = 0;
    int brack = 0;
    int brace = 0;
    int eq = -1;
    int body_open = -1;
    int lparen = -1;
    int base_end;
    int first_end;
    int first_name;
    int seg;
    bool is_static = false;

    if (start >= end)
    return;
    if (tok_is_ident(&t[start]) &&
    (tok_is_text(src, &t[start], "public") ||
    tok_is_text(src, &t[start], "private") ||
    tok_is_text(src, &t[start], "protected")) &&
    start + 1 < end && tok_is_punct(src, &t[start + 1], ':'))
    {
        start += 2;
    }
    if (start >= end)
    return;
    if (tok_is_text(src, &t[start], "typedef") ||
    tok_is_text(src, &t[start], "using") ||
    tok_is_text(src, &t[start], "friend") ||
    tok_is_text(src, &t[start], "template"))
    return;

    for (i = start; i < end; i++) {
        if (tok_is_text(src, &t[i], "static"))
        is_static = true;
        if (tok_is_punct(src, &t[i], '(') || tok_is_punct(src, &t[i], '='))
        break;
    }

    for (i = start; i < end; i++) {
        if (tok_is_punct(src, &t[i], '(')) {
            paren++;
        } else if (tok_is_punct(src, &t[i], ')') && paren > 0)
        {
            paren--;
        } else if (tok_is_punct(src, &t[i], '['))
        {
            brack++;
        } else if (tok_is_punct(src, &t[i], ']') && brack > 0)
        {
            brack--;
        } else if (tok_is_punct(src, &t[i], '{'))
        {
            if (paren == 0 && brack == 0 && brace == 0 && body_open < 0)
            body_open = i;
            brace++;
        } else if (tok_is_punct(src, &t[i], '}') && brace > 0)
        {
            brace--;
        } else if (paren == 0 && brack == 0 && brace == 0 &&
        tok_is_punct(src, &t[i], '=') && eq < 0)
        {
            eq = i;
        }
    }

    if (body_open >= 0 && (eq < 0 || eq > body_open)) {
        int close = tok_matching_brace(src, t, n, body_open);
        int q;
        if (close < 0 || close >= end)
        return;
        if (tok_is_text(src, &t[start], "struct") ||
        tok_is_text(src, &t[start], "union") ||
        tok_is_text(src, &t[start], "class") ||
        tok_is_text(src, &t[start], "enum"))
        {
            int name = body_open - 1;
            while (name > start && !tok_is_ident(&t[name]))
            name--;
            if (name > start && tok_is_ident(&t[name])) {
                char *name_text = tok_range_text(src, t, name, name);
                char *signature =
                tok_range_text(src, t, start, body_open - 1);
                member_list_add(out, name_text, "", signature, false, false,
                false, true);
                free(signature);
                free(name_text);
            }
        }
        seg = close + 1;
        for (q = close + 1; q <= end; q++) {
            if (q == end || tok_is_punct(src, &t[q], ',') ||
            tok_is_punct(src, &t[q], ';'))
            {
                int name = member_name_index(src, t, seg, q);
                if (name >= 0) {
                    char *name_text = tok_range_text(src, t, name, name);
                    char *signature =
                    tok_range_text(src, t, seg, name);
                    member_list_add(out, name_text, "", signature, false,
                    false, false, false);
                    free(signature);
                    free(name_text);
                }
                seg = q + 1;
            }
        }
        return;
    }

    for (i = start; i < end; i++) {
        if (tok_is_punct(src, &t[i], '(')) {
            lparen = i;
            break;
        }
    }
    if (lparen >= 0 && (eq < 0 || lparen < eq)) {
        if (lparen + 2 < end && tok_is_punct(src, &t[lparen + 1], '*') &&
        tok_is_ident(&t[lparen + 2]))
        {
            char *name_text = tok_range_text(src, t, lparen + 2, lparen + 2);
            char *signature = tok_range_text(src, t, start, end - 1);
            member_list_add(out, name_text, "", signature, false, false,
            is_static, false);
            free(signature);
            free(name_text);
        } else if (lparen > start && tok_is_ident(&t[lparen - 1]) &&
        !member_control_name(src, t, lparen - 1))
        {
            char *name_text =
            tok_range_text(src, t, lparen - 1, lparen - 1);
            char *ret = member_return_type(src, t, start, lparen - 1);
            char *signature = tok_range_text(src, t, start, end - 1);
            member_list_add(out, name_text, ret, signature, false, true,
            is_static, false);
            free(ret);
            free(signature);
            free(name_text);
        }
        return;
    }

    first_end = end;
    for (i = start; i < end; i++) {
        if (tok_is_punct(src, &t[i], '(')) {
            paren++;
        } else if (tok_is_punct(src, &t[i], ')') && paren > 0)
        {
            paren--;
        } else if (tok_is_punct(src, &t[i], '['))
        {
            brack++;
        } else if (tok_is_punct(src, &t[i], ']') && brack > 0)
        {
            brack--;
        } else if (tok_is_punct(src, &t[i], '{'))
        {
            brace++;
        } else if (tok_is_punct(src, &t[i], '}') && brace > 0)
        {
            brace--;
        } else if (paren == 0 && brack == 0 && brace == 0 &&
        tok_is_punct(src, &t[i], ','))
        {
            first_end = i;
            break;
        }
    }
    first_name = member_name_index(src, t, start, first_end);
    if (first_name < 0)
    return;
    base_end = first_name - 1;
    while (base_end >= start && member_type_suffix(src, t, base_end))
    base_end--;

    seg = start;
    paren = brack = brace = 0;
    for (i = start; i <= end; i++) {
        bool split = i == end;
        if (!split) {
            if (tok_is_punct(src, &t[i], '(')) {
                paren++;
            } else if (tok_is_punct(src, &t[i], ')') && paren > 0)
            {
                paren--;
            } else if (tok_is_punct(src, &t[i], '['))
            {
                brack++;
            } else if (tok_is_punct(src, &t[i], ']') && brack > 0)
            {
                brack--;
            } else if (tok_is_punct(src, &t[i], '{'))
            {
                brace++;
            } else if (tok_is_punct(src, &t[i], '}') && brace > 0)
            {
                brace--;
            } else if (paren == 0 && brack == 0 && brace == 0 &&
            tok_is_punct(src, &t[i], ','))
            {
                split = true;
            }
        }
        if (split) {
            member_segment_add(src, t, out, start, base_end, seg, i,
            seg == start, is_static);
            seg = i + 1;
        }
    }
}

static void collect_members(const char *src, const Tok *t, int n,
int open, int close, ProjectMemberList *out)
{
    int i = open + 1;
    int stmt_start = open + 1;
    int paren = 0;
    int brack = 0;
    int brace = 0;

    while (i < close) {
        if (tok_is_punct(src, &t[i], '{') && brace == 0) {
            int q;
            bool eq_before = false;
            bool paren_before = false;
            int end = tok_matching_brace(src, t, n, i);
            for (q = stmt_start; q < i; q++) {
                if (tok_is_punct(src, &t[q], '='))
                eq_before = true;
                if (tok_is_punct(src, &t[q], '('))
                paren_before = true;
            }
            if (paren_before && !eq_before) {
                process_member_statement(src, t, n, stmt_start, i, out);
                i = end >= 0 ? end + 1 : close;
                stmt_start = i;
                continue;
            }
        }
        if (tok_is_punct(src, &t[i], '(')) {
            paren++;
        } else if (tok_is_punct(src, &t[i], ')') && paren > 0)
        {
            paren--;
        } else if (tok_is_punct(src, &t[i], '['))
        {
            brack++;
        } else if (tok_is_punct(src, &t[i], ']') && brack > 0)
        {
            brack--;
        } else if (tok_is_punct(src, &t[i], '{'))
        {
            brace++;
        } else if (tok_is_punct(src, &t[i], '}') && brace > 0)
        {
            brace--;
        } else if (paren == 0 && brack == 0 && brace == 0 &&
        tok_is_punct(src, &t[i], ';'))
        {
            process_member_statement(src, t, n, stmt_start, i, out);
            stmt_start = i + 1;
        }
        i++;
    }
}

static char *read_project_source(Project *p, int file_index, int *len_out)
{
    char *text = NULL;
    char *err = NULL;
    size_t len = 0;

    if (file_index < 0 || (size_t)file_index >= p->file_count)
    return NULL;
    if (!file_read_all(p->files[file_index].path, SI_MAX_FILE_SIZE,
    &text, &len, &err))
    {
        free(err);
        return NULL;
    }
    free(err);
    *len_out = (int)len;
    return text;
}

static bool aggregate_members_internal(Project *p, const char *key,
ProjectMemberList *out, int depth);

static bool collect_symbol_body(Project *p, const Symbol *s,
ProjectMemberList *out, int depth)
{
    char *src;
    int len = 0;
    Lexer lx;
    int sym_tok;
    int open = -1;
    int close;
    int i;

    src = read_project_source(p, s->file_index, &len);
    if (!src)
    return false;
    lex_source(src, len, &lx);
    sym_tok = tok_find_symbol(src, lx.toks, lx.count, s);
    if (sym_tok < 0) {
        lex_free(&lx);
        free(src);
        return false;
    }
    for (i = sym_tok + 1; i < lx.count; i++) {
        if (tok_is_punct(src, &lx.toks[i], ';'))
        break;
        if (tok_is_punct(src, &lx.toks[i], '}'))
        break;
        if (tok_is_punct(src, &lx.toks[i], '{')) {
            open = i;
            break;
        }
    }
    if (open < 0) {
        lex_free(&lx);
        free(src);
        return false;
    }
    close = tok_matching_brace(src, lx.toks, lx.count, open);
    if (close < 0) {
        lex_free(&lx);
        free(src);
        return false;
    }
    collect_members(src, lx.toks, lx.count, open, close, out);
    if (s->kind == SYM_CLASS || s->kind == SYM_STRUCT) {
        int colon = -1;
        int angle = 0;
        int k;
        for (k = sym_tok + 1; k < open; k++) {
            if (tok_is_punct(src, &lx.toks[k], '<')) {
                angle++;
            } else if (tok_is_punct(src, &lx.toks[k], '>') && angle > 0)
            {
                angle--;
            } else if (angle == 0 && tok_is_punct(src, &lx.toks[k], ':'))
            {
                colon = k;
                break;
            }
        }
        if (colon >= 0) {
            int seg = colon + 1;
            angle = 0;
            for (k = colon + 1; k <= open; k++) {
                bool split = k == open;
                if (!split) {
                    if (tok_is_punct(src, &lx.toks[k], '<')) {
                        angle++;
                    } else if (tok_is_punct(src, &lx.toks[k], '>') &&
                    angle > 0)
                    {
                        angle--;
                    } else if (angle == 0 &&
                    tok_is_punct(src, &lx.toks[k], ','))
                    {
                        split = true;
                    }
                }
                if (split) {
                    int q = k - 1;
                    while (q >= seg && !tok_is_ident(&lx.toks[q]))
                    q--;
                    if (q >= seg) {
                        char *base = tok_range_text(src, lx.toks, q, q);
                        aggregate_members_internal(p, base, out, depth + 1);
                        free(base);
                    }
                    seg = k + 1;
                }
            }
        }
    }
    lex_free(&lx);
    free(src);
    return true;
}

static bool collect_typedef_body(Project *p, const Symbol *s,
ProjectMemberList *out, int depth)
{
    char *src;
    int len = 0;
    Lexer lx;
    int *tdepth;
    int alias;
    int adepth;
    int start = -1;
    int end = -1;
    int i;
    bool found = false;

    src = read_project_source(p, s->file_index, &len);
    if (!src)
    return false;
    lex_source(src, len, &lx);
    alias = tok_find_symbol(src, lx.toks, lx.count, s);
    if (alias < 0) {
        lex_free(&lx);
        free(src);
        return false;
    }
    tdepth = tok_depths(src, lx.toks, lx.count);
    adepth = tdepth[alias];
    for (i = alias - 1; i >= 0; i--) {
        if (tdepth[i] < adepth)
        break;
        if (tdepth[i] == adepth && tok_is_punct(src, &lx.toks[i], ';'))
        break;
        if (tdepth[i] == adepth &&
        (tok_is_text(src, &lx.toks[i], "typedef") ||
        tok_is_text(src, &lx.toks[i], "using")))
        {
            start = i;
            break;
        }
    }
    if (start >= 0) {
        for (i = alias + 1; i < lx.count; i++) {
            if (tdepth[i] < adepth)
            break;
            if (tdepth[i] == adepth && tok_is_punct(src, &lx.toks[i], ';')) {
                end = i;
                break;
            }
        }
    }
    if (start >= 0 && end > start) {
        for (i = start + 1; i < alias; i++) {
            int open;
            int close;
            int j;
            if (!(tok_is_text(src, &lx.toks[i], "struct") ||
            tok_is_text(src, &lx.toks[i], "union") ||
            tok_is_text(src, &lx.toks[i], "class")))
            continue;
            j = i + 1;
            if (j < alias && tok_is_ident(&lx.toks[j]))
            j++;
            if (j >= alias || !tok_is_punct(src, &lx.toks[j], '{'))
            continue;
            open = j;
            close = tok_matching_brace(src, lx.toks, lx.count, open);
            if (close < 0 || close > alias)
            continue;
            collect_members(src, lx.toks, lx.count, open, close, out);
            found = true;
            break;
        }
        if (!found) {
            bool using_alias =
            tok_is_text(src, &lx.toks[start], "using");
            int scan_start = alias - 1;
            int scan_end = start;
            if (using_alias) {
                int eq = -1;
                for (i = alias + 1; i < end; i++) {
                    if (tok_is_punct(src, &lx.toks[i], '=')) {
                        eq = i;
                        break;
                    }
                }
                if (eq >= 0) {
                    scan_start = end - 1;
                    scan_end = eq;
                } else {
                    scan_start = scan_end;
                }
            }
            for (i = scan_start; i > scan_end; i--) {
                const char *text;
                size_t n;
                char *type;
                if (!tok_is_ident(&lx.toks[i]))
                continue;
                text = src + lx.toks[i].start;
                n = (size_t)lx.toks[i].len;
                if (type_word_qualifier(text, n) ||
                type_word_aggregate_keyword(text, n) ||
                type_word_builtin(text, n))
                continue;
                type = xstrndup(text, n);
                found = aggregate_members_internal(p, type, out,
                depth + 1);
                free(type);
                break;
            }
        }
    }
    free(tdepth);
    lex_free(&lx);
    free(src);
    return found;
}

static bool aggregate_members_internal(Project *p, const char *key,
ProjectMemberList *out, int depth)
{
    IntList ids;
    size_t i;
    bool found = false;

    if (depth > 8 || !key || !*key)
    return false;
    intlist_init(&ids);
    project_find_symbols(p, key, &ids);
    for (i = 0; i < ids.count; i++) {
        Symbol *s = &p->syms[ids.items[i]];
        if (s->kind == SYM_STRUCT || s->kind == SYM_UNION ||
        s->kind == SYM_CLASS)
        {
            if (collect_symbol_body(p, s, out, depth))
            found = true;
        } else if (s->kind == SYM_TYPEDEF)
        {
            if (collect_typedef_body(p, s, out, depth))
            found = true;
        }
    }
    intlist_free(&ids);
    return found;
}

bool project_aggregate_members(Project *p, const char *key,
ProjectMemberList *out)
{
    return aggregate_members_internal(p, key, out, 0);
}

/* ------------------------------------------------------------------ */
/* Project scan                                                        */
/* ------------------------------------------------------------------ */

static bool hidden_name(const char *name)
{
    return name[0] == '.';
}

/*
* Build-output directory names are only skipped near the project root.
* Deep directories with these names can be real code:
* Linux has drivers/target and tools/build.  A top-level repo/build or
* crate/target is almost always generated output.
*/
static bool skip_dir_name(const char *name, int depth)
{
    static const char *const always[] = {
        "node_modules", "__pycache__", "cmake-build-debug",
        "cmake-build-release", "CMakeFiles"
    };
    static const char *const near_root[] = {
        "build", "out", "target", "dist"
    };
    size_t i;
    if (hidden_name(name))
    return true;
    for (i = 0; i < SI_ARRAY_LEN(always); i++) {
        if (strcmp(name, always[i]) == 0)
        return true;
    }
    if (depth <= 2) {
        for (i = 0; i < SI_ARRAY_LEN(near_root); i++) {
            if (strcmp(name, near_root[i]) == 0)
            return true;
        }
    }
    return false;
}

static void project_add_file(Project *p, const char *abs, const char *rel)
{
    ProjectFile *f;
    if (p->file_count >= SI_MAX_PROJECT_FILES)
    return;
    if (p->file_count == p->file_cap) {
        p->file_cap = p->file_cap ? p->file_cap * 2 : 128;
        p->files = xrealloc(p->files,
        p->file_cap * sizeof(*p->files));
    }
    f = &p->files[p->file_count++];
    memset(f, 0, sizeof(*f));
    /*
    * abs is already absolute: scan_dir started from path_abs(root).
    * Calling realpath/_fullpath for every file was a measurable startup
    * cost for trees with tens of thousands of entries.
    */
    f->path = xstrdup(abs);
    path_to_slashes(f->path);
    f->rel = xstrdup(rel);
    f->name = xstrdup(path_basename(abs));
    f->size = 0;
}

static void scan_dir(Project *p, const char *abs, const char *rel,
int depth)
{
    DirIter *it;
    DirEntry ent;

    if (depth > 64 || p->file_count >= SI_MAX_PROJECT_FILES)
    return;
    if (depth > p->scan_depth)
    p->scan_depth = depth;
    it = dir_open(abs);
    if (!it)
    return;
    while (dir_next(it, &ent)) {
        char *child_abs;
        char *child_rel;
        if (hidden_name(ent.name))
        continue;
        if (ent.is_symlink && ent.is_dir)
        continue;
        child_abs = path_join(abs, ent.name);
        child_rel = rel && *rel ? xasprintf("%s/%s", rel, ent.name)
        : xstrdup(ent.name);
        if (ent.is_dir) {
            if (!skip_dir_name(ent.name, depth + 1))
            scan_dir(p, child_abs, child_rel, depth + 1);
        } else if (has_source_ext(ent.name))
        {
            path_to_slashes(child_rel);
            project_add_file(p, child_abs, child_rel);
        }
        free(child_abs);
        free(child_rel);
        if (p->file_count >= SI_MAX_PROJECT_FILES)
        break;
    }
    dir_close(it);
}

static int cmp_project_file(const void *a, const void *b)
{
    const ProjectFile *fa = a;
    const ProjectFile *fb = b;
    int c = str_icmp(fa->rel, fb->rel);

    /* Keep the order deterministic for names that differ only by case. */
    return c ? c : strcmp(fa->rel, fb->rel);
}

/*
 * A typedef may name a function type rather than a variable type:
 *   typedef int fn_t(void);
 *   fn_t handler;
 * The second line declares a function, but the variable parser sees a plain
 * type name followed by an identifier.  Reclassify such declarations as
 * prototypes after every file has been parsed; otherwise a foreign header
 * declaration shadows the real function in CALL FLOW and hides [ref] sites.
 */
static bool ft_skip_word(const char *s, size_t len)
{
    static const char *const words[] = {
        "extern", "static", "const", "volatile", "register", "inline",
        "__inline", "__inline__", "auto", "restrict", "__restrict",
        "__restrict__", "signed", "unsigned", "_Atomic", "typename"
    };
    size_t i;

    for (i = 0; i < SI_ARRAY_LEN(words); i++) {
        size_t n = strlen(words[i]);
        if (n == len && memcmp(s, words[i], n) == 0)
            return true;
    }
    return false;
}

static bool typedef_is_function_type(const Symbol *t)
{
    const char *sig = t->signature;
    const char *p = sig;
    const char *before;
    const char *after;
    size_t n = strlen(t->name);

    if (!sig || n == 0)
        return false;
    while ((p = strstr(p, t->name)) != NULL) {
        if ((p == sig || !ident_char((unsigned char)p[-1])) &&
            !ident_char((unsigned char)p[n]))
            break;
        p++;
    }
    if (!p)
        return false;
    before = p;
    while (before > sig && (before[-1] == ' ' || before[-1] == '\t'))
        before--;
    after = p + n;
    while (*after == ' ' || *after == '\t')
        after++;
    if (*after == '(')
        return before == sig || before[-1] != '*';
    if (*after == ')' && before > sig && before[-1] == '(') {
        after++;
        while (*after == ' ' || *after == '\t')
            after++;
        return *after == '(';
    }
    return false;
}

static int cmp_typedef_ptr(const void *a, const void *b)
{
    const Symbol *sa = *(Symbol *const *)a;
    const Symbol *sb = *(Symbol *const *)b;

    return strcmp(sa->name, sb->name);
}

static bool typedef_name_in(Symbol **types, size_t ntypes, const char *name)
{
    size_t lo = 0;
    size_t hi = ntypes;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strcmp(types[mid]->name, name);
        if (c < 0)
            lo = mid + 1;
        else if (c > 0)
            hi = mid;
        else
            return true;
    }
    return false;
}

static bool variable_is_function_typedef(const Symbol *s, Symbol **types,
                                         size_t ntypes)
{
    const char *p = s->signature;
    const char *type_start;
    const char *rest;
    const char *vname;
    bool aggregate = false;
    char name[256];
    size_t len;
    size_t nlen;

    if (!p || !*p)
        return false;
    for (;;) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p || (!isalpha((unsigned char)*p) && *p != '_'))
            return false;
        type_start = p;
        while (*p && ident_char((unsigned char)*p))
            p++;
        len = (size_t)(p - type_start);
        if (len == 6 && memcmp(type_start, "struct", 6) == 0) {
            aggregate = true;
            continue;
        }
        if (len == 5 && memcmp(type_start, "union", 5) == 0) {
            aggregate = true;
            continue;
        }
        if (len == 4 && memcmp(type_start, "enum", 4) == 0) {
            aggregate = true;
            continue;
        }
        if (len == 5 && memcmp(type_start, "class", 5) == 0) {
            aggregate = true;
            continue;
        }
        if (ft_skip_word(type_start, len))
            continue;
        if (aggregate)
            return false;
        if (len >= sizeof(name))
            return false;
        memcpy(name, type_start, len);
        name[len] = '\0';
        rest = p;
        break;
    }

    nlen = strlen(s->name);
    vname = rest;
    while ((vname = strstr(vname, s->name)) != NULL) {
        if ((vname == rest || !ident_char((unsigned char)vname[-1])) &&
            !ident_char((unsigned char)vname[nlen]))
            break;
        vname++;
    }
    if (!vname)
        return false;
    for (p = rest; p < vname; p++) {
        if (*p == '*' || *p == '(')
            return false;
    }
    return typedef_name_in(types, ntypes, name);
}

static void project_reclassify_function_typedefs(Project *p)
{
    Symbol **types;
    size_t ntypes = 0;
    size_t i;

    types = xmalloc((p->sym_count ? p->sym_count : 1) * sizeof(*types));
    for (i = 0; i < p->sym_count; i++) {
        if (p->syms[i].kind == SYM_TYPEDEF &&
            typedef_is_function_type(&p->syms[i]))
            types[ntypes++] = &p->syms[i];
    }
    if (ntypes > 1)
        qsort(types, ntypes, sizeof(*types), cmp_typedef_ptr);
    if (ntypes > 0) {
        for (i = 0; i < p->sym_count; i++) {
            if (p->syms[i].kind == SYM_VARIABLE &&
                variable_is_function_typedef(&p->syms[i], types, ntypes))
                p->syms[i].kind = SYM_PROTOTYPE;
        }
    }
    free(types);
}

static int cmp_symbol(const void *a, const void *b)
{
    const Symbol *sa = a;
    const Symbol *sb = b;
    int c;
    if (sa->file_index != sb->file_index)
    return sa->file_index - sb->file_index;
    if (sa->line != sb->line)
    return sa->line - sb->line;
    if (sa->col != sb->col)
    return sa->col - sb->col;
    c = (int)sa->kind - (int)sb->kind;
    if (c)
    return c;
    return strcmp(sa->name, sb->name);
}

static void project_dedup_symbols(Project *p)
{
    size_t i;
    size_t out = 0;
    for (i = 0; i < p->sym_count; i++) {
        if (out > 0) {
            Symbol *prev = &p->syms[out - 1];
            Symbol *cur = &p->syms[i];
            if (prev->file_index == cur->file_index &&
            prev->line == cur->line && prev->col == cur->col &&
            prev->kind == cur->kind &&
            strcmp(prev->name, cur->name) == 0)
            {
                free(cur->name);
                free(cur->signature);
                continue;
            }
        }
        if (out != i)
        p->syms[out] = p->syms[i];
        out++;
    }
    p->sym_count = out;
}

static void project_assign_ranges(Project *p)
{
    size_t fi;
    size_t si = 0;
    for (fi = 0; fi < p->file_count; fi++) {
        size_t start = si;
        while (si < p->sym_count &&
        p->syms[si].file_index == (int)fi)
        si++;
        p->files[fi].sym_start = (int)start;
        p->files[fi].sym_count = (int)(si - start);
    }
}

static void project_warn(Project *p, const char *fmt, ...)
{
    va_list ap;
    Str s;
    str_init(&s);
    va_start(ap, fmt);
    str_vprintf(&s, fmt, ap);
    va_end(ap);
    free(p->last_warning);
    p->last_warning = s.data;
    p->warnings++;
}

bool project_load(Project *p, const char *root, ProjectProgress progress,
void *ud, char **err)
{
    size_t i;
    char *abs;

    if (err)
    *err = NULL;
    memset(p, 0, sizeof(*p));
    if (!root || !*root) {
        if (err)
        *err = xstrdup("no project directory given");
        return false;
    }
    abs = path_abs(root);
    if (!path_is_dir(abs)) {
        if (err)
        *err = xasprintf("not a directory: %s", root);
        free(abs);
        return false;
    }
    p->root = abs;
    if (progress && !progress(ud, 0, 0, "scanning directory...")) {
        project_free(p);
        if (err)
        *err = xstrdup("indexing cancelled");
        return false;
    }
    scan_dir(p, p->root, "", 0);
    if (p->file_count == 0)
    project_warn(p, "no C/C++ source files found under %s", root);
    if (p->file_count >= SI_MAX_PROJECT_FILES)
    project_warn(p, "file limit %d reached; some files were skipped",
    SI_MAX_PROJECT_FILES);

    if (p->file_count > 1)
    qsort(p->files, p->file_count, sizeof(*p->files), cmp_project_file);
    for (i = 0; i < p->file_count; i++) {
        char *text = NULL;
        size_t len = 0;
        char *rerr = NULL;
        long long fsize = 0;
        long long fmtime = 0;
        if (path_stat_info(p->files[i].path, &fsize, &fmtime)) {
            p->files[i].size = (size_t)fsize;
            p->files[i].mtime = fmtime;
        }
        if (!file_read_all(p->files[i].path, SI_MAX_FILE_SIZE, &text, &len,
        &rerr))
        {
            project_warn(p, "%s", rerr ? rerr : "cannot read file");
            free(rerr);
            continue;
        }
        if (len && memchr(text, '\0', len)) {
            project_warn(p, "skipped binary file: %s", p->files[i].rel);
            free(text);
            continue;
        }
        p->files[i].size = len;
        parse_source(p, (int)i, text, (int)len);
        free(text);
        if (progress &&
        !progress(ud, i + 1, p->sym_count, p->files[i].rel))
        {
            project_free(p);
            if (err)
            *err = xstrdup("indexing cancelled");
            return false;
        }
    }

    project_reclassify_function_typedefs(p);
    if (p->sym_count > 1)
    qsort(p->syms, p->sym_count, sizeof(*p->syms), cmp_symbol);
    project_dedup_symbols(p);
    project_assign_ranges(p);
    return true;
}

void project_free(Project *p)
{
    size_t i;
    if (!p)
    return;
    for (i = 0; i < p->file_count; i++) {
        free(p->files[i].path);
        free(p->files[i].rel);
        free(p->files[i].name);
    }
    free(p->files);
    for (i = 0; i < p->sym_count; i++) {
        free(p->syms[i].name);
        free(p->syms[i].signature);
    }
    free(p->syms);
    free(p->root);
    free(p->last_warning);
    if (p->call_graph) {
        callgraph_free(p->call_graph);
        free(p->call_graph);
    }
    free(p->var_uses);
    memset(p, 0, sizeof(*p));
}

/* ------------------------------------------------------------------ */
/* On-disk project cache                                               */
/* ------------------------------------------------------------------ */

#define SI_CACHE_MAGIC "SICACH2\0"
#define SI_CACHE_VERSION 10u

static bool cache_write(FILE *f, const void *data, size_t len)
{
    return len == 0 || fwrite(data, 1, len, f) == len;
}

static bool cache_u32(FILE *f, uint32_t v)
{
    return cache_write(f, &v, sizeof(v));
}

static bool cache_i32(FILE *f, int32_t v)
{
    return cache_write(f, &v, sizeof(v));
}

static bool cache_u64(FILE *f, uint64_t v)
{
    return cache_write(f, &v, sizeof(v));
}

static bool cache_i64(FILE *f, int64_t v)
{
    return cache_write(f, &v, sizeof(v));
}

static bool cache_str(FILE *f, const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n > 0x00FFFFFFu)
    return false;
    return cache_u32(f, (uint32_t)n) &&
    cache_write(f, s ? s : "", n);
}

static bool cache_rd(FILE *f, void *data, size_t len)
{
    return len == 0 || fread(data, 1, len, f) == len;
}

static bool cache_rd_u32(FILE *f, uint32_t *v)
{
    return cache_rd(f, v, sizeof(*v));
}

static bool cache_rd_i32(FILE *f, int32_t *v)
{
    return cache_rd(f, v, sizeof(*v));
}

static bool cache_rd_u64(FILE *f, uint64_t *v)
{
    return cache_rd(f, v, sizeof(*v));
}

static bool cache_rd_i64(FILE *f, int64_t *v)
{
    return cache_rd(f, v, sizeof(*v));
}

static char *cache_rd_str(FILE *f)
{
    uint32_t n;
    char *s;
    if (!cache_rd_u32(f, &n) || n > 4u * 1024u * 1024u)
    return NULL;
    s = xmalloc((size_t)n + 1);
    if (!cache_rd(f, s, n)) {
        free(s);
        return NULL;
    }
    s[n] = '\0';
    return s;
}

bool project_cache_save(const Project *p, char **err)
{
    char *path;
    char *tmp;
    FILE *f;
    uint32_t flags = p->relations_ready ? 1u : 0u;
    size_t i;
    bool ok = true;

    if (err)
    *err = NULL;
    if (!p || !p->root)
    return false;
    path = path_join(p->root, ".si-index");
    tmp = xasprintf("%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f) {
        if (err)
        *err = xasprintf("cannot write %s", tmp);
        free(path);
        free(tmp);
        return false;
    }
    ok = cache_write(f, SI_CACHE_MAGIC, 8) &&
    cache_u32(f, SI_CACHE_VERSION) &&
    cache_u32(f, flags) &&
    cache_i32(f, (int32_t)p->scan_depth) &&
    cache_u32(f, (uint32_t)p->file_count) &&
    cache_u32(f, (uint32_t)p->sym_count) &&
    cache_u32(f, (uint32_t)p->var_use_count) &&
    cache_u32(f, (uint32_t)(p->call_graph ? p->call_graph->count : 0));

    for (i = 0; ok && i < p->file_count; i++) {
        const ProjectFile *pf = &p->files[i];
        ok = cache_str(f, pf->rel) &&
        cache_u64(f, (uint64_t)pf->size) &&
        cache_i64(f, (int64_t)pf->mtime) &&
        cache_i32(f, (int32_t)pf->sym_start) &&
        cache_i32(f, (int32_t)pf->sym_count);
    }
    for (i = 0; ok && i < p->sym_count; i++) {
        const Symbol *s = &p->syms[i];
        ok = cache_str(f, s->name) &&
        cache_str(f, s->signature) &&
        cache_i32(f, (int32_t)s->kind) &&
        cache_i32(f, (int32_t)s->file_index) &&
        cache_i32(f, (int32_t)s->line) &&
        cache_i32(f, (int32_t)s->col) &&
        cache_i32(f, (int32_t)s->end_line);
    }
    if (ok && p->call_graph) {
        for (i = 0; i < p->call_graph->count; i++) {
            const CallEdge *e = &p->call_graph->items[i];
            ok = cache_i32(f, e->caller) &&
            cache_i32(f, e->callee) &&
            cache_i32(f, e->file_index) &&
            cache_i32(f, e->line) &&
            cache_i32(f, e->col) &&
            cache_u32(f, e->is_reference ? 1u : 0u) &&
            cache_u32(f, e->is_indirect ? 1u : 0u);
        }
    }
    for (i = 0; ok && i < p->var_use_count; i++) {
        const VarUse *v = &p->var_uses[i];
        ok = cache_i32(f, v->variable) &&
        cache_i32(f, v->function) &&
        cache_i32(f, v->file_index) &&
        cache_i32(f, v->line) &&
        cache_i32(f, v->col);
    }
    if (ok && fflush(f) != 0)
    ok = false;
    if (fclose(f) != 0)
    ok = false;
    if (ok) {
#if defined(_WIN32)
        remove(path);
#endif
        if (rename(tmp, path) != 0)
        ok = false;
    }
    if (!ok) {
        remove(tmp);
        if (err && !*err)
        *err = xasprintf("cannot write project cache");
    }
    free(path);
    free(tmp);
    return ok;
}

static bool project_cache_load(Project *p, const char *root,
ProjectProgress progress, void *ud)
{
    char *path = path_join(root, ".si-index");
    FILE *f = fopen(path, "rb");
    char magic[8];
    uint32_t version;
    uint32_t flags;
    int32_t scan_depth;
    uint32_t nfiles;
    uint32_t nsyms;
    uint32_t nvars;
    uint32_t nedges;
    uint32_t i;
    bool ok = true;

    free(path);
    memset(p, 0, sizeof(*p));
    if (!f)
    return false;
    if (!cache_rd(f, magic, 8) ||
    memcmp(magic, SI_CACHE_MAGIC, 8) != 0 ||
    !cache_rd_u32(f, &version) || version != SI_CACHE_VERSION ||
    !cache_rd_u32(f, &flags) ||
    !cache_rd_i32(f, &scan_depth) ||
    !cache_rd_u32(f, &nfiles) ||
    !cache_rd_u32(f, &nsyms) ||
    !cache_rd_u32(f, &nvars) ||
    !cache_rd_u32(f, &nedges))
    {
        fclose(f);
        return false;
    }
    if (nfiles > SI_MAX_PROJECT_FILES || nsyms > SI_MAX_SYMBOLS ||
    nvars > SI_MAX_VAR_USES)
    ok = false;

    if (progress)
    progress(ud, 0, 0, "reading .si-index");
    p->root = xstrdup(root);
    p->scan_depth = scan_depth;
    if (ok && nfiles) {
        p->files = xcalloc(nfiles, sizeof(*p->files));
        p->file_count = nfiles;
        p->file_cap = nfiles;
    }
    for (i = 0; ok && i < nfiles; i++) {
        uint64_t size;
        int64_t mtime;
        int32_t sym_start;
        int32_t sym_count;
        char *rel = cache_rd_str(f);
        long long actual_size = 0;
        long long actual_mtime = 0;
        if (!rel) {
            ok = false;
            break;
        }
        if (!cache_rd_u64(f, &size) || !cache_rd_i64(f, &mtime) ||
        !cache_rd_i32(f, &sym_start) || !cache_rd_i32(f, &sym_count))
        {
            free(rel);
            ok = false;
            break;
        }
        p->files[i].rel = rel;
        p->files[i].path = path_join(root, rel);
        path_to_slashes(p->files[i].path);
        p->files[i].name = xstrdup(path_basename(p->files[i].path));
        p->files[i].size = (size_t)size;
        p->files[i].mtime = (long long)mtime;
        p->files[i].sym_start = sym_start;
        p->files[i].sym_count = sym_count;
        if (!path_stat_info(p->files[i].path, &actual_size,
        &actual_mtime) ||
        actual_size != (long long)size ||
        actual_mtime != (long long)mtime)
        {
            ok = false;
            break;
        }
        if (progress && (i % 128) == 0)
        progress(ud, i, 0, "reading .si-index");
    }
    if (ok && nsyms) {
        p->syms = xcalloc(nsyms, sizeof(*p->syms));
        p->sym_count = nsyms;
        p->sym_cap = nsyms;
    }
    for (i = 0; ok && i < nsyms; i++) {
        int32_t kind;
        int32_t fi;
        int32_t line;
        int32_t col;
        int32_t end_line;
        char *name = cache_rd_str(f);
        char *sig = cache_rd_str(f);
        if (!name || !sig ||
        !cache_rd_i32(f, &kind) || !cache_rd_i32(f, &fi) ||
        !cache_rd_i32(f, &line) || !cache_rd_i32(f, &col) ||
        !cache_rd_i32(f, &end_line))
        {
            free(name);
            free(sig);
            ok = false;
            break;
        }
        p->syms[i].name = name;
        p->syms[i].signature = sig;
        p->syms[i].kind = (SymbolKind)kind;
        p->syms[i].file_index = fi;
        p->syms[i].line = line;
        p->syms[i].col = col;
        p->syms[i].end_line = end_line;
        if (progress && (i % 2048) == 0)
        progress(ud, nfiles, i, "reading .si-index");
    }
    if (ok) {
        p->call_graph = xcalloc(1, sizeof(*p->call_graph));
        for (i = 0; i < nedges; i++) {
            int32_t caller, callee, fi, line, col;
            uint32_t is_reference;
            uint32_t is_indirect;
            if (!cache_rd_i32(f, &caller) || !cache_rd_i32(f, &callee) ||
            !cache_rd_i32(f, &fi) || !cache_rd_i32(f, &line) ||
            !cache_rd_i32(f, &col) ||
            !cache_rd_u32(f, &is_reference) ||
            !cache_rd_u32(f, &is_indirect))
            {
                ok = false;
                break;
            }
            callgraph_add(p->call_graph, caller, callee, fi, line, col,
            is_reference != 0, is_indirect != 0);
            if (progress && (i % 4096) == 0)
            progress(ud, nfiles, nsyms, "reading .si-index");
        }
    }
    if (ok && nvars) {
        p->var_uses = xcalloc(nvars, sizeof(*p->var_uses));
        p->var_use_count = nvars;
        p->var_use_cap = nvars;
    }
    for (i = 0; ok && i < nvars; i++) {
        int32_t variable, function, fi, line, col;
        if (!cache_rd_i32(f, &variable) ||
        !cache_rd_i32(f, &function) ||
        !cache_rd_i32(f, &fi) ||
        !cache_rd_i32(f, &line) ||
        !cache_rd_i32(f, &col))
        {
            ok = false;
            break;
        }
        p->var_uses[i].variable = variable;
        p->var_uses[i].function = function;
        p->var_uses[i].file_index = fi;
        p->var_uses[i].line = line;
        p->var_uses[i].col = col;
        if (progress && (i % 4096) == 0)
        progress(ud, nfiles, nsyms, "reading .si-index");
    }
    fclose(f);
    if (!ok) {
        project_free(p);
        return false;
    }
    p->relations_ready = (flags & 1u) != 0;
    return true;
}

bool project_load_cached(Project *p, const char *root,
ProjectProgress progress, void *ud, char **err,
bool *from_cache)
{
    if (from_cache)
    *from_cache = false;
    if (project_cache_load(p, root, progress, ud)) {
        if (from_cache)
        *from_cache = true;
        if (err)
        *err = NULL;
        return true;
    }
    return project_load(p, root, progress, ud, err);
}

/* ------------------------------------------------------------------ */
/* Queries                                                             */
/* ------------------------------------------------------------------ */

void project_file_symbols(Project *p, int file_index, IntList *out)
{
    int i;
    if (file_index < 0 || (size_t)file_index >= p->file_count)
    return;
    for (i = 0; i < p->files[file_index].sym_count; i++)
    intlist_push(out, p->files[file_index].sym_start + i);
}

void project_find_symbols(Project *p, const char *name, IntList *out)
{
    size_t i;
    if (!name || !*name)
    return;
    for (i = 0; i < p->sym_count; i++) {
        if (strcmp(p->syms[i].name, name) == 0)
        intlist_push(out, (int)i);
    }
}

void project_search_symbols(Project *p, const char *query, IntList *out)
{
    size_t i;
    if (!query || !*query)
    return;
    for (i = 0; i < p->sym_count; i++) {
        if (str_icontains(p->syms[i].name, query)) {
            intlist_push(out, (int)i);
            if (out->count >= 1000)
            break;
        }
    }
}

static char *line_preview(const char *src, int len, int start, int end)
{
    char *raw;
    char *trim;
    size_t n;
    (void)len;
    if (end < start)
    end = start;
    n = (size_t)(end - start);
    if (n > 240)
    n = 240;
    raw = xstrndup(src + start, n);
    trim = str_trim_dup(raw, strlen(raw));
    free(raw);
    return trim;
}

int project_find_file_by_rel(Project *p, const char *rel)
{
    size_t i;
    const char *q = rel;
    if (!rel || !*rel)
    return -1;
    while (q[0] == '.' && (q[1] == '/' || q[1] == '\\'))
    q += 2;
    if (!*q)
    return -1;
    for (i = 0; i < p->file_count; i++) {
        if (strcmp(p->files[i].rel, q) == 0)
        return (int)i;
    }
    for (i = 0; i < p->file_count; i++) {
        size_t rl = strlen(p->files[i].rel);
        size_t ql = strlen(q);
        if (ql <= rl && strcmp(p->files[i].rel + (rl - ql), q) == 0 &&
        (rl == ql || p->files[i].rel[rl - ql - 1] == '/'))
        return (int)i;
        if (strcmp(p->files[i].name, q) == 0)
        return (int)i;
    }
    return -1;
}

int project_file_index_of_path(Project *p, const char *path)
{
    size_t i;
    char *abs;
    if (!path)
    return -1;
    abs = path_abs(path);
    path_to_slashes(abs);
    for (i = 0; i < p->file_count; i++) {
        if (strcmp(p->files[i].path, abs) == 0) {
            free(abs);
            return (int)i;
        }
    }
    free(abs);
    return -1;
}

void project_find_refs(Project *p, const char *name, LocationList *out)
{
    size_t fi;
    size_t nl = strlen(name);
    if (!name || !*name)
    return;

    for (fi = 0; fi < p->file_count && out->count < SI_MAX_REFS; fi++) {
        char *src = NULL;
        size_t len = 0;
        char *err = NULL;
        Lexer lx;
        int i;
        if (!file_read_all(p->files[fi].path, SI_MAX_FILE_SIZE, &src, &len,
        &err))
        {
            free(err);
            continue;
        }
        if (len && memchr(src, '\0', len)) {
            free(src);
            continue;
        }
        lex_source(src, (int)len, &lx);
        for (i = 0; i < lx.count && out->count < SI_MAX_REFS; i++) {
            Tok *t = &lx.toks[i];
            char *preview;
            if (t->kind != TK_IDENT || (size_t)t->len != nl ||
            memcmp(src + t->start, name, nl) != 0)
            continue;
            preview = line_preview(src, (int)len, t->line_start,
            t->line_start + (int)strcspn(src + t->line_start, "\n"));
            loclist_push(out, (int)fi, t->line, t->col, preview);
            free(preview);
        }
        lex_free(&lx);
        free(src);
    }
}

void symbol_context_init(SymbolContext *ctx)
{
    ctx->symbol_index = -1;
    loclist_init(&ctx->callers);
    intlist_init(&ctx->callees);
    ctx->ref_count = 0;
}

void symbol_context_free(SymbolContext *ctx)
{
    loclist_free(&ctx->callers);
    intlist_free(&ctx->callees);
    ctx->symbol_index = -1;
    ctx->ref_count = 0;
}

static int enclosing_function(Project *p, int file_index, int line)
{
    int i;
    int best = -1;
    int best_span = 0;
    if (file_index < 0 || (size_t)file_index >= p->file_count)
    return -1;
    for (i = 0; i < p->files[file_index].sym_count; i++) {
        int si = p->files[file_index].sym_start + i;
        Symbol *s = &p->syms[si];
        int span;
        if (s->kind != SYM_FUNCTION)
        continue;
        if (line < s->line || line > s->end_line)
        continue;
        span = s->end_line - s->line;
        if (best < 0 || span < best_span) {
            best = si;
            best_span = span;
        }
    }
    return best;
}

static bool qualifier_matches(const Symbol *s, const char *want)
{
    char q[256];
    if (!want || !*want)
    return false;
    return signature_qualifier(s->signature, q, sizeof(q)) &&
    strcmp(q, want) == 0;
}

/*
 * A qualified use can name a method inherited from a base class:
 *   class cmSystemTools : public cmsys::SystemTools
 *   cmSystemTools::ReplaceString(...)  ->  SystemTools::ReplaceString
 * Accept a qualifier that is a suffix of the written one (optionally after
 * a namespace separator), but not an unrelated class with no relationship.
 */
static bool qualifier_related(const Symbol *s, const char *want)
{
    char q[256];
    size_t wl;
    size_t ql;

    if (!want || !*want)
        return false;
    if (!signature_qualifier(s->signature, q, sizeof(q)))
        return false;
    if (strcmp(q, want) == 0)
        return true;
    wl = strlen(want);
    ql = strlen(q);
    if (ql == 0)
        return false;
    if (ql < wl && strcmp(want + (wl - ql), q) == 0)
        return true;
    if (wl + 2 < ql && q[ql - wl - 2] == ':' &&
        q[ql - wl - 1] == ':' && strcmp(q + (ql - wl), want) == 0)
        return true;
    return false;
}

/* Length of the common leading directory prefix, ending at a '/'. */
static size_t dir_prefix_len(const char *a, const char *b)
{
    const char *slash;
    size_t limit;
    size_t i;
    size_t best = 0;
    if (!a || !b)
    return 0;
    slash = strrchr(a, '/');
    limit = slash ? (size_t)(slash - a) + 1 : 0;
    for (i = 0; i < limit && a[i] && b[i]; i++) {
        if (a[i] != b[i])
        break;
        if (a[i] == '/')
        best = i + 1;
    }
    return best;
}

static bool rel_is_cpp(const char *rel)
{
    const char *dot = rel ? strrchr(rel, '.') : NULL;
    if (!dot)
    return false;
    return str_ieq(dot, ".cc") || str_ieq(dot, ".cpp") ||
    str_ieq(dot, ".cxx") || str_ieq(dot, ".c++") ||
    str_ieq(dot, ".hpp") || str_ieq(dot, ".hh") ||
    str_ieq(dot, ".hxx") || str_ieq(dot, ".h++") ||
    str_ieq(dot, ".ipp") || str_ieq(dot, ".tpp") ||
    str_ieq(dot, ".inl");
}

static bool rel_is_header(const char *rel)
{
    const char *dot = rel ? strrchr(rel, '.') : NULL;
    if (!dot)
    return false;
    return str_ieq(dot, ".h") || str_ieq(dot, ".hpp") ||
    str_ieq(dot, ".hh") || str_ieq(dot, ".hxx") ||
    str_ieq(dot, ".h++") || str_ieq(dot, ".inl") ||
    str_ieq(dot, ".inc") || str_ieq(dot, ".ipp") ||
    str_ieq(dot, ".tpp");
}

/*
 * The parser does not model class scope, so an inline member defined in a
 * header often has no qualifier in its signature:
 *   class cmSystemTools { static bool GetErrorOccuredFlag() { ... } };
 * A qualified use `cmSystemTools::GetErrorOccuredFlag()` still belongs to
 * that member.  Accept an unqualified function when the header's basename
 * matches the written qualifier's last component (`cmSystemTools.h`,
 * `cmake.h`).  An unrelated free function in a header with another name must
 * not capture `ios::in` or `std::set`.
 */
static bool qualifier_matches_header(const Project *p, const Symbol *s,
                                     const char *want)
{
    const char *rel;
    const char *base;
    const char *dot;
    const char *last;
    size_t base_len;
    char q[256];

    if (!want || !*want || s->file_index < 0 ||
        (size_t)s->file_index >= p->file_count)
        return false;
    if (signature_qualifier(s->signature, q, sizeof(q)))
        return false;
    rel = p->files[s->file_index].rel;
    if (!rel_is_header(rel))
        return false;
    base = strrchr(rel, '/');
    base = base ? base + 1 : rel;
    dot = strrchr(base, '.');
    base_len = dot ? (size_t)(dot - base) : strlen(base);
    last = strrchr(want, ':');
    last = last ? last + 1 : want;
    return strlen(last) == base_len &&
           strncmp(base, last, base_len) == 0;
}

/*
* A free function with internal linkage in a .c/.cpp file cannot be called
* from another translation unit.  Without this check a stray identifier such
* as pos or ok can resolve to an unrelated static helper in a vendor file.
* Header static inline functions and static member functions stay eligible.
*/
static bool unreachable_internal_symbol(Project *p, const Symbol *s,
int site_file)
{
    const char *sig;
    char qualifier[256];
    if (!p || !s || s->file_index == site_file)
    return false;
    if (s->file_index < 0 || (size_t)s->file_index >= p->file_count)
    return false;
    if (rel_is_header(p->files[s->file_index].rel))
    return false;
    sig = s->signature;
    if (!sig)
    return false;
    while (*sig && isspace((unsigned char)*sig))
    sig++;
    if (strncmp(sig, "static", 6) != 0 ||
    (sig[6] != '\0' && !isspace((unsigned char)sig[6])))
    return false;
    return !signature_qualifier(s->signature, qualifier, sizeof(qualifier));
}

static int callable_symbol(Project *p, Symbol **funcs, size_t nfuncs,
const char *name, int file_index,
const char *site_qualifier,
const char *caller_qualifier)
{
    size_t lo = 0;
    size_t hi = nfuncs;
    size_t i;
    int first_def = -1;
    int same_file_def = -1;
    int near_def = -1;
    size_t near_score = 0;
    int prototype = -1;
    int same_file_proto = -1;
    int q_def[2] = {-1, -1};
    int q_proto[2] = {-1, -1};
    int q_rel[2] = {-1, -1};
    int q_header[2] = {-1, -1};
    const char *wants[2];
    int w;
    const char *site_rel =
    file_index >= 0 && (size_t)file_index < p->file_count
    ? p->files[file_index].rel : NULL;

    wants[0] = site_qualifier;
    wants[1] = caller_qualifier;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(funcs[mid]->name, name) < 0)
        lo = mid + 1;
        else
        hi = mid;
    }
    for (i = lo; i < nfuncs && strcmp(funcs[i]->name, name) == 0; i++) {
        Symbol *s = funcs[i];
        int idx = (int)(s - p->syms);
        if (unreachable_internal_symbol(p, s, file_index))
        continue;
        if (s->kind == SYM_FUNCTION) {
            if (first_def < 0)
            first_def = idx;
            if (s->file_index == file_index && same_file_def < 0)
            same_file_def = idx;
            if (s->file_index != file_index && site_rel &&
            s->file_index >= 0 &&
            (size_t)s->file_index < p->file_count) {
                size_t score = dir_prefix_len(site_rel,
                p->files[s->file_index].rel);
                if (score > near_score) {
                    near_score = score;
                    near_def = idx;
                }
            }
            for (w = 0; w < 2; w++) {
                if (q_def[w] < 0 && qualifier_matches(s, wants[w]))
                q_def[w] = idx;
                if (q_rel[w] < 0 && qualifier_related(s, wants[w]))
                q_rel[w] = idx;
                if (q_header[w] < 0 &&
                    qualifier_matches_header(p, s, wants[w]))
                q_header[w] = idx;
            }
        } else if (s->kind == SYM_PROTOTYPE)
        {
            /*
             * A prototype in another .c/.cpp is not visible across
             * translation units.  Only same-file declarations and
             * headers/.inc fragments can declare an external function.
             */
            if (s->file_index != file_index &&
                (s->file_index < 0 ||
                 (size_t)s->file_index >= p->file_count ||
                 !rel_is_header(p->files[s->file_index].rel)))
                continue;
            if (prototype < 0)
            prototype = idx;
            if (s->file_index == file_index && same_file_proto < 0)
            same_file_proto = idx;
            for (w = 0; w < 2; w++) {
                if (q_proto[w] < 0 && qualifier_matches(s, wants[w]))
                q_proto[w] = idx;
                if (q_rel[w] < 0 && qualifier_related(s, wants[w]))
                q_rel[w] = idx;
                if (q_header[w] < 0 &&
                    qualifier_matches_header(p, s, wants[w]))
                q_header[w] = idx;
            }
        }
    }
    if (q_def[0] >= 0)
    return q_def[0];
    if (q_proto[0] >= 0)
    return q_proto[0];
    if (q_rel[0] >= 0)
    return q_rel[0];
    if (q_header[0] >= 0)
    return q_header[0];
    /*
     * An explicit `Qualifier::name` selects a member of that qualifier.
     * Falling back to a same-named free function in an unrelated file makes
     * `ios::in` or `std::set` look like calls; only accept the fallback when
     * no qualifier was written at the use site.
     */
    if (site_qualifier && *site_qualifier)
    return -1;
    if (q_def[1] >= 0)
    return q_def[1];
    if (q_proto[1] >= 0)
    return q_proto[1];
    if (q_rel[1] >= 0)
    return q_rel[1];
    if (q_header[1] >= 0)
    return q_header[1];
    if (same_file_def >= 0)
    return same_file_def;
    if (near_def >= 0)
    return near_def;
    /*
     * A same-file prototype is visible even when the only definitions of
     * that name live in unrelated translation units.  Prefer it over such
     * a definition: zutil.c declares `free` itself, so a call there must
     * not resolve to an unrelated free() in another directory.
     */
    if (same_file_proto >= 0)
    return same_file_proto;
    if (first_def >= 0)
    return first_def;
    return prototype;
}

static bool call_site_qualifier(const char *src, const Tok *t, int ti,
char *out, size_t out_size)
{
    int start = ti;
    int i = ti - 1;
    size_t len = 0;
    bool any = false;

    if (!out || out_size == 0)
    return false;
    out[0] = '\0';
    while (i >= 1 && tok_is_scope(src, &t[i]) && tok_is_ident(&t[i - 1])) {
        start = i - 1;
        i -= 2;
        any = true;
    }
    if (!any)
    return false;
    for (i = start; i < ti - 1; i++) {
        if (len + (size_t)t[i].len >= out_size)
        break;
        memcpy(out + len, src + t[i].start, (size_t)t[i].len);
        len += (size_t)t[i].len;
    }
    out[len] = '\0';
    return len > 0;
}

static bool call_reserved(const char *s, int len, bool cpp)
{
    static const char *const common[] = {
        "if", "for", "while", "switch", "return", "sizeof", "do",
        "case", "typeof", "__typeof__", "alignof", "static_assert",
        "assert", "int", "char", "void", "long", "short", "signed",
        "unsigned", "float", "double", "bool", "_Bool", "const",
        "volatile", "static", "extern", "register", "inline", "restrict",
        "_Atomic", "struct", "union", "enum", "typedef", "auto",
        "asm", "__asm__", "__asm", "_asm", "__volatile__", "__volatile",
        "__attribute__", "__attribute", "__declspec", "alignas",
        "void", "char", "short", "int", "long", "float", "double",
        "signed", "unsigned", "bool", "_Bool", "_Complex",
        "__aligned", "__aligned__", "__printf", "__printf__",
        "__scanf", "__scanf__", "__deprecated", "__section",
        "__packed", "__used", "__maybe_unused"
        /*
        * "final"/"override" are contextual in C++ and remain legal
        * identifiers (openssl registers a static final() handler),
        * so they must not be filtered here.
        */
    };
    static const char *const cpp_only[] = {
        "catch", "throw", "new", "delete", "decltype", "class",
        "typename", "namespace", "using", "template", "virtual",
        "explicit", "friend", "mutable", "constexpr", "consteval",
        "constinit", "noexcept", "nullptr"
    };
    size_t i;

    for (i = 0; i < SI_ARRAY_LEN(common); i++) {
        size_t n = strlen(common[i]);
        if ((int)n == len && memcmp(common[i], s, n) == 0)
        return true;
    }
    if (!cpp)
    return false;
    for (i = 0; i < SI_ARRAY_LEN(cpp_only); i++) {
        size_t n = strlen(cpp_only[i]);
        if ((int)n == len && memcmp(cpp_only[i], s, n) == 0)
        return true;
    }
    return false;
}

static int token_function_callee(Project *p, Symbol **funcs, size_t nfuncs,
const char *src, const Tok *toks, int n, int ti, int file_index,
const char *caller_qualifier)
{
    const Tok *t = &toks[ti];
    char site_q[256];
    char *name;
    int ci;

    /*
     * `obj.member` and `obj->member` select a member of an object.  The
     * identifier is never a function value even when an unrelated function
     * or a C++ member declarator shares its name.
     */
    if (ti + 1 < n) {
        if (tok_is_punct(src, &toks[ti + 1], '.'))
            return -1;
        if (tok_is_arrow(src, &toks[ti + 1]))
            return -1;
        if (tok_is_punct(src, &toks[ti + 1], '-') && ti + 2 < n &&
            tok_is_punct(src, &toks[ti + 2], '>'))
            return -1;
    }

    /*
    * A member access such as obj.handler or obj->handler() does not name a
    * free function.  Without type information the target cannot be selected
    * reliably, so it is not a call or reference edge (same rule as before
    * file-scope initializer support was added).
    */
    if (ti > 0 && tok_is_punct(src, &toks[ti - 1], '.'))
    return -1;
    if (ti > 0 && tok_is_arrow(src, &toks[ti - 1]))
    return -1;
    if (ti > 1 && tok_is_punct(src, &toks[ti - 1], '>') &&
    tok_is_punct(src, &toks[ti - 2], '-'))
    return -1;
    if (call_reserved(src + t->start, t->len,
    rel_is_cpp(p->files[file_index].rel)))
    return -1;
    call_site_qualifier(src, toks, ti, site_q, sizeof(site_q));
    name = xstrndup(src + t->start, (size_t)t->len);
    ci = callable_symbol(p, funcs, nfuncs, name, file_index, site_q,
    caller_qualifier);
    free(name);
    return ci;
}

static bool int_contains(const IntList *l, int value)
{
    size_t i;
    for (i = 0; i < l->count; i++) {
        if (l->items[i] == value)
        return true;
    }
    return false;
}

static void callgraph_add(CallGraph *g, int caller, int callee, int fi,
int line, int col, bool is_reference, bool is_indirect)
{
    size_t i;
    if (caller == callee)
    return;
    for (i = 0; i < g->count; i++) {
        CallEdge *e = &g->items[i];
        if (e->caller == caller && e->callee == callee &&
        e->file_index == fi && e->line == line && e->col == col &&
        e->is_reference == is_reference &&
        e->is_indirect == is_indirect)
        return;
    }
    if (g->count == g->cap) {
        g->cap = g->cap ? g->cap * 2 : 128;
        g->items = xrealloc(g->items, g->cap * sizeof(*g->items));
    }
    g->items[g->count].caller = caller;
    g->items[g->count].callee = callee;
    g->items[g->count].file_index = fi;
    g->items[g->count].line = line;
    g->items[g->count].col = col;
    g->items[g->count].is_reference = is_reference;
    g->items[g->count].is_indirect = is_indirect;
    g->count++;
}

static void callgraph_free(CallGraph *g)
{
    free(g->items);
    g->items = NULL;
    g->count = 0;
    g->cap = 0;
}

static void varuse_add(Project *p, int variable, int function, int fi,
int line, int col)
{
    if (p->var_use_count >= SI_MAX_VAR_USES)
    return;
    if (p->var_use_count == p->var_use_cap) {
        p->var_use_cap = p->var_use_cap ? p->var_use_cap * 2 : 256;
        p->var_uses = xrealloc(p->var_uses,
        p->var_use_cap * sizeof(*p->var_uses));
    }
    p->var_uses[p->var_use_count].variable = variable;
    p->var_uses[p->var_use_count].function = function;
    p->var_uses[p->var_use_count].file_index = fi;
    p->var_uses[p->var_use_count].line = line;
    p->var_uses[p->var_use_count].col = col;
    p->var_use_count++;
}

static int cmp_symbol_name_ptr(const void *a, const void *b)
{
    const Symbol *sa = *(Symbol *const *)a;
    const Symbol *sb = *(Symbol *const *)b;
    return strcmp(sa->name, sb->name);
}

static int lookup_global_variable(Project *p, Symbol **vars, size_t nvars,
const char *name)
{
    size_t lo = 0;
    size_t hi = nvars;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strcmp(vars[mid]->name, name);
        if (c < 0)
        lo = mid + 1;
        else if (c > 0)
        hi = mid;
        else
        return (int)(vars[mid] - p->syms);
    }
    return -1;
}

/*
 * True when a file-scope variable with this name is declared in the same
 * translation unit.  A variable in an unrelated file cannot shadow a
 * function here.  The project-wide lookup used to hide registration sites
 * such as '.flush = flush' whenever some other file happened to declare a
 * variable named flush (zlib keeps K&R parameter declarations at file
 * scope, for example).  That suppressed a real [ref] edge and made CALL
 * FLOW depend on unrelated files.
 */
static bool global_variable_in_file(Symbol **vars, size_t nvars,
const char *name, int file_index)
{
    size_t lo = 0;
    size_t hi = nvars;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strcmp(vars[mid]->name, name);
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (; lo < nvars && strcmp(vars[lo]->name, name) == 0; lo++) {
        if (vars[lo]->file_index == file_index)
            return true;
    }
    return false;
}

/*
 * Resolve a variable use inside a function body the way C scoping does for
 * the declarations we can see: the same translation unit first, then a
 * header (its declarations are included transitively).  A variable defined
 * in an unrelated .c file cannot shadow the name, otherwise a static
 * "debug" in one driver swallows every "&debug" reference in the tree.
 */
static int lookup_visible_variable(Project *p, Symbol **vars, size_t nvars,
const char *name, int file_index)
{
    size_t lo = 0;
    size_t hi = nvars;
    int header = -1;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(vars[mid]->name, name) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (; lo < nvars && strcmp(vars[lo]->name, name) == 0; lo++) {
        if (vars[lo]->file_index == file_index)
            return (int)(vars[lo] - p->syms);
        if (header < 0 &&
            rel_is_header(p->files[vars[lo]->file_index].rel))
            header = (int)(vars[lo] - p->syms);
    }
    return header;
}

typedef struct {
    const char *name;
    int len;
} LocalName;

typedef struct {
    LocalName *slots;
    size_t cap;
    size_t count;
} LocalNames;

static uint32_t local_name_hash(const char *s, int len)
{
    uint32_t h = 2166136261u;
    int i;
    for (i = 0; i < len; i++) {
        h ^= (unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

static void local_names_clear(LocalNames *set)
{
    if (set->slots && set->cap)
        memset(set->slots, 0, set->cap * sizeof(*set->slots));
    set->count = 0;
}

static void local_names_free(LocalNames *set)
{
    free(set->slots);
    set->slots = NULL;
    set->cap = 0;
    set->count = 0;
}

static bool local_names_has(const LocalNames *set, const char *name, int len)
{
    size_t mask;
    size_t pos;

    if (!set->slots || !set->cap || len <= 0)
        return false;
    mask = set->cap - 1;
    pos = local_name_hash(name, len) & mask;
    while (set->slots[pos].name) {
        if (set->slots[pos].len == len &&
            memcmp(set->slots[pos].name, name, (size_t)len) == 0)
            return true;
        pos = (pos + 1) & mask;
    }
    return false;
}

static void local_names_rehash(LocalNames *set)
{
    LocalName *old = set->slots;
    size_t old_cap = set->cap;
    size_t i;

    set->cap = old_cap ? old_cap * 2 : 64;
    set->slots = xcalloc(set->cap, sizeof(*set->slots));
    set->count = 0;
    for (i = 0; i < old_cap; i++) {
        if (old[i].name) {
            size_t mask = set->cap - 1;
            size_t pos = local_name_hash(old[i].name, old[i].len) & mask;
            while (set->slots[pos].name)
                pos = (pos + 1) & mask;
            set->slots[pos] = old[i];
            set->count++;
        }
    }
    free(old);
}

static void local_names_add(LocalNames *set, const char *name, int len)
{
    size_t mask;
    size_t pos;

    if (len <= 0 || local_names_has(set, name, len))
        return;
    if (!set->slots || set->count * 3 >= set->cap * 2)
        local_names_rehash(set);
    mask = set->cap - 1;
    pos = local_name_hash(name, len) & mask;
    while (set->slots[pos].name)
        pos = (pos + 1) & mask;
    set->slots[pos].name = name;
    set->slots[pos].len = len;
    set->count++;
}

static bool local_word_is(const char *src, const Tok *t, const char *word)
{
    size_t n = strlen(word);
    return t->kind == TK_IDENT && (size_t)t->len == n &&
           memcmp(src + t->start, word, n) == 0;
}

static bool local_builtin_type(const char *src, const Tok *t)
{
    static const char *const words[] = {
        "void", "char", "short", "int", "long", "float", "double",
        "signed", "unsigned", "bool", "_Bool", "auto", "size_t",
        "ssize_t", "ptrdiff_t", "wchar_t", "char16_t", "char32_t",
        "__signed__", "__int128", "__auto_type", "__typeof__", "typeof",
        "decltype"
    };
    size_t i;
    for (i = 0; i < SI_ARRAY_LEN(words); i++) {
        if (local_word_is(src, t, words[i]))
            return true;
    }
    return false;
}

static bool local_type_name(Project *p, Symbol **types, size_t ntypes,
const char *src, const Tok *t)
{
    char *name;
    bool found;

    if (local_builtin_type(src, t))
        return true;
    if (t->len > 2 && memcmp(src + t->start + t->len - 2, "_t", 2) == 0)
        return true;
    name = xstrndup(src + t->start, (size_t)t->len);
    found = lookup_global_variable(p, types, ntypes, name) >= 0;
    free(name);
    return found;
}

static bool local_qualifier(const char *src, const Tok *t)
{
    static const char *const words[] = {
        "const", "volatile", "restrict", "__restrict", "__restrict__",
        "static", "extern", "register", "inline", "__inline",
        "__inline__", "_Atomic", "__extension__", "constexpr",
        "consteval", "constinit", "mutable", "thread_local",
        "_Thread_local"
    };
    size_t i;
    for (i = 0; i < SI_ARRAY_LEN(words); i++) {
        if (local_word_is(src, t, words[i]))
            return true;
    }
    return false;
}

static bool local_attribute(const char *src, const Tok *t)
{
    return local_word_is(src, t, "__attribute__") ||
           local_word_is(src, t, "__attribute") ||
           local_word_is(src, t, "__declspec") ||
           local_word_is(src, t, "alignas") ||
           local_word_is(src, t, "_Alignas");
}

static int local_skip_group(const char *src, const Tok *toks, int n, int i,
int end)
{
    char open;
    char close;
    int depth = 0;

    (void)n;
    if (i >= end)
        return end;
    if (tok_is_punct(src, &toks[i], '(')) {
        open = '(';
        close = ')';
    } else if (tok_is_punct(src, &toks[i], '[')) {
        open = '[';
        close = ']';
    } else if (tok_is_punct(src, &toks[i], '{')) {
        open = '{';
        close = '}';
    } else {
        return i;
    }
    for (; i < end; i++) {
        if (tok_is_punct(src, &toks[i], open))
            depth++;
        else if (tok_is_punct(src, &toks[i], close)) {
            depth--;
            if (depth == 0)
                return i + 1;
        }
    }
    return end;
}

/*
 * An all-uppercase identifier between the type and the declarator is a
 * macro qualifier in practice: FAR, WINAPI, ZEXPORT, DECLSPEC_ALIGN, ...
 * Only accept it when a declarator follows, so `MAX = 1` is untouched.
 */
static bool local_type_macro(const char *src, const Tok *toks, int n, int i,
int end)
{
    int k;
    int next;

    (void)n;
    if (toks[i].kind != TK_IDENT || toks[i].len < 2)
        return false;
    for (k = 0; k < toks[i].len; k++) {
        unsigned char c = (unsigned char)src[toks[i].start + k];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            return false;
    }
    next = i + 1;
    while (next < end && toks[next].kind == TK_PREPROC)
        next++;
    if (next >= end)
        return false;
    return toks[next].kind == TK_IDENT ||
           tok_is_punct(src, &toks[next], '*') ||
           tok_is_punct(src, &toks[next], '&') ||
           tok_is_punct(src, &toks[next], '(');
}

static int local_skip_prefix(Project *p, Symbol **types, size_t ntypes,
const char *src, const Tok *toks, int n, int i, int end, bool *ok)
{
    (void)n;
    *ok = false;
    while (i < end) {
        if (toks[i].kind == TK_PREPROC) {
            i++;
            continue;
        }
        if (local_qualifier(src, &toks[i])) {
            i++;
            continue;
        }
        if (local_attribute(src, &toks[i]) && i + 1 < end &&
            tok_is_punct(src, &toks[i + 1], '(')) {
            i = local_skip_group(src, toks, n, i + 1, end);
            continue;
        }
        if (tok_is_punct(src, &toks[i], '[') && i + 1 < end &&
            tok_is_punct(src, &toks[i + 1], '[')) {
            i = local_skip_group(src, toks, n, i, end);
            continue;
        }
        break;
    }
    if (i >= end)
        return i;
    if (local_word_is(src, &toks[i], "struct") ||
        local_word_is(src, &toks[i], "union") ||
        local_word_is(src, &toks[i], "enum") ||
        local_word_is(src, &toks[i], "class")) {
        i++;
        if (i < end && toks[i].kind == TK_IDENT)
            i++;
        *ok = true;
        return i;
    }
    if (local_word_is(src, &toks[i], "typeof") ||
        local_word_is(src, &toks[i], "__typeof__") ||
        local_word_is(src, &toks[i], "decltype")) {
        i++;
        if (i < end && tok_is_punct(src, &toks[i], '('))
            i = local_skip_group(src, toks, n, i, end);
        *ok = true;
        return i;
    }
    if (local_builtin_type(src, &toks[i]) ||
        (toks[i].kind == TK_IDENT &&
         local_type_name(p, types, ntypes, src, &toks[i]))) {
        i++;
        for (;;) {
            while (i < end &&
                   (local_builtin_type(src, &toks[i]) ||
                    local_qualifier(src, &toks[i])))
                i++;
            /* C++ template argument list after a type name. */
            if (i < end && tok_is_punct(src, &toks[i], '<')) {
                int depth = 0;
                while (i < end) {
                    if (tok_is_punct(src, &toks[i], '<'))
                        depth++;
                    else if (tok_is_punct(src, &toks[i], '>')) {
                        depth--;
                        if (depth <= 0) {
                            i++;
                            break;
                        }
                    }
                    i++;
                }
                continue;
            }
            if (i < end && local_type_macro(src, toks, n, i, end)) {
                i++;
                continue;
            }
            break;
        }
        *ok = true;
        return i;
    }
    if (toks[i].kind == TK_IDENT) {
        int next = i + 1;
        while (next < end && toks[next].kind == TK_PREPROC)
            next++;
        /*
         * Unknown typedefs are common in embedded code.  Treat the leading
         * identifier as a type only when a declarator follows it, not when
         * this looks like an expression statement.  Continue over builtin
         * words and type macros so `vector unsigned char zero` names zero,
         * not the first keyword after vector.
         */
        if (next < end && (toks[next].kind == TK_IDENT ||
            tok_is_punct(src, &toks[next], '*') ||
            tok_is_punct(src, &toks[next], '&') ||
            tok_is_scope(src, &toks[next]))) {
            i++;
            for (;;) {
                if (i < end && tok_is_scope(src, &toks[i])) {
                    i++;
                    if (i < end && toks[i].kind == TK_IDENT)
                        i++;
                    continue;
                }
                if (i < end &&
                    (local_builtin_type(src, &toks[i]) ||
                     local_qualifier(src, &toks[i]) ||
                     local_type_macro(src, toks, n, i, end))) {
                    i++;
                    continue;
                }
                break;
            }
            *ok = true;
            return i;
        }
    }
    return i;
}

static void local_note_declarator(Project *p, Symbol **types, size_t ntypes,
const char *src, const Tok *toks, int n, int start, int end,
bool has_type, LocalNames *set)
{
    int i = start;
    bool ok = true;
    bool pointer_prefix = false;

    if (has_type)
        i = local_skip_prefix(p, types, ntypes, src, toks, n, i, end, &ok);
    if (!ok || i >= end)
        return;
    /*
     * A later declarator has no type prefix of its own:
     *   int x, *callback;
     * `has_type` is false for `*callback`, so the pointer marker must be
     * skipped here as well; otherwise only `x` is remembered as a local and
     * a function named `callback` keeps receiving false [ref] edges.
     */
    while (i < end) {
        if (local_qualifier(src, &toks[i])) {
            i++;
        } else if (local_attribute(src, &toks[i]) && i + 1 < end &&
                   tok_is_punct(src, &toks[i + 1], '(')) {
            i = local_skip_group(src, toks, n, i + 1, end);
        } else if (tok_is_punct(src, &toks[i], '*') ||
                   tok_is_punct(src, &toks[i], '&') ||
                   tok_is_punct(src, &toks[i], '^')) {
            pointer_prefix = true;
            i++;
        } else if (has_type && tok_is_punct(src, &toks[i], '{')) {
            i = local_skip_group(src, toks, n, i, end);
        } else {
            break;
        }
    }
    if (i >= end)
        return;
    if (tok_is_punct(src, &toks[i], '(')) {
        int close = local_skip_group(src, toks, n, i, end);
        int k;
        int name = -1;
        bool saw_pointer = pointer_prefix;
        for (k = i + 1; k < close; k++) {
            int next;
            if (tok_is_punct(src, &toks[k], '*') ||
                tok_is_punct(src, &toks[k], '&') ||
                tok_is_punct(src, &toks[k], '^')) {
                saw_pointer = true;
                continue;
            }
            if (toks[k].kind != TK_IDENT)
                continue;
            if (local_qualifier(src, &toks[k]) ||
                local_builtin_type(src, &toks[k]))
                continue;
            next = k + 1;
            while (next < end && toks[next].kind == TK_PREPROC)
                next++;
            /*
             * (*fp)(...) declares a function pointer; (*f(...))(...) is a
             * function returning a pointer, not a local variable.  A bare
             * identifier group such as `take(handler)` or `Type(handler)`
             * is an argument list, not a declarator, and must not shadow
             * the function value passed there.
             */
            if (next < end && tok_is_punct(src, &toks[next], '('))
                continue;
            if (!saw_pointer)
                continue;
            name = k;
            break;
        }
        if (name >= 0)
            local_names_add(set, src + toks[name].start, toks[name].len);
        return;
    }
    if (toks[i].kind == TK_IDENT) {
        int next = i + 1;
        while (next < end && toks[next].kind == TK_PREPROC)
            next++;
        if (next < end && tok_is_punct(src, &toks[next], '('))
            return; /* local function declaration, not a variable */
        if (local_qualifier(src, &toks[i]) ||
            local_builtin_type(src, &toks[i]))
            return;
        local_names_add(set, src + toks[i].start, toks[i].len);
    }
}

static void local_collect_range(Project *p, Symbol **types, size_t ntypes,
const char *src, const Tok *toks, int n, int start, int end,
LocalNames *set)
{
    int i = start;
    int paren = 0;
    int brack = 0;
    int brace = 0;
    int seg = start;
    bool first = true;

    while (i < end && toks[i].kind == TK_PREPROC)
        i++;
    if (i >= end)
        return;
    if (local_word_is(src, &toks[i], "case") ||
        local_word_is(src, &toks[i], "default")) {
        while (i < end && !tok_is_punct(src, &toks[i], ':'))
            i++;
        if (i < end)
            i++;
        start = seg = i;
        if (i >= end)
            return;
    } else if (toks[i].kind == TK_IDENT && i + 1 < end &&
               tok_is_punct(src, &toks[i + 1], ':')) {
        i += 2;
        start = seg = i;
        if (i >= end)
            return;
    }
    /*
     * `goto target;` and `return value;` are not declarations.  Without
     * this check the leading keyword is treated as a type and the operand
     * becomes a local name, shadowing calls to functions of the same name.
     */
    if (local_word_is(src, &toks[i], "goto") ||
        local_word_is(src, &toks[i], "return") ||
        local_word_is(src, &toks[i], "throw") ||
        local_word_is(src, &toks[i], "co_return") ||
        local_word_is(src, &toks[i], "co_yield") ||
        local_word_is(src, &toks[i], "delete"))
        return;
    /*
     * A declaration may live in a control-flow condition:
     *   for (struct list *p = head; ...)
     *   if (const char *value = get())
     *   while (auto item = queue.pop())
     * Skip the keyword and '(' so the leading type is recognized.
     */
    if ((local_word_is(src, &toks[i], "for") ||
         local_word_is(src, &toks[i], "if") ||
         local_word_is(src, &toks[i], "while") ||
         local_word_is(src, &toks[i], "switch")) &&
        i + 1 < end && tok_is_punct(src, &toks[i + 1], '(')) {
        i += 2;
        start = seg = i;
    }
    for (; i < end; i++) {
        if (toks[i].kind == TK_PREPROC)
            continue;
        if (tok_is_punct(src, &toks[i], '(')) {
            paren++;
        } else if (tok_is_punct(src, &toks[i], ')') && paren > 0) {
            paren--;
        } else if (tok_is_punct(src, &toks[i], '[')) {
            brack++;
        } else if (tok_is_punct(src, &toks[i], ']') && brack > 0) {
            brack--;
        } else if (tok_is_punct(src, &toks[i], '{')) {
            brace++;
        } else if (tok_is_punct(src, &toks[i], '}') && brace > 0) {
            brace--;
        } else if (tok_is_punct(src, &toks[i], ',') && paren == 0 &&
                   brack == 0 && brace == 0) {
            local_note_declarator(p, types, ntypes, src, toks, n, seg, i,
                                  first, set);
            first = false;
            seg = i + 1;
        }
    }
    local_note_declarator(p, types, ntypes, src, toks, n, seg, end, first,
                          set);
}

static bool local_segment_is_bare_name(const char *src, const Tok *toks,
int start, int end)
{
    int i;
    int idents = 0;

    for (i = start; i < end; i++) {
        if (toks[i].kind != TK_IDENT || local_qualifier(src, &toks[i]))
            continue;
        idents++;
    }
    return idents == 1;
}

static bool token_is_aggregate_keyword(const char *src, const Tok *t)
{
    return local_word_is(src, t, "struct") ||
           local_word_is(src, t, "union") ||
           local_word_is(src, t, "enum") ||
           local_word_is(src, t, "class");
}

/*
 * Return the index of the '}' that closes this aggregate definition, or -1
 * when the tokens describe a use of an aggregate type rather than a
 * definition (`struct S *p`, `sizeof(struct S)`, a compound literal, ...).
 * Only a definition body contains member declarations; those names must not
 * be mistaken for locals or function values.
 */
static int aggregate_definition_end(const char *src, const Tok *toks, int n,
                                    int i)
{
    int j = i + 1;

    if (i < 0 || i >= n || toks[i].kind != TK_IDENT)
        return -1;
    while (j < n) {
        if (toks[j].kind == TK_PREPROC) {
            j++;
            continue;
        }
        if (local_attribute(src, &toks[j]) && j + 1 < n &&
            tok_is_punct(src, &toks[j + 1], '(')) {
            j = local_skip_group(src, toks, n, j + 1, n);
            continue;
        }
        if (toks[j].kind == TK_IDENT) {
            j++;
            continue;
        }
        if (tok_is_scope(src, &toks[j]) ||
            tok_is_punct(src, &toks[j], ':') ||
            tok_is_punct(src, &toks[j], ',') ||
            tok_is_punct(src, &toks[j], '*') ||
            tok_is_punct(src, &toks[j], '&')) {
            j++;
            continue;
        }
        break;
    }
    if (j < n && tok_is_punct(src, &toks[j], '{'))
        return tok_matching_brace(src, toks, n, j);
    return -1;
}

/*
 * True when a statement from `start` to `end` contains a top-level
 * assignment.  A following `{` is then an initializer (or compound literal),
 * not a nested block: its commas and braces separate initializer elements,
 * not declarations.
 */
static bool local_range_has_equal(const char *src, const Tok *toks,
int start, int end)
{
    int i;
    int paren = 0;
    int brack = 0;

    for (i = start; i < end; i++) {
        if (toks[i].kind == TK_PREPROC)
            continue;
        if (tok_is_punct(src, &toks[i], '(')) {
            paren++;
        } else if (tok_is_punct(src, &toks[i], ')')) {
            if (paren > 0)
                paren--;
        } else if (tok_is_punct(src, &toks[i], '[')) {
            brack++;
        } else if (tok_is_punct(src, &toks[i], ']')) {
            if (brack > 0)
                brack--;
        } else if (paren == 0 && brack == 0 &&
                   tok_is_punct(src, &toks[i], '=')) {
            return true;
        }
    }
    return false;
}

static void local_scan_function(Project *p, Symbol **types, size_t ntypes,
const char *src, const Tok *toks, int n, int open, const char *fn_name,
LocalNames *set)
{
    int close = tok_matching_brace(src, toks, n, open);
    int pclose = -1;
    int popen = -1;
    int i;

    local_names_clear(set);
    /*
     * Prefer the '(' that follows the defined function name.  A parameter
     * list may be followed by annotation macros whose own parentheses would
     * otherwise be mistaken for the parameters:
     *   ... size_t size EXT2FS_ATTR((unused)), errcode_t error)
     * The fallback keeps the old last-pair heuristic for constructs whose
     * name token is not recognizable (for example operator overloads).
     */
    if (fn_name && *fn_name) {
        const char *base = strrchr(fn_name, ':');
        size_t base_len;
        if (base && base[1])
            base++;
        else
            base = fn_name;
        if (*base == '~')
            base++;
        base_len = strlen(base);
        if (base_len && strncmp(base, "operator", 8) != 0) {
            for (i = open - 1; i >= 0; i--) {
                int j;
                int end;
                if (toks[i].kind != TK_IDENT ||
                    (size_t)toks[i].len != base_len ||
                    memcmp(src + toks[i].start, base, base_len) != 0)
                    continue;
                j = i + 1;
                while (j < open && toks[j].kind == TK_PREPROC)
                    j++;
                if (j >= open || !tok_is_punct(src, &toks[j], '('))
                    break;
                end = local_skip_group(src, toks, n, j, open);
                if (end > j + 1 && end <= open &&
                    tok_is_punct(src, &toks[end - 1], ')')) {
                    popen = j;
                    pclose = end - 1;
                }
                break;
            }
        }
    }
    if (pclose < 0) {
        for (i = open - 1; i >= 0; i--) {
            if (tok_is_punct(src, &toks[i], ')')) {
                pclose = i;
                break;
            }
        }
    }
    if (pclose >= 0 && popen < 0) {
        int depth = 0;
        for (i = pclose; i >= 0; i--) {
            if (tok_is_punct(src, &toks[i], ')')) {
                depth++;
            } else if (tok_is_punct(src, &toks[i], '(')) {
                depth--;
                if (depth == 0) {
                    popen = i;
                    break;
                }
            }
        }
    }
    if (popen >= 0 && pclose > popen) {
        int seg = popen + 1;
        int paren = 0;
        int brack = 0;
        int brace = 0;
        for (i = popen + 1; i <= pclose; i++) {
            bool split = i == pclose;
            if (i < pclose) {
                if (tok_is_punct(src, &toks[i], '(')) {
                    paren++;
                } else if (tok_is_punct(src, &toks[i], ')') && paren > 0) {
                    paren--;
                } else if (tok_is_punct(src, &toks[i], '[')) {
                    brack++;
                } else if (tok_is_punct(src, &toks[i], ']') && brack > 0) {
                    brack--;
                } else if (tok_is_punct(src, &toks[i], '{')) {
                    brace++;
                } else if (tok_is_punct(src, &toks[i], '}') && brace > 0) {
                    brace--;
                }
                split = tok_is_punct(src, &toks[i], ',') && paren == 0 &&
                        brack == 0 && brace == 0;
            }
            if (split) {
                /*
                 * Every prototype parameter carries its own type, unlike a
                 * continuation such as `int a, b`.  Bare K&R identifier
                 * lists do not, so fall back for a lone identifier.
                 */
                bool has_type = !local_segment_is_bare_name(src, toks, seg,
                                                            i);
                local_note_declarator(p, types, ntypes, src, toks, n, seg,
                                      i, has_type, set);
                seg = i + 1;
            }
        }
    }
    if (close < 0)
        close = n;
    {
        int stmt = open + 1;
        int paren = 0;
        int brack = 0;
        int init = 0;
        for (i = open + 1; i < close; i++) {
            int aggregate_end;
            if (toks[i].kind == TK_PREPROC)
                continue;
            /*
             * Do not split at member ';' tokens inside a local aggregate
             * definition.  Each member would otherwise be remembered as a
             * function-local name, hiding real calls to same-named functions
             * for the rest of the body.
             */
            if (toks[i].kind == TK_IDENT &&
                token_is_aggregate_keyword(src, &toks[i]) &&
                (aggregate_end = aggregate_definition_end(src, toks, n, i)) > i &&
                aggregate_end < close) {
                i = aggregate_end;
                continue;
            }
            if (tok_is_punct(src, &toks[i], '(')) {
                paren++;
            } else if (tok_is_punct(src, &toks[i], ')') && paren > 0) {
                paren--;
            } else if (tok_is_punct(src, &toks[i], '[')) {
                brack++;
            } else if (tok_is_punct(src, &toks[i], ']') && brack > 0) {
                brack--;
            } else if (tok_is_punct(src, &toks[i], '{')) {
                if (init > 0) {
                    init++;
                } else if (paren > 0 || brack > 0 ||
                           local_range_has_equal(src, toks, stmt, i)) {
                    /*
                     * `Type table[] = { {..., handler}, ... };` is one
                     * declaration.  The same holds for a compound literal
                     * passed as an argument: `f(&(struct slot){"H", handler})`.
                     * Splitting at those braces would collect `handler` as a
                     * local and hide later calls to that function.
                     */
                    init = 1;
                } else {
                    local_collect_range(p, types, ntypes, src, toks, n, stmt,
                                        i, set);
                    stmt = i + 1;
                }
            } else if (tok_is_punct(src, &toks[i], '}')) {
                if (init > 0) {
                    init--;
                } else {
                    local_collect_range(p, types, ntypes, src, toks, n, stmt,
                                        i, set);
                    stmt = i + 1;
                }
            } else if (init == 0 && paren == 0 && brack == 0 &&
                       tok_is_punct(src, &toks[i], ';')) {
                local_collect_range(p, types, ntypes, src, toks, n, stmt, i,
                                    set);
                stmt = i + 1;
            }
        }
        local_collect_range(p, types, ntypes, src, toks, n, stmt, close, set);
    }
}

/*
* Build a real call graph from call expressions inside function bodies and
* function-valued references in file-scope initializers.  This deliberately
* does not use every identifier reference: a variable named like a function
* must not become a call edge.
*
* It also records global-variable uses inside functions.  Local parameters
* and declarations are collected approximately so they shadow project-wide
* function names; the editor's LocalVar table refines this for the active
* file.
*/
/*
 * A call can be split by mutually exclusive preprocessor branches:
 *   opt = getopt32long
 * #else
 *   opt = getopt32
 * #endif
 *       (argv, ...);
 * Each branch names a callee; the shared argument list follows the
 * conditional group.  Accept the edge only when the group is followed
 * directly by '(' and no branch contains a completed statement.
 */
static bool split_conditional_call(const char *src, const Lexer *lx, int ident)
{
    int depth = 0;
    int j;

    if (ident + 1 >= lx->count || lx->toks[ident + 1].kind != TK_PREPROC)
        return false;
    for (j = ident + 1; j < lx->count && j < ident + 256; j++) {
        const Tok *t = &lx->toks[j];

        if (t->kind == TK_PREPROC) {
            if (tok_preproc_is(src, t, "if") ||
                tok_preproc_is(src, t, "ifdef") ||
                tok_preproc_is(src, t, "ifndef")) {
                depth++;
            } else if (tok_preproc_is(src, t, "endif")) {
                if (depth > 0)
                    depth--;
                if (depth == 0) {
                    int k = j + 1;
                    return k < lx->count &&
                           lx->toks[k].kind == TK_PUNCT &&
                           src[lx->toks[k].start] == '(';
                }
            }
            continue;
        }
        if (t->kind == TK_PUNCT) {
            char c = src[t->start];
            if (c == ';' || c == '{' || c == '}' || c == '(')
                return false;
        }
    }
    return false;
}

static bool token_starts_call(const char *src, const Lexer *lx, int ti)
{
    if (ti + 1 < lx->count && lx->toks[ti + 1].kind == TK_PUNCT &&
        src[lx->toks[ti + 1].start] == '(')
        return true;
    return split_conditional_call(src, lx, ti);
}

/*
 * Recognize a call through a member of a table-like object:
 *
 *   at_table[idx].handler(...)
 *   table[i]->fn(...)
 *   matrix[i][j].run(...)
 *
 * The base identifier is returned by the caller's variable lookup.  Only
 * the shape is recognized here; whether the member really holds a function
 * pointer is decided after the relation pass from the table's [ref] edges.
 */
static bool token_is_indirect_member_call(const char *src, const Lexer *lx,
                                          int ti)
{
    int i;
    if (ti > 0 &&
        (tok_is_punct(src, &lx->toks[ti - 1], '.') ||
         tok_is_arrow(src, &lx->toks[ti - 1]) ||
         tok_is_scope(src, &lx->toks[ti - 1])))
        return false;
    i = ti + 1;
    while (i < lx->count && tok_is_punct(src, &lx->toks[i], '[')) {
        int depth = 0;
        while (i < lx->count) {
            if (tok_is_punct(src, &lx->toks[i], '[')) {
                depth++;
                i++;
            } else if (tok_is_punct(src, &lx->toks[i], ']')) {
                depth--;
                i++;
                if (depth == 0)
                    break;
            } else {
                i++;
            }
        }
        if (depth != 0)
            return false;
    }
    if (i >= lx->count)
        return false;
    if (tok_is_punct(src, &lx->toks[i], '.') ||
        tok_is_arrow(src, &lx->toks[i]))
        i++;
    else
        return false;
    if (i >= lx->count || lx->toks[i].kind != TK_IDENT)
        return false;
    i++;
    return i < lx->count && tok_is_punct(src, &lx->toks[i], '(');
}

/*
 * A goto target shares the ordinary identifier namespace with functions but
 * is not a function value.  The local-name scanner used to record `goto
 * target;` as a local declaration, which then shadowed a real call to a
 * function named `target` in the same body (busybox ash's cdcmd/docd is the
 * canonical example).
 */
static bool token_is_goto_target(const char *src, const Lexer *lx, int ti)
{
    int j = ti - 1;

    while (j >= 0 && lx->toks[j].kind == TK_PREPROC)
        j--;
    return j >= 0 && local_word_is(src, &lx->toks[j], "goto");
}

/*
 * Labels and GNU-style initializer designators are written `name:`.  They
 * are not references to a function that happens to use the same name.  A
 * ternary's true branch (`cond ? fn : other`) is a function value, so only
 * skip when the colon starts a label/designator position.
 */
static bool token_is_label_or_designator(const char *src, const Lexer *lx,
                                         int ti)
{
    const Tok *t = &lx->toks[ti];
    int j = ti - 1;

    if (ti + 1 >= lx->count ||
        !tok_is_punct(src, &lx->toks[ti + 1], ':'))
        return false;
    if (ti + 2 < lx->count && tok_is_punct(src, &lx->toks[ti + 2], ':'))
        return false;
    while (j >= 0 && lx->toks[j].kind == TK_PREPROC)
        j--;
    if (j >= 0 && tok_is_punct(src, &lx->toks[j], '?'))
        return false;
    if (j < 0 || lx->toks[j].line < t->line)
        return true;
    return tok_is_punct(src, &lx->toks[j], ';') ||
           tok_is_punct(src, &lx->toks[j], '{') ||
           tok_is_punct(src, &lx->toks[j], '}') ||
           tok_is_punct(src, &lx->toks[j], ',') ||
           tok_is_punct(src, &lx->toks[j], ':');
}

/*
 * A function is not assignable, so `name = value` is never a function
 * reference.  The lexer keeps `==` as a single token, so only a lone '='
 * reaches this check.
 */
static bool token_is_assignment_lhs(const char *src, const Lexer *lx, int ti)
{
    int j = ti + 1;

    while (j < lx->count && lx->toks[j].kind == TK_PREPROC)
        j++;
    return j < lx->count && tok_is_punct(src, &lx->toks[j], '=');
}

/*
 * The identifier after struct/union/enum/class names the tag.  A tag is a
 * type, not a function value, even when a same-named function exists:
 *   struct nv50_disp *disp = nv50_disp(dev);
 */
static bool token_is_aggregate_tag(const char *src, const Lexer *lx, int ti)
{
    int j = ti - 1;

    while (j >= 0 && lx->toks[j].kind == TK_PREPROC)
        j--;
    return j >= 0 && token_is_aggregate_keyword(src, &lx->toks[j]);
}

/*
 * A macro defined earlier in the same file replaces the identifier before
 * the parser ever sees a function.  Without include tracking, only same-file
 * definitions are safe to apply; a header macro could belong to an unrelated
 * translation unit.
 */
static bool token_is_same_file_macro(Symbol **macros, size_t nmacros,
const char *src, const Tok *t, int file_index)
{
    size_t lo = 0;
    size_t hi = nmacros;
    int len = t->len;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strncmp(macros[mid]->name, src + t->start, (size_t)len);
        if (c == 0 && macros[mid]->name[len] != '\0')
            c = 1;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (; lo < nmacros; lo++) {
        Symbol *m = macros[lo];
        if (strncmp(m->name, src + t->start, (size_t)len) != 0 ||
            m->name[len] != '\0')
            break;
        if (m->file_index == file_index && m->line <= t->line)
            return true;
    }
    return false;
}

static bool build_call_graph(Project *p, CallGraph *g,
ProjectProgress progress, void *ud)
{
    size_t fi;
    Symbol **vars = NULL;
    Symbol **funcs = NULL;
    Symbol **macros = NULL;
    Symbol **types = NULL;
    size_t nvars = 0;
    size_t nfuncs = 0;
    size_t nmacros = 0;
    size_t ntypes = 0;
    size_t vi;
    LocalNames locals;
    int locals_owner = -1;
    IndirectCall *indirects = NULL;
    size_t nindirect = 0;
    size_t cindirect = 0;

    memset(g, 0, sizeof(*g));
    memset(&locals, 0, sizeof(locals));

    /* Build name-sorted tables for O(log n) variable/function lookups. */
    if (p->sym_count) {
        vars = xmalloc(p->sym_count * sizeof(*vars));
        funcs = xmalloc(p->sym_count * sizeof(*funcs));
        macros = xmalloc(p->sym_count * sizeof(*macros));
        types = xmalloc(p->sym_count * sizeof(*types));
        for (vi = 0; vi < p->sym_count; vi++) {
            if (p->syms[vi].kind == SYM_VARIABLE)
            vars[nvars++] = &p->syms[vi];
            else if (p->syms[vi].kind == SYM_FUNCTION ||
            p->syms[vi].kind == SYM_PROTOTYPE)
            funcs[nfuncs++] = &p->syms[vi];
            else if (p->syms[vi].kind == SYM_MACRO)
            macros[nmacros++] = &p->syms[vi];
            else if (p->syms[vi].kind == SYM_STRUCT ||
            p->syms[vi].kind == SYM_UNION ||
            p->syms[vi].kind == SYM_ENUM ||
            p->syms[vi].kind == SYM_CLASS ||
            p->syms[vi].kind == SYM_TYPEDEF)
            types[ntypes++] = &p->syms[vi];
        }
        if (nvars > 1)
        qsort(vars, nvars, sizeof(*vars), cmp_symbol_name_ptr);
        if (nfuncs > 1)
        qsort(funcs, nfuncs, sizeof(*funcs), cmp_symbol_name_ptr);
        if (nmacros > 1)
        qsort(macros, nmacros, sizeof(*macros), cmp_symbol_name_ptr);
        if (ntypes > 1)
        qsort(types, ntypes, sizeof(*types), cmp_symbol_name_ptr);
    }

    for (fi = 0; fi < p->file_count; fi++) {
        char *src = NULL;
        size_t len = 0;
        char *err = NULL;
        Lexer lx;
        int ti;
        int sym_begin;
        int sym_end;
        int cur_sym = -1;
        int var_scan;
        int last_var = -1;
        bool var_stmt_open = false;
        bool in_body = false;
        bool in_global_init = false;
        int global_depth = 0;
        int global_owner = -1;
        int aggregate_until = -1;
        struct {
            bool in_global_init;
            int global_depth;
            int global_owner;
            bool var_stmt_open;
            int last_var;
            int var_scan;
        } init_cond[64];
        int init_cond_top = -1;
        char caller_q[256] = "";

        if (!file_read_all(p->files[fi].path, SI_MAX_FILE_SIZE, &src, &len,
        &err))
        {
            free(err);
            continue;
        }
        if (len && memchr(src, '\0', len)) {
            free(src);
            continue;
        }
        lex_source(src, (int)len, &lx);
        sym_begin = p->files[fi].sym_start;
        sym_end = sym_begin + p->files[fi].sym_count;
        var_scan = sym_begin;

        for (ti = 0; ti < lx.count; ti++) {
            Tok *t = &lx.toks[ti];
            int ci;
            Symbol *caller;
            bool is_call;
            bool in_function;

            /*
            * A conditional may wrap a whole declaration including its
            * opening brace.  Both branches are scanned, so restore the
            * initializer state at #else and keep the last branch at #endif;
            * otherwise a duplicated '= {' leaves the depth stuck and a later
            * table is attributed to the wrong variable.
            */
            if (t->kind == TK_PREPROC) {
                if (tok_preproc_is(src, t, "if") ||
                tok_preproc_is(src, t, "ifdef") ||
                tok_preproc_is(src, t, "ifndef"))
                {
                    if (init_cond_top + 1 <
                    (int)(sizeof(init_cond) / sizeof(init_cond[0])))
                    {
                        init_cond_top++;
                        init_cond[init_cond_top].in_global_init =
                        in_global_init;
                        init_cond[init_cond_top].global_depth =
                        global_depth;
                        init_cond[init_cond_top].global_owner =
                        global_owner;
                        init_cond[init_cond_top].var_stmt_open =
                        var_stmt_open;
                        init_cond[init_cond_top].last_var = last_var;
                        init_cond[init_cond_top].var_scan = var_scan;
                    }
                } else if (tok_preproc_is(src, t, "else") ||
                tok_preproc_is(src, t, "elif"))
                {
                    if (init_cond_top >= 0) {
                        in_global_init =
                        init_cond[init_cond_top].in_global_init;
                        global_depth = init_cond[init_cond_top].global_depth;
                        global_owner = init_cond[init_cond_top].global_owner;
                        var_stmt_open =
                        init_cond[init_cond_top].var_stmt_open;
                        last_var = init_cond[init_cond_top].last_var;
                        /*
                        * Both branches may redeclare the same table; rewind
                        * the symbol cursor so the '=' in the second branch
                        * still finds its owner.
                        */
                        var_scan = init_cond[init_cond_top].var_scan;
                    }
                } else if (tok_preproc_is(src, t, "endif")) {
                    if (init_cond_top >= 0)
                    init_cond_top--;
                }
                continue;
            }

            while (sym_begin < sym_end &&
            (p->syms[sym_begin].kind != SYM_FUNCTION ||
            p->syms[sym_begin].end_line < t->line))
            sym_begin++;
            in_function = sym_begin < sym_end &&
            p->syms[sym_begin].line <= t->line;

            /*
            * Track the most recent file-scope variable of the current
            * declaration statement.  A declaration may put '=' on a
            * later line than the declarator:
            *   static const handler_t table[]
            *       = { handler };
            * The old same-line lookup lost that owner.  A ';' or a
            * closing brace ends the statement, so an unrecognized
            * function body cannot borrow an earlier global variable.
            */
            while (var_scan < sym_end &&
            (p->syms[var_scan].line < t->line ||
            (p->syms[var_scan].line == t->line &&
            p->syms[var_scan].col <= t->col))) {
                if (p->syms[var_scan].kind == SYM_VARIABLE) {
                    last_var = var_scan;
                    var_stmt_open = true;
                }
                var_scan++;
            }

            if (!in_function) {
                /*
                * Outside function bodies only global initializers matter:
                * an entry such as {"name", handler} registers a callback.
                * Attribute the [ref] edge to the declared variable so
                * CALL FLOW can show where the function is registered.
                */
                in_body = false;
                cur_sym = -1;
                if (locals_owner >= 0) {
                    locals_owner = -1;
                    local_names_clear(&locals);
                }
                if (t->kind == TK_PUNCT) {
                    char c = src[t->start];
                    if (c == '=') {
                        if (!in_global_init) {
                            in_global_init = true;
                            global_depth = 0;
                        }
                        if (global_depth == 0)
                            global_owner = var_stmt_open ? last_var : -1;
                    } else if (in_global_init) {
                        if (c == '{') {
                            global_depth++;
                        } else if (c == '}' && global_depth > 0) {
                            global_depth--;
                        } else if (c == ';' && global_depth == 0) {
                            in_global_init = false;
                            global_owner = -1;
                            var_stmt_open = false;
                        }
                    } else if (c == ';' || c == '}') {
                        var_stmt_open = false;
                    }
                }
                if (!in_global_init || global_owner < 0 ||
                t->kind != TK_IDENT)
                continue;
                if (ti + 1 < lx.count &&
                tok_is_scope(src, &lx.toks[ti + 1]))
                continue;
                if (token_is_goto_target(src, &lx, ti) ||
                token_is_label_or_designator(src, &lx, ti))
                continue;
                if (token_is_aggregate_tag(src, &lx, ti))
                continue;
                is_call = token_starts_call(src, &lx, ti);
                if (!is_call && token_is_assignment_lhs(src, &lx, ti))
                continue;
                if (token_is_same_file_macro(macros, nmacros, src, t,
                (int)fi))
                continue;
                if (!is_call && nvars > 0) {
                    char *name = xstrndup(src + t->start, (size_t)t->len);
                    bool same_file = global_variable_in_file(vars, nvars,
                    name, (int)fi);
                    free(name);
                    if (same_file)
                    continue;
                }
                ci = token_function_callee(p, funcs, nfuncs, src, lx.toks,
                lx.count, ti, (int)fi, "");
                if (ci >= 0)
                callgraph_add(g, global_owner, ci, (int)fi, t->line,
                t->col, !is_call, false);
                continue;
            }

            in_global_init = false;
            global_owner = -1;
            if (cur_sym != sym_begin) {
                cur_sym = sym_begin;
                in_body = false;
                if (!signature_qualifier(p->syms[cur_sym].signature,
                caller_q, sizeof(caller_q)))
                caller_q[0] = '\0';
            }
            if (t->kind == TK_PUNCT && src[t->start] == '{') {
                if (!in_body && locals_owner != cur_sym) {
                    locals_owner = cur_sym;
                    local_scan_function(p, types, ntypes, src, lx.toks,
                                        lx.count, ti, p->syms[cur_sym].name,
                                        &locals);
                }
                in_body = true;
                continue;
            }
            if (!in_body || t->kind != TK_IDENT)
            continue;
            if (ti <= aggregate_until)
            continue;
            if (token_is_aggregate_keyword(src, t)) {
                int aggregate_end = aggregate_definition_end(src, lx.toks,
                                                             lx.count, ti);
                if (aggregate_end > ti) {
                    aggregate_until = aggregate_end;
                    continue;
                }
            }
            if (token_is_aggregate_tag(src, &lx, ti))
            continue;
            if (ti + 1 < lx.count &&
            tok_is_scope(src, &lx.toks[ti + 1]))
            continue;
            if (token_is_goto_target(src, &lx, ti) ||
            token_is_label_or_designator(src, &lx, ti))
            continue;

            is_call = token_starts_call(src, &lx, ti);
            {
                bool handled = false;
                if (!is_call && nvars > 0) {
                    char *name = xstrndup(src + t->start,
                    (size_t)t->len);
                    int var = lookup_visible_variable(p, vars, nvars, name,
                                                      (int)fi);
                    free(name);
                    if (var >= 0) {
                        varuse_add(p, var, cur_sym, (int)fi,
                        t->line, t->col);
                        if (!local_names_has(&locals, src + t->start,
                                             t->len) &&
                            token_is_indirect_member_call(src, &lx, ti)) {
                            if (nindirect == cindirect) {
                                cindirect = cindirect ? cindirect * 2 : 64;
                                indirects = xrealloc(indirects,
                                cindirect * sizeof(*indirects));
                            }
                            indirects[nindirect].caller = cur_sym;
                            indirects[nindirect].table = var;
                            indirects[nindirect].file_index = (int)fi;
                            indirects[nindirect].line = t->line;
                            indirects[nindirect].col = t->col;
                            nindirect++;
                        }
                        handled = true;
                    }
                }
                if (!handled) {
                    /*
                     * These suppressions apply to function values only.
                     * An assignment to a visible variable is still a
                     * variable use, and a local/macro name must not hide
                     * the variable before it is recorded above.
                     */
                    if (!is_call && token_is_assignment_lhs(src, &lx, ti))
                        continue;
                    if (token_is_same_file_macro(macros, nmacros, src, t,
                                                 (int)fi))
                        continue;
                    /*
                    * A parameter or local declaration shadows a project
                    * function of the same name.  The old graph emitted a
                    * [ref] edge for bare names such as `err` merely because
                    * some unrelated file defined err(), which polluted CALL
                    * FLOW.  Declarations are collected per function body.
                    */
                    if (local_names_has(&locals, src + t->start, t->len))
                        continue;
                    ci = token_function_callee(p, funcs, nfuncs, src,
                    lx.toks, lx.count, ti, (int)fi, caller_q);
                    if (ci >= 0) {
                        Symbol *callee = &p->syms[ci];
                        /*
                         * The identifier that introduces a definition is
                         * not a use.  This matters for conditional aliases
                         * whose shared body starts after the #endif:
                         *   #if MULTI
                         *   int cli_main(...) {
                         *   #else
                         *   int main(...) {
                         *   #endif
                         */
                        if (callee->file_index == (int)fi &&
                            callee->line == t->line &&
                            callee->col == t->col)
                            continue;
                        if (is_call) {
                            caller = &p->syms[cur_sym];
                            if ((size_t)t->len == strlen(caller->name) &&
                            memcmp(src + t->start, caller->name,
                            (size_t)t->len) == 0)
                            continue; /* self-recursion is not useful */
                        }
                        callgraph_add(g, cur_sym, ci, (int)fi, t->line,
                        t->col, !is_call, false);
                    }
                }
            }
        }
        lex_free(&lx);
        free(src);
        if (progress &&
        !progress(ud, fi + 1, p->sym_count, p->files[fi].rel))
        {
            local_names_free(&locals);
            free(indirects);
            free(vars);
            free(funcs);
            free(macros);
            free(types);
            return false;
        }
    }
    /*
     * Resolve `table[i].fn(...)` to every function registered in that
     * table.  This is deliberately conservative: a dynamic index is not
     * evaluated, and a table with several function-pointer members may
     * over-approximate.  It gives CALL FLOW the actual dispatch function
     * instead of only the table's registration site.  The references are
     * sorted by table symbol so a project with many dispatch sites does
     * not scan the whole edge list once per site.
     */
    if (nindirect > 0) {
        RefTarget *refs = NULL;
        size_t nrefs = 0;
        size_t ei;
        size_t k;
        for (ei = 0; ei < g->count; ei++) {
            if (g->items[ei].is_reference)
                nrefs++;
        }
        if (nrefs > 0) {
            size_t ri = 0;
            refs = xmalloc(nrefs * sizeof(*refs));
            for (ei = 0; ei < g->count; ei++) {
                const CallEdge *e = &g->items[ei];
                if (!e->is_reference)
                    continue;
                refs[ri].caller = e->caller;
                refs[ri].callee = e->callee;
                ri++;
            }
            qsort(refs, nrefs, sizeof(*refs), cmp_ref_target);
            for (k = 0; k < nindirect; k++) {
                const IndirectCall *ic = &indirects[k];
                size_t lo = 0;
                size_t hi = nrefs;
                while (lo < hi) {
                    size_t mid = lo + (hi - lo) / 2;
                    if (refs[mid].caller < ic->table)
                        lo = mid + 1;
                    else
                        hi = mid;
                }
                for (; lo < nrefs && refs[lo].caller == ic->table; lo++) {
                    callgraph_add(g, ic->caller, refs[lo].callee,
                                  ic->file_index, ic->line, ic->col,
                                  false, true);
                }
            }
            free(refs);
        }
    }
    free(indirects);
    local_names_free(&locals);
    free(vars);
    free(funcs);
    free(macros);
    free(types);
    return true;
}

static CallGraph *project_call_graph(Project *p)
{
    if (!p->call_graph) {
        p->call_graph = xcalloc(1, sizeof(*p->call_graph));
        if (!build_call_graph(p, p->call_graph, NULL, NULL)) {
            callgraph_free(p->call_graph);
            free(p->call_graph);
            p->call_graph = NULL;
        }
    }
    return p->call_graph;
}

bool project_build_relations(Project *p, ProjectProgress progress, void *ud,
char **err)
{
    if (!p) {
        if (err)
        *err = xstrdup("no project");
        return false;
    }
    if (p->call_graph) {
        callgraph_free(p->call_graph);
        free(p->call_graph);
        p->call_graph = NULL;
    }
    free(p->var_uses);
    p->var_uses = NULL;
    p->var_use_count = 0;
    p->var_use_cap = 0;
    p->relations_ready = false;

    p->call_graph = xcalloc(1, sizeof(*p->call_graph));
    if (!build_call_graph(p, p->call_graph, progress, ud)) {
        callgraph_free(p->call_graph);
        free(p->call_graph);
        p->call_graph = NULL;
        free(p->var_uses);
        p->var_uses = NULL;
        p->var_use_count = 0;
        p->var_use_cap = 0;
        if (err)
        *err = xstrdup("relation table build cancelled");
        return false;
    }
    p->relations_ready = true;
    return true;
}

bool project_relations_ready(const Project *p)
{
    return p && p->relations_ready;
}

size_t project_call_edge_count(const Project *p)
{
    return p && p->call_graph ? p->call_graph->count : 0;
}

size_t project_var_use_count(const Project *p)
{
    return p ? p->var_use_count : 0;
}

static void graph_callees(const CallGraph *g, int caller, IntList *out)
{
    size_t i;
    for (i = 0; i < g->count; i++) {
        if (g->items[i].caller == caller &&
        !int_contains(out, g->items[i].callee))
        intlist_push(out, g->items[i].callee);
    }
}

static void caller_preview(Project *p, const CallEdge *e, char *buf,
size_t size)
{
    Symbol *s = &p->syms[e->caller];
    const char *tag = e->is_indirect ? "[indirect] " :
                      (e->is_reference ? "[ref] " : "");
    snprintf(buf, size, "%s%s", tag, s->signature);
}

static void caller_tree_walk(Project *p, const CallGraph *g, int symbol_index,
int depth, int max_depth, IntList *seen,
LocationList *out, int *nodes)
{
    size_t i;
    int pass;
    if (depth >= max_depth || *nodes >= 200)
    return;
    for (pass = 0; pass < 2; pass++) {
        for (i = 0; i < g->count && *nodes < 200; i++) {
            const CallEdge *e = &g->items[i];
            char preview[512];
            if (e->callee != symbol_index)
            continue;
            if (e->is_reference != (pass == 0))
            continue;
            caller_preview(p, e, preview, sizeof(preview));
            loclist_push_depth(out, e->file_index, e->line, e->col,
            depth + 1, preview);
            (*nodes)++;
            /*
             * Several call/reference sites can share one caller symbol.
             * Keep every site, but expand each caller only once so cycles
             * stay bounded.
             */
            if (!int_contains(seen, e->caller)) {
                intlist_push(seen, e->caller);
                caller_tree_walk(p, g, e->caller, depth + 1, max_depth, seen,
                out, nodes);
            }
        }
    }
}

bool project_caller_tree(Project *p, int symbol_index, LocationList *out,
int max_depth)
{
    CallGraph *graph;
    IntList seen;
    int nodes = 0;
    if (!p || !out || symbol_index < 0 ||
    (size_t)symbol_index >= p->sym_count)
    return false;
    if (max_depth < 1)
    max_depth = 1;
    if (max_depth > 10)
    max_depth = 10;
    loclist_init(out);
    graph = project_call_graph(p);
    if (!graph)
    return false;
    intlist_init(&seen);
    intlist_push(&seen, symbol_index);
    if (p->syms[symbol_index].kind == SYM_FUNCTION) {
        caller_tree_walk(p, graph, symbol_index, 0, max_depth, &seen, out,
        &nodes);
    } else {
        LocationList refs;
        IntList callers;
        size_t i;
        loclist_init(&refs);
        project_find_refs(p, p->syms[symbol_index].name, &refs);
        intlist_init(&callers);
        for (i = 0; i < refs.count && nodes < 200; i++) {
            int caller = enclosing_function(p, refs.items[i].file_index,
            refs.items[i].line);
            Symbol *s;
            if (caller < 0 || int_contains(&callers, caller))
            continue;
            intlist_push(&callers, caller);
            s = &p->syms[caller];
            loclist_push_depth(out, refs.items[i].file_index,
            refs.items[i].line, refs.items[i].col, 1,
            s->signature);
            nodes++;
            /*
             * A variable use is reported once per enclosing function.
             * Expand a caller subtree only once so cyclic registrations
             * cannot loop forever.
             */
            if (!int_contains(&seen, caller)) {
                intlist_push(&seen, caller);
                caller_tree_walk(p, graph, caller, 1, max_depth, &seen, out,
                &nodes);
            }
        }
        intlist_free(&callers);
        loclist_free(&refs);
    }
    intlist_free(&seen);
    return true;
}

bool project_context(Project *p, int symbol_index, SymbolContext *ctx)
{
    Symbol *sym;
    LocationList refs;
    IntList callee_ids;
    CallGraph *graph;
    size_t i;
    int pass;

    if (!p || !ctx || symbol_index < 0 ||
    (size_t)symbol_index >= p->sym_count)
    return false;
    symbol_context_init(ctx);
    ctx->symbol_index = symbol_index;
    sym = &p->syms[symbol_index];

    loclist_init(&refs);
    project_find_refs(p, sym->name, &refs);
    ctx->ref_count = (int)refs.count;

    intlist_init(&callee_ids);
    graph = project_call_graph(p);
    if (!graph) {
        loclist_free(&refs);
        intlist_free(&callee_ids);
        return false;
    }
    if (sym->kind == SYM_FUNCTION) {
        for (pass = 0; pass < 2; pass++) {
            for (i = 0; i < graph->count; i++) {
                const CallEdge *e = &graph->items[i];
                char preview[512];
                if (e->callee != symbol_index)
                continue;
                if (e->is_reference != (pass == 0))
                continue;
                /*
                 * Keep one node per call/reference site.  A caller symbol
                 * may invoke the same callee from several lines (for
                 * example multiple entries in one registration table).
                 */
                caller_preview(p, e, preview, sizeof(preview));
                loclist_push(&ctx->callers, e->file_index, e->line, e->col,
                preview);
            }
        }
        graph_callees(graph, symbol_index, &callee_ids);
    } else {
        /*
         * For variables, the "callers" are the functions containing a
         * reference to the variable; use the first reference in each
         * function as the site so repeated uses do not duplicate nodes.
         */
        IntList caller_ids;
        intlist_init(&caller_ids);
        for (i = 0; i < refs.count; i++) {
            int caller = enclosing_function(p, refs.items[i].file_index,
            refs.items[i].line);
            Symbol *cs;
            if (caller < 0 || int_contains(&caller_ids, caller))
            continue;
            intlist_push(&caller_ids, caller);
            cs = &p->syms[caller];
            loclist_push(&ctx->callers, refs.items[i].file_index,
            refs.items[i].line, refs.items[i].col,
            cs->signature);
        }
        intlist_free(&caller_ids);
    }
    for (i = 0; i < callee_ids.count; i++)
    intlist_push(&ctx->callees, callee_ids.items[i]);
    loclist_free(&refs);
    intlist_free(&callee_ids);
    return true;
}

static bool line_has_ci(const char *s, size_t n, const char *query,
int *at)
{
    size_t qn = strlen(query);
    size_t i;
    if (qn == 0 || qn > n)
    return false;
    for (i = 0; i + qn <= n; i++) {
        size_t j;
        for (j = 0; j < qn; j++) {
            unsigned char a = (unsigned char)s[i + j];
            unsigned char b = (unsigned char)query[j];
            if (a >= 'A' && a <= 'Z')
            a = (unsigned char)(a + ('a' - 'A'));
            if (b >= 'A' && b <= 'Z')
            b = (unsigned char)(b + ('a' - 'A'));
            if (a != b)
            break;
        }
        if (j == qn) {
            *at = (int)i;
            return true;
        }
    }
    return false;
}

void project_search_text(Project *p, const char *query, LocationList *out)
{
    size_t fi;
    if (!query || !*query)
    return;
    for (fi = 0; fi < p->file_count && out->count < 1000; fi++) {
        char *src = NULL;
        size_t len = 0;
        char *err = NULL;
        size_t pos = 0;
        int line = 1;
        if (!file_read_all(p->files[fi].path, SI_MAX_FILE_SIZE, &src, &len,
        &err))
        {
            free(err);
            continue;
        }
        if (len && memchr(src, '\0', len)) {
            free(src);
            continue;
        }
        while (pos <= len && out->count < 1000) {
            size_t end = pos;
            int at = 0;
            char *preview;
            while (end < len && src[end] != '\n')
            end++;
            if (line_has_ci(src + pos, end - pos, query, &at)) {
                preview = line_preview(src, (int)len, (int)pos, (int)end);
                loclist_push(out, (int)fi, line, at, preview);
                free(preview);
            }
            if (end >= len)
            break;
            pos = end + 1;
            line++;
        }
        free(src);
    }
}
