#include "compile.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#define compile_mkdir(path) _mkdir(path)
#define read _read
#define close _close
#else
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#define compile_mkdir(path) mkdir(path, 0755)
#endif

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static void set_err(char **err, const char *fmt, ...)
{
    va_list ap;

    if (!err)
    return;
    free(*err);
    *err = NULL;
    {
        Str s;
        str_init(&s);
        va_start(ap, fmt);
        str_vprintf(&s, fmt, ap);
        va_end(ap);
        *err = s.data ? s.data : xstrdup("");
    }
}

static void clear_err(char **err)
{
    if (!err)
    return;
    free(*err);
    *err = NULL;
}

static bool ext_is(const char *path, const char *ext, bool ci)
{
    size_t n;
    size_t m;
    const char *dot;

    if (!path)
    return false;
    dot = strrchr(path, '.');
    if (!dot)
    return false;
    n = strlen(dot);
    m = strlen(ext);
    if (n != m)
    return false;
    return ci ? str_ieq(dot, ext) : strcmp(dot, ext) == 0;
}

bool compile_is_source(const char *path)
{
    if (!path)
    return false;
    if (strcmp(path, "") == 0)
    return false;
    if (ext_is(path, ".C", false))
    return true;
    return ext_is(path, ".c", true) || ext_is(path, ".cc", true) ||
    ext_is(path, ".cpp", true) || ext_is(path, ".cxx", true) ||
    ext_is(path, ".c++", true);
}

bool compile_is_cxx_source(const char *path)
{
    if (!path)
    return false;
    if (ext_is(path, ".C", false))
    return true;
    return ext_is(path, ".cc", true) || ext_is(path, ".cpp", true) ||
    ext_is(path, ".cxx", true) || ext_is(path, ".c++", true);
}

char *compile_find_program(const char *name)
{
#ifdef _WIN32
    if (!name || !*name)
    return NULL;
    if (_access(name, 0) == 0)
    return xstrdup(name);
    return NULL;
#else
    const char *path;
    const char *p;
    char *found = NULL;

    if (!name || !*name)
    return NULL;
    if (strchr(name, '/'))
    return access(name, X_OK) == 0 ? xstrdup(name) : NULL;

    path = getenv("PATH");
    if (!path || !*path)
    path = "/usr/local/bin:/usr/bin:/bin";
    p = path;
    while (*p && !found) {
        const char *end = strchr(p, ':');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        char *dir = len ? xstrndup(p, len) : xstrdup(".");
        char *cand = path_join(dir, name);
        if (access(cand, X_OK) == 0)
        found = cand;
        else
        free(cand);
        free(dir);
        if (!end)
        break;
        p = end + 1;
    }
    return found;
#endif
}

bool compile_has_makefile(const char *root)
{
    return compile_find_makefile(root) != NULL;
}

char *compile_find_makefile(const char *root)
{
    static const char *const names[] = { "Makefile", "makefile",
        "GNUmakefile" };
    size_t i;

    if (!root || !*root)
        return NULL;
    for (i = 0; i < SI_ARRAY_LEN(names); i++) {
        char *path = path_join(root, names[i]);
        if (path_is_file(path))
            return path;
        free(path);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Command plans                                                       */
/* ------------------------------------------------------------------ */

void compile_plan_init(CompilePlan *plan)
{
    if (!plan)
    return;
    memset(plan, 0, sizeof(*plan));
}

static void command_free(CompileCommand *cmd)
{
    size_t i;
    if (!cmd)
    return;
    for (i = 0; i < cmd->argc; i++)
    free(cmd->argv[i]);
    free(cmd->argv);
    memset(cmd, 0, sizeof(*cmd));
}

void compile_plan_free(CompilePlan *plan)
{
    size_t i;
    if (!plan)
    return;
    for (i = 0; i < plan->count; i++)
    command_free(&plan->items[i]);
    free(plan->items);
    free(plan->output);
    memset(plan, 0, sizeof(*plan));
}

static bool strlist_has(const StrList *l, const char *value)
{
    size_t i;
    for (i = 0; i < l->count; i++) {
        if (strcmp(l->items[i], value) == 0)
        return true;
    }
    return false;
}

static void argv_push(char ***argv, size_t *argc, const char *value)
{
    *argv = xrealloc(*argv, (*argc + 2) * sizeof(**argv));
    (*argv)[(*argc)++] = xstrdup(value);
    (*argv)[*argc] = NULL;
}

static void plan_push_argv(CompilePlan *plan, char **argv, size_t argc)
{
    if (plan->count == plan->cap) {
        plan->cap = plan->cap ? plan->cap * 2 : 8;
        plan->items = xrealloc(plan->items,
        plan->cap * sizeof(*plan->items));
    }
    plan->items[plan->count].argv = argv;
    plan->items[plan->count].argc = argc;
    plan->count++;
}

static char *project_output_name(const char *root)
{
    char *abs = path_abs(root && *root ? root : ".");
    const char *base = path_basename(abs);
    char *name;

    if (!base || !*base || strcmp(base, ".") == 0 ||
    strcmp(base, "/") == 0)
    {
        name = xstrdup("a.out");
    } else {
        name = xstrdup(base);
    }
    free(abs);
    return name;
}

bool compile_plan_make_ex(const char *root, const char *make_program,
                          bool trace, CompilePlan *plan, char **err)
{
    char **argv = NULL;
    size_t argc = 0;

    if (!root || !*root) {
        set_err(err, "No project root");
        return false;
    }
    if (!make_program || !*make_program) {
        set_err(err, "make not found in PATH (required by Makefile)");
        return false;
    }
    argv_push(&argv, &argc, make_program);
    if (trace)
        argv_push(&argv, &argc, "--trace");
    argv_push(&argv, &argc, "-C");
    argv_push(&argv, &argc, root);
    plan_push_argv(plan, argv, argc);
    plan->uses_make = true;
    clear_err(err);
    return true;
}

bool compile_plan_make(const char *root, const char *make_program,
                       CompilePlan *plan, char **err)
{
    return compile_plan_make_ex(root, make_program, false, plan, err);
}

bool compile_make_supports_trace(const char *make_program)
{
#ifdef _WIN32
    (void)make_program;
    return false;
#else
    CompileProcess p;
    Str out;
    char *argv[4];
    bool ok = false;
    int spins;

    if (!make_program || !*make_program)
        return false;
    argv[0] = (char *)make_program;
    argv[1] = "--trace";
    argv[2] = "--version";
    argv[3] = NULL;
    str_init(&out);
    if (!compile_process_start(&p, NULL, argv, NULL)) {
        str_free(&out);
        return false;
    }
    for (spins = 0; spins < 200; spins++) {
        int r = compile_process_poll(&p, &out);

        if (r <= 0) {
            ok = r == 0 && p.exit_code == 0;
            break;
        }
        {
            struct timespec ts;
            ts.tv_sec = 0;
            ts.tv_nsec = 10 * 1000 * 1000;
            nanosleep(&ts, NULL);
        }
    }
    compile_process_close(&p);
    str_free(&out);
    return ok;
#endif
}

bool compile_plan_direct(const char *root, const char *const *rels,
size_t count, const char *cc, const char *cxx,
CompilePlan *plan, char **err)
{
    StrList dirs;
    StrList objects;
    size_t i;
    bool need_c = false;
    bool need_cxx = false;
    size_t sources = 0;
    const char *linker;
    char *output;
    char **argv;
    size_t argc;

    if (!root || !*root) {
        set_err(err, "No project root");
        return false;
    }
    for (i = 0; i < count; i++) {
        if (!compile_is_source(rels[i]))
        continue;
        sources++;
        if (compile_is_cxx_source(rels[i]))
        need_cxx = true;
        else
        need_c = true;
    }
    if (sources == 0) {
        set_err(err, "No C/C++ source files to compile");
        return false;
    }
    if (need_c && (!cc || !*cc)) {
        set_err(err, "C compiler not found in PATH (tried cc, gcc, clang)");
        return false;
    }
    if (need_cxx && (!cxx || !*cxx)) {
        set_err(err,
        "C++ compiler not found in PATH (tried c++, g++, clang++)");
        return false;
    }
    linker = need_cxx ? cxx : cc;

    strlist_init(&dirs);
    strlist_init(&objects);
    strlist_push(&dirs, ".");
    for (i = 0; i < count; i++) {
        char *dir;
        if (!compile_is_source(rels[i]))
        continue;
        dir = path_dirname(rels[i]);
        if (*dir && strcmp(dir, ".") != 0 && !strlist_has(&dirs, dir))
        strlist_push(&dirs, dir);
        free(dir);
    }
    strlist_sort(&dirs);

    for (i = 0; i < count; i++) {
        const char *rel = rels[i];
        const char *compiler;
        char *obj;
        size_t d;

        if (!compile_is_source(rel))
        continue;
        compiler = compile_is_cxx_source(rel) ? cxx : cc;
        obj = xasprintf("build/obj/%s.o", rel);
        strlist_push(&objects, obj);

        argv = NULL;
        argc = 0;
        argv_push(&argv, &argc, compiler);
        argv_push(&argv, &argc, "-c");
        argv_push(&argv, &argc, "-o");
        argv_push(&argv, &argc, obj);
        for (d = 0; d < dirs.count; d++) {
            char *flag = xasprintf("-I%s", dirs.items[d]);
            argv_push(&argv, &argc, flag);
            free(flag);
        }
        argv_push(&argv, &argc, rel);
        plan_push_argv(plan, argv, argc);
        free(obj);
    }

    output = xasprintf("build/%s", project_output_name(root));
    plan->output = output;

    argv = NULL;
    argc = 0;
    argv_push(&argv, &argc, linker);
    argv_push(&argv, &argc, "-o");
    argv_push(&argv, &argc, output);
    for (i = 0; i < objects.count; i++)
    argv_push(&argv, &argc, objects.items[i]);
    plan_push_argv(plan, argv, argc);

    strlist_free(&dirs);
    strlist_free(&objects);
    clear_err(err);
    return true;
}

bool compile_plan_build(const char *root, const char *const *rels,
size_t count, CompilePlan *plan, char **err)
{
    char *make = NULL;
    char *cc = NULL;
    char *cxx = NULL;
    bool need_c = false;
    bool need_cxx = false;
    size_t i;
    bool ok;

    if (compile_has_makefile(root)) {
        make = compile_find_program("make");
        if (!make) {
            set_err(err,
            "make not found in PATH (required by the project Makefile)");
            return false;
        }
        ok = compile_plan_make_ex(root, make,
                                  compile_make_supports_trace(make),
                                  plan, err);
        free(make);
        return ok;
    }

    for (i = 0; i < count; i++) {
        if (!compile_is_source(rels[i]))
        continue;
        if (compile_is_cxx_source(rels[i]))
        need_cxx = true;
        else
        need_c = true;
    }
    if (!need_c && !need_cxx) {
        set_err(err, "No C/C++ source files to compile");
        return false;
    }
    if (need_c) {
        cc = compile_find_program("cc");
        if (!cc)
        cc = compile_find_program("gcc");
        if (!cc)
        cc = compile_find_program("clang");
    }
    if (need_cxx) {
        cxx = compile_find_program("c++");
        if (!cxx)
        cxx = compile_find_program("g++");
        if (!cxx)
        cxx = compile_find_program("clang++");
    }
    ok = compile_plan_direct(root, rels, count, cc, cxx, plan, err);
    free(cc);
    free(cxx);
    return ok;
}

static bool mkdir_p(const char *path, char **err)
{
    char *tmp;
    size_t i;
    size_t n;

    if (!path || !*path)
    return true;
    tmp = xstrdup(path);
    n = strlen(tmp);
    for (i = 1; i < n; i++) {
        if (tmp[i] != '/' && tmp[i] != '\\')
        continue;
        tmp[i] = '\0';
        if (compile_mkdir(tmp) != 0 && errno != EEXIST) {
            set_err(err, "Cannot create directory %s: %s", tmp,
            strerror(errno));
            free(tmp);
            return false;
        }
        tmp[i] = '/';
    }
    if (compile_mkdir(tmp) != 0 && errno != EEXIST) {
        set_err(err, "Cannot create directory %s: %s", tmp, strerror(errno));
        free(tmp);
        return false;
    }
    free(tmp);
    return true;
}

static bool mkdir_parent(const char *root, const char *rel, char **err)
{
    const char *slash = strrchr(rel, '/');
    char *dir;
    char *full;
    bool ok;

    if (!slash)
    return true;
    if (slash == rel)
    return true;
    dir = xstrndup(rel, (size_t)(slash - rel));
    full = path_join(root && *root ? root : ".", dir);
    ok = mkdir_p(full, err);
    free(full);
    free(dir);
    return ok;
}

bool compile_plan_prepare(const char *root, const CompilePlan *plan,
char **err)
{
    size_t i;
    if (!plan)
    return true;
    for (i = 0; i < plan->count; i++) {
        const CompileCommand *cmd = &plan->items[i];
        size_t a;
        for (a = 1; a + 1 < cmd->argc; a++) {
            if (strcmp(cmd->argv[a], "-o") == 0) {
                if (!mkdir_parent(root, cmd->argv[a + 1], err))
                return false;
            }
        }
    }
    if (plan->output && !mkdir_parent(root, plan->output, err))
    return false;
    return true;
}

char *compile_command_display(const CompileCommand *cmd)
{
    Str s;
    size_t i;

    str_init(&s);
    if (!cmd)
    return xstrdup("");
    for (i = 0; i < cmd->argc; i++) {
        const char *arg = cmd->argv[i];
        bool quote = strchr(arg, ' ') || strchr(arg, '\t') ||
        strchr(arg, '"');
        if (i)
        str_putc(&s, ' ');
        if (!quote) {
            str_puts(&s, arg);
            continue;
        }
        str_putc(&s, '"');
        while (*arg) {
            if (*arg == '"' || *arg == '\\')
            str_putc(&s, '\\');
            str_putc(&s, *arg++);
        }
        str_putc(&s, '"');
    }
    if (!s.data)
    s.data = xstrdup("");
    return s.data;
}

/* ------------------------------------------------------------------ */
/* Child process                                                       */
/* ------------------------------------------------------------------ */

bool compile_process_start(CompileProcess *p, const char *cwd,
char *const argv[], char **err)
{
#ifdef _WIN32
    memset(p, 0, sizeof(*p));
    p->fd = -1;
    p->exit_code = -1;
    (void)cwd;
    (void)argv;
    set_err(err, "Compilation is not supported on the Windows console backend");
    return false;
#else
    int fds[2];
    pid_t pid;

    memset(p, 0, sizeof(*p));
    p->fd = -1;
    p->exit_code = -1;
    if (pipe(fds) != 0) {
        set_err(err, "Cannot create compiler pipe: %s", strerror(errno));
        return false;
    }
    pid = fork();
    if (pid < 0) {
        set_err(err, "Cannot start compiler: %s", strerror(errno));
        close(fds[0]);
        close(fds[1]);
        return false;
    }
    if (pid == 0) {
        setpgid(0, 0);
        close(fds[0]);
        if (dup2(fds[1], STDOUT_FILENO) < 0 ||
        dup2(fds[1], STDERR_FILENO) < 0)
        {
            _exit(126);
        }
        close(fds[1]);
        if (cwd && *cwd && chdir(cwd) != 0) {
            fprintf(stderr, "si: cannot enter %s: %s\n", cwd,
            strerror(errno));
            _exit(126);
        }
        execvp(argv[0], argv);
        fprintf(stderr, "si: cannot execute %s: %s\n", argv[0],
        strerror(errno));
        _exit(127);
    }
    setpgid(pid, pid);
    close(fds[1]);
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    p->pid = (long)pid;
    p->fd = fds[0];
    p->running = true;
    p->exit_code = -1;
    clear_err(err);
    return true;
#endif
}

static void drain_fd(CompileProcess *p, Str *out)
{
    char buf[4096];

    if (!p || p->fd < 0)
    return;
    for (;;) {
        ssize_t n = read(p->fd, buf, sizeof(buf));
        if (n > 0) {
            if (out)
            compile_sanitize_append(out, buf, (size_t)n);
            continue;
        }
        if (n == 0) {
            close(p->fd);
            p->fd = -1;
            return;
        }
        if (errno == EINTR)
        continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
        return;
        close(p->fd);
        p->fd = -1;
        return;
    }
}

int compile_process_poll(CompileProcess *p, Str *out)
{
    int status = 0;
    pid_t r;

    if (!p)
    return -1;
    drain_fd(p, out);
    if (!p->running)
    return 0;
#ifndef _WIN32
    r = waitpid((pid_t)p->pid, &status, WNOHANG);
    if (r == 0)
    return 1;
    if (r == (pid_t)p->pid) {
        p->running = false;
        if (WIFEXITED(status))
        p->exit_code = WEXITSTATUS(status);
        else if (WIFSIGNALED(status))
        p->exit_code = 128 + WTERMSIG(status);
        else
        p->exit_code = -1;
        return 0;
    }
    if (r < 0 && errno == EINTR)
    return 1;
    p->running = false;
    p->exit_code = -1;
    return -1;
#else
    p->running = false;
    return 0;
#endif
}

void compile_process_cancel(CompileProcess *p)
{
#ifndef _WIN32
    int i;
    int status = 0;
    pid_t r = 0;

    if (!p || !p->running)
    return;
    p->cancelled = true;
    kill(-(pid_t)p->pid, SIGTERM);
    kill((pid_t)p->pid, SIGTERM);
    for (i = 0; i < 25; i++) {
        struct timespec ts;
        r = waitpid((pid_t)p->pid, &status, WNOHANG);
        if (r == (pid_t)p->pid)
        break;
        if (r < 0 && errno != EINTR)
        break;
        ts.tv_sec = 0;
        ts.tv_nsec = 20 * 1000 * 1000;
        nanosleep(&ts, NULL);
    }
    if (r != (pid_t)p->pid) {
        kill(-(pid_t)p->pid, SIGKILL);
        kill((pid_t)p->pid, SIGKILL);
        while (waitpid((pid_t)p->pid, &status, 0) < 0 && errno == EINTR)
        ;
        r = (pid_t)p->pid;
    }
    p->running = false;
    if (WIFEXITED(status))
    p->exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status))
    p->exit_code = 128 + WTERMSIG(status);
    else
    p->exit_code = 130;
    (void)r;
#else
    (void)p;
#endif
}

void compile_process_close(CompileProcess *p)
{
    if (!p)
    return;
    if (p->running)
    compile_process_cancel(p);
#ifndef _WIN32
    if (p->fd >= 0) {
        close(p->fd);
        p->fd = -1;
    }
#else
    p->fd = -1;
#endif
    p->pid = 0;
}

/* ------------------------------------------------------------------ */
/* Output sanitizing                                                   */
/* ------------------------------------------------------------------ */

static int current_column(const Str *out)
{
    size_t start = 0;
    size_t i;

    if (!out || !out->data)
    return 0;
    for (i = out->len; i > 0; i--) {
        if (out->data[i - 1] == '\n') {
            start = i;
            break;
        }
    }
    return utf8_text_width(out->data + start, out->len - start);
}

static void strip_escape(const char *data, size_t len, size_t *pos)
{
    size_t i = *pos + 1;

    if (i >= len) {
        *pos = len;
        return;
    }
    if (data[i] == '[') {
        i++;
        while (i < len) {
            unsigned char c = (unsigned char)data[i++];
            if (c >= 0x40 && c <= 0x7E)
            break;
        }
    } else if (data[i] == ']')
    {
        i++;
        while (i < len) {
            if ((unsigned char)data[i] == 7) {
                i++;
                break;
            }
            if ((unsigned char)data[i] == 27 && i + 1 < len &&
            data[i + 1] == '\\')
            {
                i += 2;
                break;
            }
            i++;
        }
    } else {
        i++;
    }
    *pos = i;
}

void compile_sanitize_append(Str *out, const char *data, size_t len)
{
    size_t i = 0;
    int col;

    if (!out || !data)
    return;
    col = current_column(out);
    while (i < len) {
        unsigned char c = (unsigned char)data[i];

        if (c == 27) {
            strip_escape(data, len, &i);
            continue;
        }
        if (c == '\r') {
            if (i + 1 < len && data[i + 1] == '\n') {
                i++;
                continue;
            }
            {
                size_t pos = out->len;
                while (pos > 0 && out->data[pos - 1] != '\n')
                pos--;
                out->len = pos;
                if (out->data)
                out->data[pos] = '\0';
                col = 0;
            }
            i++;
            continue;
        }
        if (c == '\b') {
            i++;
            continue;
        }
        if (c == '\t') {
            int spaces = 4 - (col % 4);
            while (spaces-- > 0)
            str_putc(out, ' ');
            col += 4 - (col % 4);
            i++;
            continue;
        }
        if (c == '\n') {
            str_putc(out, '\n');
            col = 0;
            i++;
            continue;
        }
        if (c < 32) {
            i++;
            continue;
        }
        if (c < 0x80) {
            str_putc(out, (char)c);
            col++;
            i++;
            continue;
        }
        {
            uint32_t cp;
            int n = utf8_decode(data + i, len - i, &cp);
            if (n > 0) {
                int w = utf8_cp_width(cp);
                str_append(out, data + i, (size_t)n);
                col += w > 0 ? w : 0;
                i += (size_t)n;
            } else {
                str_putc(out, (char)c);
                col++;
                i++;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Build macro capture                                                 */
/* ------------------------------------------------------------------ */

typedef struct {
    char *name;
    char *value;
    unsigned char state; /* 0 = undefined, 1 = defined, 2 = conflict */
    bool weak;           /* defined, but the value is not statically known */
} ParsedMacro;

static char *shell_word(const char *line, size_t len, size_t *pos)
{
    Str out;
    size_t i = *pos;
    bool started = false;

    str_init(&out);
    while (i < len && !isspace((unsigned char)line[i])) {
        unsigned char c = (unsigned char)line[i];

        started = true;
        if (c == '\'') {
            i++;
            while (i < len && line[i] != '\'')
                str_putc(&out, line[i++]);
            if (i < len)
                i++;
        } else if (c == '"') {
            i++;
            while (i < len && line[i] != '"') {
                if (line[i] == '\\' && i + 1 < len)
                    i++;
                str_putc(&out, line[i++]);
            }
            if (i < len)
                i++;
        } else if (c == '\\' && i + 1 < len) {
            i++;
            str_putc(&out, line[i++]);
        } else {
            str_putc(&out, line[i++]);
        }
    }
    *pos = i;
    if (!started) {
        str_free(&out);
        return NULL;
    }
    if (!out.data)
        out.data = xstrdup("");
    return out.data;
}

static ParsedMacro *parsed_find(ParsedMacro *items, size_t count,
                                const char *name)
{
    size_t i;

    for (i = 0; i < count; i++) {
        if (strcmp(items[i].name, name) == 0)
            return &items[i];
    }
    return NULL;
}

static void parsed_add(ParsedMacro **items, size_t *count, size_t *cap,
                       const char *spec, bool defined, bool weak)
{
    const char *eq = strchr(spec, '=');
    size_t name_len = eq ? (size_t)(eq - spec) : strlen(spec);
    char *name;
    char *value;
    ParsedMacro *m;

    if (name_len == 0)
        return;
    name = xstrndup(spec, name_len);
    value = defined && eq ? xstrdup(eq + 1) : NULL;
    m = parsed_find(*items, *count, name);
    if (!m) {
        if (*count == *cap) {
            *cap = *cap ? *cap * 2 : 16;
            *items = xrealloc(*items, *cap * sizeof(**items));
        }
        m = &(*items)[(*count)++];
        m->name = name;
        m->value = value;
        m->state = defined ? 1 : 0;
        m->weak = weak;
        return;
    }
    free(name);
    if (m->state == 2 || m->state != (defined ? 1 : 0)) {
        m->state = 2;
        free(m->value);
        m->value = NULL;
        free(value);
        return;
    }
    if (!defined) {
        free(value);
        return;
    }
    if ((m->value == NULL) != (value == NULL) ||
        (m->value && strcmp(m->value, value) != 0)) {
        m->state = 2;
        free(m->value);
        m->value = NULL;
        free(value);
        return;
    }
    if (weak)
        m->weak = true;
    free(value);
}

void compile_parse_macros(const char *log, StrList *defines, StrList *undefs,
                          StrList *unknowns)
{
    const char *p = log;
    ParsedMacro *items = NULL;
    size_t count = 0;
    size_t cap = 0;
    size_t i;

    if (!log)
        return;
    while (*p) {
        const char *line_end = strchr(p, '\n');
        size_t len = line_end ? (size_t)(line_end - p) : strlen(p);
        size_t pos = 0;

        while (pos < len) {
            char *word;

            while (pos < len && isspace((unsigned char)p[pos]))
                pos++;
            if (pos >= len)
                break;
            word = shell_word(p, len, &pos);
            if (!word)
                break;
            if (strcmp(word, "-D") == 0 || strcmp(word, "-U") == 0) {
                bool defined = word[1] == 'D';

                free(word);
                while (pos < len && isspace((unsigned char)p[pos]))
                    pos++;
                word = shell_word(p, len, &pos);
                if (word) {
                    if (*word)
                        parsed_add(&items, &count, &cap, word, defined,
                                   false);
                    free(word);
                }
                continue;
            }
            if (word[0] == '-' && (word[1] == 'D' || word[1] == 'U') &&
                word[2] != '\0')
                parsed_add(&items, &count, &cap, word + 2, word[1] == 'D',
                           false);
            free(word);
        }
        p = line_end ? line_end + 1 : p + len;
    }

    for (i = 0; i < count; i++) {
        ParsedMacro *m = &items[i];
        if (m->state == 2) {
            if (unknowns)
                strlist_push(unknowns, m->name);
        } else if (m->state == 1) {
            if (defines) {
                if (m->value) {
                    char *entry = xasprintf("%s=%s", m->name, m->value);

                    strlist_push(defines, entry);
                    free(entry);
                } else {
                    strlist_push(defines, m->name);
                }
            }
        } else if (undefs) {
            strlist_push(undefs, m->name);
        }
        free(m->name);
        free(m->value);
    }
    free(items);
}

/* ------------------------------------------------------------------ */
/* Makefile macro extraction                                          */
/* ------------------------------------------------------------------ */

#define MK_UNKNOWN_MARK '\x1f'
#define MK_MAX_INCLUDE_DEPTH 16
#define MK_MAX_INCLUDE_FILES 64
#define MK_MAX_COND_DEPTH 64

typedef struct {
    char *name;
    char *value;
    bool simple;  /* := value is already expanded */
    bool maybe;   /* assigned inside a conditional branch we cannot decide */
    bool weak;    /* ?= default that the command line may override */
} MkVar;

typedef struct {
    MkVar *vars;
    size_t count;
    size_t cap;
    char *root;
    char **files;
    size_t file_count;
    size_t file_cap;
    /* Macros collected from flag assignments, with the condition state of the
     * assignment.  Extracting at assignment time keeps a known -D from being
     * tainted by a later assignment in an unknown conditional branch. */
    ParsedMacro *macros;
    size_t macro_count;
    size_t macro_cap;
    StrList macro_maybe;
} MkParse;

enum {
    MK_COND_INACTIVE = 0,
    MK_COND_ACTIVE = 1,
    MK_COND_UNKNOWN = 2
};

typedef struct {
    int parent;
    int state;
    bool taken;
} MkCond;

typedef enum {
    MK_ASSIGN_RECURSIVE = 0,
    MK_ASSIGN_SIMPLE,
    MK_ASSIGN_DEFAULT,
    MK_ASSIGN_APPEND,
    MK_ASSIGN_SHELL
} MkAssign;

static MkVar *mk_var_find(MkParse *mk, const char *name, size_t len)
{
    size_t i;

    for (i = 0; i < mk->count; i++) {
        if (strlen(mk->vars[i].name) == len &&
            memcmp(mk->vars[i].name, name, len) == 0)
            return &mk->vars[i];
    }
    return NULL;
}

static MkVar *mk_var_slot(MkParse *mk, const char *name, size_t len)
{
    MkVar *v = mk_var_find(mk, name, len);

    if (v)
        return v;
    if (mk->count == mk->cap) {
        mk->cap = mk->cap ? mk->cap * 2 : 32;
        mk->vars = xrealloc(mk->vars, mk->cap * sizeof(*mk->vars));
    }
    v = &mk->vars[mk->count++];
    memset(v, 0, sizeof(*v));
    v->name = xstrndup(name, len);
    return v;
}

static void mk_parse_free(MkParse *mk)
{
    size_t i;

    for (i = 0; i < mk->count; i++) {
        free(mk->vars[i].name);
        free(mk->vars[i].value);
    }
    free(mk->vars);
    for (i = 0; i < mk->file_count; i++)
        free(mk->files[i]);
    free(mk->files);
    for (i = 0; i < mk->macro_count; i++) {
        free(mk->macros[i].name);
        free(mk->macros[i].value);
    }
    free(mk->macros);
    strlist_free(&mk->macro_maybe);
    free(mk->root);
    memset(mk, 0, sizeof(*mk));
}

static bool mk_ident(const char *s, size_t len)
{
    size_t i;

    if (len == 0)
        return false;
    if (!(isalpha((unsigned char)s[0]) || s[0] == '_'))
        return false;
    for (i = 1; i < len; i++) {
        if (!(isalnum((unsigned char)s[i]) || s[i] == '_'))
            return false;
    }
    return true;
}

static const char *mk_find_close(const char *p, const char *end,
                                 char open, char close)
{
    int level = 1;

    while (p < end) {
        if (*p == open) {
            level++;
        } else if (*p == close) {
            level--;
            if (level == 0)
                return p;
        }
        p++;
    }
    return NULL;
}

static void mk_expand(MkParse *mk, const char *text, size_t len, int depth,
                      Str *out)
{
    size_t i = 0;

    if (depth > 24) {
        str_putc(out, MK_UNKNOWN_MARK);
        return;
    }
    while (i < len) {
        if (text[i] != '$') {
            str_putc(out, text[i++]);
            continue;
        }
        if (i + 1 >= len) {
            str_putc(out, MK_UNKNOWN_MARK);
            i++;
            continue;
        }
        if (text[i + 1] == '$') {
            str_putc(out, '$');
            i += 2;
            continue;
        }
        if (text[i + 1] == '(' || text[i + 1] == '{') {
            char open = text[i + 1];
            char close = open == '(' ? ')' : '}';
            const char *start = text + i + 2;
            const char *close_p = mk_find_close(start, text + len, open, close);

            if (!close_p) {
                str_putc(out, MK_UNKNOWN_MARK);
                break;
            }
            if (close_p > start) {
                size_t n = (size_t)(close_p - start);
                size_t k;
                bool plain = true;

                for (k = 0; k < n; k++) {
                    if (!(isalnum((unsigned char)start[k]) ||
                          start[k] == '_')) {
                        plain = false;
                        break;
                    }
                }
                if (plain && n < 256) {
                    char name[256];
                    MkVar *v;

                    memcpy(name, start, n);
                    name[n] = '\0';
                    v = mk_var_find(mk, name, n);
                    if (v) {
                        if (v->simple) {
                            str_puts(out, v->value);
                        } else {
                            mk_expand(mk, v->value, strlen(v->value),
                                      depth + 1, out);
                        }
                        if (v->maybe || v->weak)
                            str_putc(out, MK_UNKNOWN_MARK);
                    } else {
                        const char *env = getenv(name);

                        if (env)
                            str_puts(out, env);
                    }
                } else {
                    str_putc(out, MK_UNKNOWN_MARK);
                }
            } else {
                str_putc(out, MK_UNKNOWN_MARK);
            }
            i = (size_t)(close_p - text) + 1;
            continue;
        }
        str_putc(out, MK_UNKNOWN_MARK);
        i += 2;
    }
}

static void mk_trim(const char **start, const char **end)
{
    while (*start < *end && isspace((unsigned char)**start))
        (*start)++;
    while (*end > *start && isspace((unsigned char)(*end)[-1]))
        (*end)--;
}

static char *mk_dup_trim(const char *start, const char *end)
{
    mk_trim(&start, &end);
    return xstrndup(start, (size_t)(end - start));
}

static bool mk_starts_word(const char *p, const char *end, const char *word)
{
    size_t n = strlen(word);

    return (size_t)(end - p) >= n && memcmp(p, word, n) == 0 &&
           ((size_t)(end - p) == n || isspace((unsigned char)p[n]));
}

static void mk_next_word(const char **p, const char *end, const char **word,
                         size_t *word_len, const char **rest)
{
    const char *s = *p;

    while (s < end && isspace((unsigned char)*s))
        s++;
    *word = s;
    while (s < end && !isspace((unsigned char)*s))
        s++;
    *word_len = (size_t)(s - *word);
    *rest = s;
    *p = s;
}

static int mk_state(const MkCond *stack, int n)
{
    return n > 0 ? stack[n - 1].state : MK_COND_ACTIVE;
}

static void mk_cond_push(MkCond *stack, int *n, int *ignored, int parent,
                         int state)
{
    if (*n < MK_MAX_COND_DEPTH) {
        MkCond *f = &stack[*n];

        f->parent = parent;
        f->state = state;
        f->taken = state == MK_COND_ACTIVE;
        (*n)++;
    } else {
        (*ignored)++;
    }
}

static void mk_cond_else(MkCond *f)
{
    int state;

    if (f->parent == MK_COND_INACTIVE) {
        state = MK_COND_INACTIVE;
    } else if (f->parent == MK_COND_UNKNOWN) {
        state = MK_COND_UNKNOWN;
    } else if (f->state == MK_COND_ACTIVE) {
        state = MK_COND_INACTIVE;
    } else if (f->state == MK_COND_INACTIVE) {
        state = f->taken ? MK_COND_INACTIVE : MK_COND_ACTIVE;
    } else {
        state = f->taken ? MK_COND_INACTIVE : MK_COND_UNKNOWN;
    }
    f->state = state;
}

static bool mk_eval_ifeq(MkParse *mk, const char *rest, const char *end,
                         bool *known, bool *equal)
{
    const char *p = rest;
    char *a = NULL;
    char *b = NULL;

    *known = false;
    *equal = false;
    while (p < end && isspace((unsigned char)*p))
        p++;
    if (p < end && *p == '(') {
        const char *close = mk_find_close(p + 1, end, '(', ')');
        const char *comma = NULL;
        const char *q;
        int level = 0;

        if (!close)
            return false;
        for (q = p + 1; q < close; q++) {
            if (*q == '(')
                level++;
            else if (*q == ')')
                level--;
            else if (*q == ',' && level == 0) {
                comma = q;
                break;
            }
        }
        if (!comma)
            return false;
        a = mk_dup_trim(p + 1, comma);
        b = mk_dup_trim(comma + 1, close);
    } else {
        size_t pos = 0;
        size_t n = (size_t)(end - rest);

        a = shell_word(rest, n, &pos);
        while (pos < n && isspace((unsigned char)rest[pos]))
            pos++;
        b = shell_word(rest, n, &pos);
    }
    if (a && b) {
        Str ea;
        Str eb;

        str_init(&ea);
        str_init(&eb);
        mk_expand(mk, a, strlen(a), 0, &ea);
        mk_expand(mk, b, strlen(b), 0, &eb);
        if (!(ea.data && memchr(ea.data, MK_UNKNOWN_MARK, ea.len)) &&
            !(eb.data && memchr(eb.data, MK_UNKNOWN_MARK, eb.len))) {
            *known = true;
            *equal = strcmp(ea.data ? ea.data : "",
                            eb.data ? eb.data : "") == 0;
        }
        str_free(&ea);
        str_free(&eb);
    }
    free(a);
    free(b);
    return true;
}

static bool mk_eval_ifdef(MkParse *mk, const char *rest, const char *end,
                          bool *known, bool *defined)
{
    const char *p = rest;
    const char *word = NULL;
    size_t len = 0;

    *known = false;
    while (p < end && isspace((unsigned char)*p))
        p++;
    mk_next_word(&p, end, &word, &len, &rest);
    if (!mk_ident(word, len))
        return false;
    {
        char name[256];

        if (len >= sizeof(name))
            return false;
        memcpy(name, word, len);
        name[len] = '\0';
        {
            MkVar *v = mk_var_find(mk, name, len);

            if (v) {
                /* A weak value may be overridden to empty on the command
                 * line, so ifdef cannot be decided statically. */
                if (v->maybe || v->weak)
                    return true;
                *defined = v->value[0] != '\0';
                *known = true;
            } else {
                const char *env = getenv(name);

                *defined = env && *env;
                *known = true;
            }
        }
    }
    return true;
}

static void mk_list_push_unique(StrList *list, const char *name)
{
    size_t i;

    for (i = 0; i < list->count; i++) {
        if (strcmp(list->items[i], name) == 0)
            return;
    }
    strlist_push(list, name);
}

static void mk_macro_token(const char *spec, bool defined, bool maybe,
                           bool force_weak, ParsedMacro **items,
                           size_t *count, size_t *cap, StrList *maybe_names)
{
    const char *eq = strchr(spec, '=');
    size_t name_len = eq ? (size_t)(eq - spec) : strlen(spec);
    bool weak = force_weak || strchr(spec, MK_UNKNOWN_MARK) != NULL;

    if (name_len == 0 || memchr(spec, MK_UNKNOWN_MARK, name_len))
        return;
    {
        char *name = xstrndup(spec, name_len);

        if (maybe) {
            mk_list_push_unique(maybe_names, name);
        } else if (!defined) {
            if (!weak)
                parsed_add(items, count, cap, name, false, false);
        } else if (weak) {
            parsed_add(items, count, cap, name, true, true);
        } else {
            parsed_add(items, count, cap, spec, true, false);
        }
        free(name);
    }
}

static void mk_extract_macros(const char *text, size_t len, bool maybe,
                              bool force_weak, ParsedMacro **items,
                              size_t *count, size_t *cap,
                              StrList *maybe_names)
{
    size_t pos = 0;

    while (pos < len) {
        char *word;

        while (pos < len && isspace((unsigned char)text[pos]))
            pos++;
        if (pos >= len)
            break;
        word = shell_word(text, len, &pos);
        if (!word)
            break;
        if (strcmp(word, "-D") == 0 || strcmp(word, "-U") == 0) {
            bool defined = word[1] == 'D';

            free(word);
            while (pos < len && isspace((unsigned char)text[pos]))
                pos++;
            word = shell_word(text, len, &pos);
            if (word) {
                if (*word)
                    mk_macro_token(word, defined, maybe, force_weak, items,
                                   count, cap, maybe_names);
                free(word);
            }
            continue;
        }
        if (word[0] == '-' && (word[1] == 'D' || word[1] == 'U') &&
            word[2] != '\0')
            mk_macro_token(word + 2, word[1] == 'D', maybe, force_weak, items,
                           count, cap, maybe_names);
        free(word);
    }
}

static bool mk_flags_name(const char *name)
{
    static const char *const keys[] = {
        "CPPFLAGS", "CFLAGS", "CXXFLAGS", "CCFLAGS", "DEFINES"
    };
    size_t i;

    for (i = 0; i < SI_ARRAY_LEN(keys); i++) {
        if (strstr(name, keys[i]))
            return true;
    }
    return false;
}

static bool mk_parse_assignment(const char *start, const char *end,
                                char **name_out, char **value_out,
                                MkAssign *op_out)
{
    const char *p = start;
    const char *eq = NULL;
    MkAssign op = MK_ASSIGN_RECURSIVE;
    const char *name_start;
    const char *name_end;

    while (p < end && isspace((unsigned char)*p))
        p++;
    for (;;) {
        if (mk_starts_word(p, end, "override")) {
            p += 8;
            while (p < end && isspace((unsigned char)*p))
                p++;
        } else if (mk_starts_word(p, end, "export")) {
            p += 6;
            while (p < end && isspace((unsigned char)*p))
                p++;
        } else {
            break;
        }
    }
    name_start = p;
    while (p < end && *p != '=' && *p != ':' && *p != '?' && *p != '+' &&
           *p != '!')
        p++;
    if (p >= end)
        return false;
    name_end = p;
    if (*p == '!') {
        if (p + 1 >= end || p[1] != '=')
            return false;
        op = MK_ASSIGN_SHELL;
        eq = p + 1;
    } else if (*p == '+') {
        if (p + 1 >= end || p[1] != '=')
            return false;
        op = MK_ASSIGN_APPEND;
        eq = p + 1;
    } else if (*p == '?') {
        if (p + 1 >= end || p[1] != '=')
            return false;
        op = MK_ASSIGN_DEFAULT;
        eq = p + 1;
    } else if (*p == ':') {
        if (p + 1 < end && p[1] == '=') {
            op = MK_ASSIGN_SIMPLE;
            eq = p + 1;
        } else if (p + 2 < end && p[1] == ':' && p[2] == '=') {
            op = MK_ASSIGN_SIMPLE;
            eq = p + 2;
        } else {
            return false; /* target-specific or rule separator */
        }
    } else {
        eq = p;
    }
    mk_trim(&name_start, &name_end);
    if (!mk_ident(name_start, (size_t)(name_end - name_start)))
        return false;
    *name_out = xstrndup(name_start, (size_t)(name_end - name_start));
    eq++;
    while (eq < end && isspace((unsigned char)*eq))
        eq++;
    *value_out = xstrndup(eq, (size_t)(end - eq));
    *op_out = op;
    return true;
}

/*
 * Expand one assignment chunk and collect the -D/-U macros it contributes.
 * Extracting per assignment (rather than from the final variable value) keeps
 * known flags from becoming "maybe" just because another branch appends to the
 * same variable.
 */
static void mk_note_flags(MkParse *mk, const char *name, const char *value,
                          bool maybe, bool force_weak)
{
    Str out;

    if (!mk_flags_name(name))
        return;
    str_init(&out);
    mk_expand(mk, value, strlen(value), 0, &out);
    mk_extract_macros(out.data ? out.data : "", out.len, maybe, force_weak,
                      &mk->macros, &mk->macro_count, &mk->macro_cap,
                      &mk->macro_maybe);
    str_free(&out);
}

static void mk_assign(MkParse *mk, const char *start, const char *end,
                      bool maybe)
{
    char *name = NULL;
    char *value = NULL;
    MkAssign op;
    MkVar *v;

    if (!mk_parse_assignment(start, end, &name, &value, &op))
        return;
    v = mk_var_find(mk, name, strlen(name));
    if (op == MK_ASSIGN_DEFAULT) {
        if (v) {
            free(name);
            free(value);
            return;
        }
        {
            const char *env = getenv(name);

            if (env) {
                free(value);
                value = xstrdup(env);
            }
        }
        mk_note_flags(mk, name, value, maybe, true);
        v = mk_var_slot(mk, name, strlen(name));
        v->value = value;
        v->simple = false;
        v->weak = true;
        v->maybe = maybe;
        free(name);
        return;
    }
    if (op == MK_ASSIGN_APPEND) {
        if (!v) {
            const char *env = getenv(name);

            v = mk_var_slot(mk, name, strlen(name));
            v->simple = false;
            v->value = env ? xstrdup(env) : xstrdup("");
        }
        mk_note_flags(mk, name, value, maybe, false);
        if (v->simple) {
            Str out;
            size_t old_len;

            str_init(&out);
            mk_expand(mk, value, strlen(value), 0, &out);
            old_len = strlen(v->value);
            v->value = xrealloc(v->value, old_len + out.len + 2);
            v->value[old_len] = ' ';
            memcpy(v->value + old_len + 1, out.data ? out.data : "",
                   out.len + 1);
            str_free(&out);
        } else {
            size_t old_len = strlen(v->value);
            size_t add_len = strlen(value);

            v->value = xrealloc(v->value, old_len + add_len + 2);
            v->value[old_len] = ' ';
            memcpy(v->value + old_len + 1, value, add_len + 1);
        }
        v->maybe = v->maybe || maybe;
        free(name);
        free(value);
        return;
    }
    if (!v)
        v = mk_var_slot(mk, name, strlen(name));
    free(v->value);
    if (op == MK_ASSIGN_SIMPLE) {
        Str out;

        str_init(&out);
        mk_expand(mk, value, strlen(value), 0, &out);
        v->value = xstrdup(out.data ? out.data : "");
        str_free(&out);
        v->simple = true;
        mk_note_flags(mk, name, value, maybe, false);
        free(value);
    } else if (op == MK_ASSIGN_SHELL) {
        /* A shell assignment can produce any flag string; stay conservative. */
        v->value = xstrdup("\x1f");
        v->simple = true;
        free(value);
    } else {
        mk_note_flags(mk, name, value, maybe, false);
        v->value = value;
        v->simple = false;
    }
    v->maybe = v->maybe || maybe;
    free(name);
}

static bool mk_file_seen(const MkParse *mk, const char *path)
{
    size_t i;

    for (i = 0; i < mk->file_count; i++) {
        if (strcmp(mk->files[i], path) == 0)
            return true;
    }
    return false;
}

static bool mk_add_file(MkParse *mk, const char *path)
{
    if (mk_file_seen(mk, path))
        return false;
    if (mk->file_count >= MK_MAX_INCLUDE_FILES)
        return false;
    if (mk->file_count == mk->file_cap) {
        mk->file_cap = mk->file_cap ? mk->file_cap * 2 : 8;
        mk->files = xrealloc(mk->files, mk->file_cap * sizeof(*mk->files));
    }
    mk->files[mk->file_count++] = xstrdup(path);
    return true;
}

static bool mk_parse_file(MkParse *mk, const char *path, int depth);

static void mk_process_include(MkParse *mk, const char *rest,
                               const char *end, int depth)
{
    Str expanded;
    const char *p;
    const char *stop;

    str_init(&expanded);
    mk_expand(mk, rest, (size_t)(end - rest), 0, &expanded);
    if (expanded.data && memchr(expanded.data, MK_UNKNOWN_MARK,
                                expanded.len)) {
        str_free(&expanded);
        return;
    }
    p = expanded.data;
    stop = expanded.data + expanded.len;
    while (p < stop) {
        const char *word;
        size_t len;
        char *name;
        char *path;

        while (p < stop && isspace((unsigned char)*p))
            p++;
        if (p >= stop)
            break;
        word = p;
        while (p < stop && !isspace((unsigned char)*p))
            p++;
        len = (size_t)(p - word);
        name = xstrndup(word, len);
        path = name[0] == '/' ? xstrdup(name) : path_join(mk->root, name);
        if (path_is_file(path)) {
            char *abs = path_abs(path);

            if (abs && mk_add_file(mk, abs))
                mk_parse_file(mk, abs, depth + 1);
            free(abs);
        }
        free(path);
        free(name);
    }
    str_free(&expanded);
}

static void mk_handle_line(MkParse *mk, const char *line, size_t len,
                           int depth, MkCond *stack, int *nstack,
                           int *ignored, bool *in_define)
{
    const char *word = NULL;
    const char *rest = NULL;
    size_t word_len = 0;
    const char *p = line;
    const char *end = line + len;
    int state = mk_state(stack, *nstack);

    while (p < end && isspace((unsigned char)*p))
        p++;
    if (p >= end)
        return;
    if (*p == '#')
        return;
    if (*in_define) {
        if (mk_starts_word(p, end, "endef"))
            *in_define = false;
        return;
    }
    mk_next_word(&p, end, &word, &word_len, &rest);
    if (word_len == 5 && memcmp(word, "define", 5) == 0) {
        *in_define = true;
        return;
    }
    if (word_len == 4 && memcmp(word, "ifeq", 4) == 0) {
        int parent = state;
        int next = parent == MK_COND_INACTIVE ? MK_COND_INACTIVE :
                   MK_COND_UNKNOWN;
        bool known = false;
        bool equal = false;

        if (parent != MK_COND_INACTIVE &&
            mk_eval_ifeq(mk, rest, end, &known, &equal)) {
            if (known)
                next = equal ? MK_COND_ACTIVE : MK_COND_INACTIVE;
            if (parent == MK_COND_UNKNOWN && next == MK_COND_ACTIVE)
                next = MK_COND_UNKNOWN;
        }
        mk_cond_push(stack, nstack, ignored, parent, next);
        return;
    }
    if (word_len == 5 && memcmp(word, "ifneq", 5) == 0) {
        int parent = state;
        int next = parent == MK_COND_INACTIVE ? MK_COND_INACTIVE :
                   MK_COND_UNKNOWN;
        bool known = false;
        bool equal = false;

        if (parent != MK_COND_INACTIVE &&
            mk_eval_ifeq(mk, rest, end, &known, &equal)) {
            if (known)
                next = equal ? MK_COND_INACTIVE : MK_COND_ACTIVE;
            if (parent == MK_COND_UNKNOWN && next == MK_COND_ACTIVE)
                next = MK_COND_UNKNOWN;
        }
        mk_cond_push(stack, nstack, ignored, parent, next);
        return;
    }
    if (word_len == 5 && memcmp(word, "ifdef", 5) == 0) {
        int parent = state;
        int next = parent == MK_COND_INACTIVE ? MK_COND_INACTIVE :
                   MK_COND_UNKNOWN;
        bool known = false;
        bool defined = false;

        if (parent != MK_COND_INACTIVE &&
            mk_eval_ifdef(mk, rest, end, &known, &defined) && known)
            next = defined ? MK_COND_ACTIVE : MK_COND_INACTIVE;
        if (parent == MK_COND_UNKNOWN && next == MK_COND_ACTIVE)
            next = MK_COND_UNKNOWN;
        mk_cond_push(stack, nstack, ignored, parent, next);
        return;
    }
    if (word_len == 6 && memcmp(word, "ifndef", 6) == 0) {
        int parent = state;
        int next = parent == MK_COND_INACTIVE ? MK_COND_INACTIVE :
                   MK_COND_UNKNOWN;
        bool known = false;
        bool defined = false;

        if (parent != MK_COND_INACTIVE &&
            mk_eval_ifdef(mk, rest, end, &known, &defined) && known)
            next = defined ? MK_COND_INACTIVE : MK_COND_ACTIVE;
        if (parent == MK_COND_UNKNOWN && next == MK_COND_ACTIVE)
            next = MK_COND_UNKNOWN;
        mk_cond_push(stack, nstack, ignored, parent, next);
        return;
    }
    if (word_len == 4 && memcmp(word, "else", 4) == 0) {
        MkCond *f;

        if (*ignored > 0 || *nstack == 0)
            return;
        f = &stack[*nstack - 1];
        mk_cond_else(f);
        while (rest < end && isspace((unsigned char)*rest))
            rest++;
        if (rest >= end) {
            if (f->state == MK_COND_ACTIVE)
                f->taken = true;
            return;
        }
        {
            const char *p2 = rest;
            const char *w2 = NULL;
            const char *r2 = NULL;
            size_t w2_len = 0;

            mk_next_word(&p2, end, &w2, &w2_len, &r2);
            if (f->state == MK_COND_ACTIVE) {
                bool known = false;
                bool equal = false;
                bool defined = false;

                if (w2_len == 4 && memcmp(w2, "ifeq", 4) == 0) {
                    known = mk_eval_ifeq(mk, r2, end, &known, &equal) &&
                            known;
                    f->state = known ?
                               (equal ? MK_COND_ACTIVE : MK_COND_INACTIVE) :
                               MK_COND_UNKNOWN;
                } else if (w2_len == 5 && memcmp(w2, "ifneq", 5) == 0) {
                    known = mk_eval_ifeq(mk, r2, end, &known, &equal) &&
                            known;
                    f->state = known ?
                               (equal ? MK_COND_INACTIVE : MK_COND_ACTIVE) :
                               MK_COND_UNKNOWN;
                } else if (w2_len == 5 && memcmp(w2, "ifdef", 5) == 0) {
                    known = mk_eval_ifdef(mk, r2, end, &known, &defined) &&
                            known;
                    f->state = known ?
                               (defined ? MK_COND_ACTIVE : MK_COND_INACTIVE) :
                               MK_COND_UNKNOWN;
                } else if (w2_len == 6 && memcmp(w2, "ifndef", 6) == 0) {
                    known = mk_eval_ifdef(mk, r2, end, &known, &defined) &&
                            known;
                    f->state = known ?
                               (defined ? MK_COND_INACTIVE : MK_COND_ACTIVE) :
                               MK_COND_UNKNOWN;
                } else {
                    f->state = MK_COND_UNKNOWN;
                }
                if (f->state == MK_COND_ACTIVE)
                    f->taken = true;
            } else if (f->state == MK_COND_UNKNOWN) {
                f->state = MK_COND_UNKNOWN;
            }
        }
        return;
    }
    if (word_len == 5 && memcmp(word, "endif", 5) == 0) {
        if (*ignored > 0)
            (*ignored)--;
        else if (*nstack > 0)
            (*nstack)--;
        return;
    }
    if (word_len == 7 && memcmp(word, "include", 7) == 0) {
        if (state == MK_COND_ACTIVE && depth < MK_MAX_INCLUDE_DEPTH)
            mk_process_include(mk, rest, end, depth);
        return;
    }
    if ((word_len == 8 && memcmp(word, "-include", 8) == 0) ||
        (word_len == 8 && memcmp(word, "sinclude", 8) == 0)) {
        if (state == MK_COND_ACTIVE && depth < MK_MAX_INCLUDE_DEPTH)
            mk_process_include(mk, rest, end, depth);
        return;
    }
    if (state == MK_COND_INACTIVE)
        return;
    if (*p == '\0')
        return;
    mk_assign(mk, line, end, state == MK_COND_UNKNOWN);
}

static bool mk_parse_file(MkParse *mk, const char *path, int depth)
{
    char *text = NULL;
    size_t len = 0;
    const char *p;
    const char *end;
    Str logical;
    MkCond stack[MK_MAX_COND_DEPTH];
    int nstack = 0;
    int ignored = 0;
    bool in_define = false;

    if (depth > MK_MAX_INCLUDE_DEPTH)
        return false;
    if (!file_read_all(path, SI_MAX_FILE_SIZE, &text, &len, NULL))
        return false;
    str_init(&logical);
    p = text;
    end = text + len;
    while (p < end) {
        const char *line_end = memchr(p, '\n', (size_t)(end - p));
        size_t line_len = line_end ? (size_t)(line_end - p) : (size_t)(end - p);

        if (line_len > 0 && p[line_len - 1] == '\r')
            line_len--;
        if (line_len > 0 && p[0] != '\t') {
            str_append(&logical, p, line_len);
            if (line_len > 0 && logical.data[logical.len - 1] == '\\') {
                logical.len--;
                logical.data[logical.len] = '\0';
                str_putc(&logical, ' ');
                p = line_end ? line_end + 1 : end;
                continue;
            }
        } else if (line_len > 0) {
            str_clear(&logical);
        }
        {
            size_t i;
            bool escaped = false;
            size_t cut = logical.len;

            for (i = 0; i < logical.len; i++) {
                if (logical.data[i] == '\\') {
                    escaped = !escaped;
                    continue;
                }
                if (logical.data[i] == '#' && !escaped) {
                    cut = i;
                    break;
                }
                escaped = false;
            }
            if (cut < logical.len)
                logical.len = cut;
        }
        if (logical.len > 0 && logical.data[0] != '\t')
            mk_handle_line(mk, logical.data, logical.len, depth, stack,
                           &nstack, &ignored, &in_define);
        str_clear(&logical);
        p = line_end ? line_end + 1 : end;
    }
    str_free(&logical);
    free(text);
    return true;
}

bool compile_parse_makefile(const char *root, const char *path,
                            StrList *defines, StrList *weak_defines,
                            StrList *undefs, StrList *unknowns, char **err)
{
    MkParse mk;
    size_t i;
    bool ok;

    memset(&mk, 0, sizeof(mk));
    mk.root = root ? path_abs(root) : NULL;
    if (!mk.root)
        mk.root = xstrdup(root ? root : ".");
    strlist_init(&mk.macro_maybe);
    ok = mk_parse_file(&mk, path, 0);
    if (!ok && err)
        set_err(err, "cannot read %s", path);
    for (i = 0; i < mk.macro_count; i++) {
        ParsedMacro *m = &mk.macros[i];

        if (m->state == 2) {
            mk_list_push_unique(unknowns, m->name);
        } else if (m->state == 1) {
            if (m->weak) {
                /* Definitely defined, but the value comes from the shell. */
                mk_list_push_unique(weak_defines, m->name);
            } else if (m->value) {
                char *entry = xasprintf("%s=%s", m->name, m->value);

                strlist_push(defines, entry);
                free(entry);
            } else {
                strlist_push(defines, m->name);
            }
        } else {
            mk_list_push_unique(undefs, m->name);
        }
    }
    for (i = 0; i < mk.macro_maybe.count; i++)
        mk_list_push_unique(unknowns, mk.macro_maybe.items[i]);
    strlist_sort(defines);
    strlist_sort(weak_defines);
    strlist_sort(undefs);
    strlist_sort(unknowns);
    mk_parse_free(&mk);
    return ok;
}
