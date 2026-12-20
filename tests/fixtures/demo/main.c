#include <stdio.h>
#include "util.h"

#define GREETING "hello"

typedef struct Point {
    int x;
    int y;
} Point;

static int helper(int value)
{
    return value + 1;
}

int main(void)
{
    Point p = {1, 2};
    printf("%s %d\n", GREETING, helper(p.x));
    util_global++; return add(p.x, p.y);
}

int global_counter = 0;
int shadow_value = 1;

int shadow_test(void)
{
    int shadow_value = 2;
    return shadow_value;
}

static int usage(int x)




{
    return x + 2;
}

int use_local_usage(void)
{
    return usage(1);
}

typedef struct CompletionNode {
    Point pos;
    struct CompletionNode *next;
    int alpha, beta;
    Point point_arr[2];
} CompletionNode;

typedef struct {
    int alpha, beta;
} CompletionAnon;

struct CompletionForward;

struct Point completion_origin;
Point completion_world = {1, 2};
struct Point *completion_ptr;
struct Point completion_points[3];
static struct Point shared_point;
int completion_a, completion_b;
struct Point completion_p, *completion_q;
int completion_arr[4];

int completion_demo(void)
{
    int result = 0, other;
    Point local_p, *local_q;
    Point local_arr[2];
    CompletionNode node;
#define COMPLETION_LOCAL_MACRO(x) \
    x + result
    node.pos.x = result + other + local_p.x + local_q->x;
    return node.pos.y + completion_origin.x + completion_world.y +
           completion_ptr->x;
}

enum class CompletionMode;
enum class CompletionMode2 : unsigned;

static int callback_target(int x)
{
    return x;
}

int callback_register_demo(void)
{
    void (*fn)(int) = callback_target;
    (void)fn;
    return 0;
}

int callback_signal_demo(void)
{
    signal(SIGINT, callback_target);
    return 0;
}

#ifdef BRANCH_A
static int branch_alt(void) {
#else
static int branch_main(void) {
#endif
    if (callback_target(1))
        return 1;
    return 0;
}

class BaseThing {
public:
    int base_value;
    void base_method();
};

class Thing : public BaseThing {
public:
    int value;
    static int count;
    static void static_method();
    void method();
    struct Inner { int z; static int inner_count; void inner_method(); };
    int use_this() { return this->value; }
    int read_value() {
        return value;
    }
    Thing make_thing();
    Thing *make_ptr();
};

namespace demo_ns {
class NsThing {
public:
    int ns_value;
    static int ns_count;
    void ns_method();
};
}

static void Thing::static_method() {}
void Thing::method() {}
int Thing::count = 0;
Thing Thing::make_thing() { return Thing(); }
Thing *Thing::make_ptr() { return 0; }
Thing make_global_thing(void);
Thing make_global_thing(void) { return Thing(); }
void demo_ns::NsThing::ns_method() {}

using AliasThing = Thing;

int alias_demo(void)
{
    AliasThing alias;
    alias.value = 2;
    return alias.value;
}

class AlphaThing {
public:
    AlphaThing(int v);
    void ping();
    void call();
};

class BetaThing {
public:
    void ping();
    void call();
};

void AlphaThing::ping() {}
void BetaThing::ping() {}
void AlphaThing::call() { ping(); }
void BetaThing::call() { ping(); }
AlphaThing::AlphaThing(int v) : value(v) {}

template<class T>
struct DemoBox {
    void clear();
};

template<class T>
void
DemoBox<T>::
clear() {}

template<class T = int>
void demo_defaulted(T v) { (void)v; }

int thing_demo(void)
{
    Thing thing;
    thing.value = 1;
    return thing.use_this();
}

int auto_demo(void)
{
    auto made = Thing();
    auto copy = made;
    auto *ptr = &made;
    auto &ref = made;
    auto made2 = made.make_thing();
    auto *made3 = made.make_ptr();
    auto made4 = make_global_thing();
    made.value = 2;
    made2.value = 3;
    made3->value = 4;
    made4.value = 5;
    return ptr->value + ref.value + copy.value + made2.value +
           made3->value + made4.value;
}

template <typename T>
class Box {
public:
    T item;
    void put(T v);
    static int box_count;
};

int template_demo(void)
{
    Box<int> box;
    box.item = 1;
    return box.item;
}

int constexpr_demo(void)
{
    constexpr Thing cthing{};
    cthing.value = 6;
    return cthing.value;
}

typedef int demo_result_t;

typedef struct {
    demo_result_t (*run)(int code);
    demo_result_t (*matrix)[4];
} demo_ops_t;

typedef int (*demo_handler_t)(int);

typedef struct {
    const char *name;
    demo_handler_t handler;
} demo_entry_t;

static int demo_handler_alpha(int x);
static int demo_handler_beta(int x);
static int demo_handler_gamma(int x);
static int demo_handler_delta(int x);
static int demo_handler_epsilon(int x);
static int demo_handler_zeta(int x);
static int demo_handler_eta(int x);
static int demo_handler_theta(int x);
static int demo_handler_iota(int x);
static int demo_handler_kappa(int x);
static int demo_handler_mu(int x);
static int demo_handler_nu(int x);
static int demo_handler_lambda(int x);
static int demo_handler_xi(int x);
static int demo_dispatch_target(int x);
static int demo_if0_after(int x);

static demo_entry_t demo_table[] = {
    {"alpha", demo_handler_alpha},
    {"beta", demo_handler_beta},
};

static demo_entry_t demo_dupe_table[] = {
    {"xi-one", demo_handler_xi},
    {"xi-two", demo_handler_xi},
};

typedef struct {
    const char *name;
    int (*fn)(int);
} demo_dispatch_entry_t;

static demo_dispatch_entry_t demo_dispatch_table[] = {
    {"target", demo_dispatch_target},
};

#define DEMO_TABLE_MAX 4

/*
 * The array dimension names a macro, so the declarator is the identifier
 * before the brackets; the table must own the reference, not DEMO_TABLE_MAX.
 */
static demo_entry_t demo_sized_table[DEMO_TABLE_MAX] = {
    {"mu", demo_handler_mu},
};

#define DEMO_EXPR_LO 0
#define DEMO_EXPR_HI 4

/*
 * The dimension is an expression, so its last identifier is still not the
 * declarator; demo_expr_table must own the reference.
 */
static demo_entry_t demo_expr_table[DEMO_EXPR_HI - DEMO_EXPR_LO] = {
    {"nu", demo_handler_nu},
};

#define DEMO_ALIGN_ATTR

static int demo_attr_array[] DEMO_ALIGN_ATTR = {1, 2};

static int demo_attr_gnu[] __attribute__((aligned(16))) = {3, 4};

static int (*demo_fp_slot)(int) = demo_handler_epsilon;

static int (*demo_fp_table[])(int) = {
    demo_handler_epsilon,
};

static demo_entry_t demo_split_table[]
    = {
    {"gamma", demo_handler_gamma},
};

#if defined(DEMO_COND_TABLE)
static demo_entry_t demo_cond_table[] = {
#else
static demo_entry_t demo_cond_table[] = {
#endif
    {"cond", demo_handler_zeta},
};

static demo_entry_t demo_after_table[] = {
    {"after", demo_handler_eta},
};

static demo_entry_t demo_cond_inner[] = {
#if defined(DEMO_INNER_TABLE)
    {"inner-a", demo_handler_theta},
#else
    {"inner-b", demo_handler_iota},
#endif
};

/*
 * The declarator follows a function-pointer member, so the variable must be
 * named after the token after '}' rather than the member.
 */
static struct {
    const char *name;
    int (*fn)(int);
    int flags;
} demo_anon_table[] = {
    {"kappa", demo_handler_kappa, 1},
    {"lambda", demo_handler_lambda, 2},
};

static int demo_handler_alpha(int x)
{
    return x + 10;
}

static int demo_handler_beta(int x)
{
    return x + 20;
}

static int demo_handler_gamma(int x)
{
    return x + 30;
}

static int demo_handler_delta(int x)
{
    return x + 40;
}

static int demo_handler_epsilon(int x)
{
    return x + 50;
}

static int demo_handler_zeta(int x)
{
    return x + 60;
}

static int demo_handler_eta(int x)
{
    return x + 70;
}

static int demo_handler_theta(int x)
{
    return x + 80;
}

static int demo_handler_iota(int x)
{
    return x + 90;
}

static int demo_handler_kappa(int x)
{
    return x + 100;
}

static int demo_handler_lambda(int x)
{
    return x + 110;
}

static int demo_handler_xi(int x)
{
    return x + 140;
}

static int demo_dispatch_target(int x)
{
    return x + 150;
}

static int demo_dispatch_call(int idx)
{
    return demo_dispatch_table[idx].fn(1);
}

static int demo_handler_mu(int x)
{
    return x + 120;
}

static int demo_handler_nu(int x)
{
    return x + 130;
}

static demo_handler_t demo_saved_handler;

#define DEMO_ARRAY_DIM(n) (n)
#define DEMO_DEFINE(name, value)

struct demo_macro_dim {
    int values[DEMO_ARRAY_DIM(4)];
    const char *names[DEMO_ARRAY_DIM(2)];
};

static int demo_macro_dim_values[DEMO_ARRAY_DIM(3)];

DEMO_DEFINE(demo_bad_macro_arg, demo_macro_payload(struct Demo, value));

extern "C" {
DEMO_BARE_EXTERN_CALL(demo_extern_bogus);
STACK_OF(DemoType) *demo_extern_returns(DemoType *x);
}

DEMO_CHAIN_ONE(DemoType) DEMO_CHAIN_TWO(DemoType);
int demo_attr_probe(int x) DEMO_ATTR(1);

#define DEMO_RETURN_TYPE(type) type

DEMO_RETURN_TYPE(void) demo_macro_prefix_register(void)
{
    demo_saved_handler = demo_handler_beta;
}

int demo_cross_static_probe(void)
{
    return util_internal_only(1);
}

int demo_proto_visibility_probe(void)
{
    demo_proto_only_target(3);
    return 0;
}

int demo_header_static_probe(void)
{
    return util_header_helper(1);
}

static demo_entry_t demo_tail_table[] = {
    {"delta", demo_handler_delta},
};

/*
 * The block comment starts inside a preprocessor line and contains an
 * apostrophe; it must not turn the following lines into code.
 */
#define DEMO_MULTILINE_COMMENT 1 /* comment with an apostrophe
                                    doesn't hide the function below */
static int demo_after_comment(void)
{
    return 1;
}

static int demo_if0_before(int x)
{
#if 0
    if (x) {
    } else {
#endif
    return demo_if0_after(x);
}

static int demo_if0_after(int x)
{
    return x + 2;
}

#define DEMO_API(type) type

DEMO_API(int) demo_macro_return(int x)
{
    return demo_if0_after(x);
}

int demo_shadow_probe(void)
{
    int x = 3, *demo_shadow_target = &x;
    return x + *demo_shadow_target;
}

#ifdef DOXYGEN
void *demo_doxygen_probe(const void *ctx, #type);
#endif

#define demo_doxygen_probe(ctx, type) ((type *)demo_shadow_target())

static void *demo_doxygen_use(void)
{
    return demo_doxygen_probe(0, int);
}

#define demo_release_attr(x)

int demo_attr_owner(int x) demo_release_attr(1)
{
    return x;
}

demo_untyped_main()
{
    return demo_attr_owner(1);
}

struct demo_kr_struct_arg {
    int v;
};

int demo_kr_struct(a, b)
int a;
struct demo_kr_struct_arg b;
{
    return a + b.v;
}

__attribute ((noinline))
demo_attr_untyped(int x)
{
    return x;
}

int demo_attr_untyped_use(void)
{
    return demo_attr_untyped(1);
}

static int demo_param_def(int x
#ifdef DEMO_PARAM_LOCK
    , int lock
#endif
)
{
    return x;
}

class DemoCtor {
public:
    DemoCtor() : demo_ctor_field(1) {}
    int demo_ctor_field;
};

static int demo_cond_paren(int x)
{
#ifdef DEMO_COND_PAREN
    if (x > 0 &&
#else
    if (
#endif
        x < 10)
    {
        return x;
    }
    return 0;
}

int demo_cond_paren_after(void)
{
    return demo_attr_owner(1);
}

static int demo_ptr_return_cb(int x)
{
    return x + 1;
}

static int (*demo_ptr_return(void))(int)
{
    return demo_ptr_return_cb;
}

int demo_ptr_return_use(void)
{
    return demo_ptr_return()(1);
}

static int demo_kr_callback(fn, value)
    int (*fn)(int);
    int value;
{
    return fn(value);
}

int demo_kr_callback_use(void)
{
    return demo_kr_callback(demo_ptr_return_cb, 1);
}

int demo_kr_array(hash, value)
unsigned char hash[];
int value;
{
    return hash[0] + value;
}

int demo_kr_array_use(void)
{
    unsigned char hash[1] = {1};
    return demo_kr_array(hash, 2);
}

int demo_kr_ptr_late(pid, fn, value)
int pid;
int (*fn)(int);
int value;
{
    return fn(pid) + value;
}

int demo_kr_ptr_late_use(int (*fn)(int))
{
    return demo_kr_ptr_late(1, fn, 2);
}

int demo_kr_ptr_macro(pid, fn, value)
int pid;
void (*fn) __P((int));
int value;
{
    (void)fn;
    return pid + value;
}

int demo_kr_multi(demo_kr_left, demo_kr_right)
char *demo_kr_left, *demo_kr_right;
{
    return demo_kr_left[0] + demo_kr_right[0];
}

int demo_kr_multi_use(void)
{
    return demo_kr_multi("a", "b");
}

int demo_empty_proto();

int demo_kr_after_proto(value)
int value;
{
    return value + 1;
}

int demo_of_target OF((int value));

int demo_of_use(void)
{
    return demo_of_target(1);
}

int demo_of_target(int value)
{
    return value;
}

#ifdef DEMO_SHARED_BODY
static int demo_shared_first(void)
#else
static int demo_shared_second(void);
static int demo_shared_second(void)
#endif
{
    return callback_target(2);
}

int demo_proto_before_struct(int value);

struct DemoProtoGuard {
    int value;
};

int demo_proto_before_struct(int value)
{
    return demo_ptr_return_cb(value);
}

#define DEMO_PREFIX_TYPE(arg) arg
#define DEMO_IMPLEMENT_FN(name, type) type name

static DEMO_PREFIX_TYPE(int) int demo_prefixed_real(int value)
{
    return value + 1;
}

static DEMO_IMPLEMENT_FN(demo_generated_prefix, int)
static int demo_prefixed_next(int value)
{
    return value + 2;
}

int demo_prefixed_entry(void)
{
    return demo_prefixed_real(demo_prefixed_next(1));
}

struct DemoThrowQualified {
    int demo_qualified_suffix(int value) const throw()
    {
        return demo_of_target(value);
    }
};

#define DEMO_RETURN_GROUP(type) static type

DEMO_RETURN_GROUP(int) demo_group_prefix(int value)
{
    return value;
}

extern int demo_wrapped_proto __P ((int value));

extern void demo_conditional_proto(void)
#ifdef DEMO_DEBUG_ATTR
    __attribute__((unused))
#else
    __attribute__((noreturn))
#endif
;

int demo_use_grouped(void)
{
    demo_conditional_proto();
    return demo_group_prefix(1) + demo_wrapped_proto(2);
}

static void demo_broken_usage(void)
{
    printf("
demo broken usage line
");
}

int demo_after_broken_string(void)
{
    return demo_of_target(3);
}

#if defined(DEMO_SIGNATURE_GUARD)
static int demo_guarded_signature(void)
{
    return 0;
}
#endif

static int demo_after_conditional_block(int x)
{
    return demo_of_target(x);
}

static int demo_conditional_close_scope(int x)
{
    if (x > 0) {
        x++;
    } else
        x--;
#if defined(DEMO_CONDITIONAL_EXTRA_CLOSE)
    } else {
        x--;
    }
#endif
    if (x)
        demo_of_target(x);
    return demo_of_target(x);
}

static int demo_cond_chain_branch(int x)
{
    if (x == 1) {
        x += 1;
#ifdef DEMO_CHAIN_EXTRA_BRANCH
    } else if (x == 2) {
        x += 2;
#endif
    } else if (x == 3) {
        x += 3;
    }
    return demo_of_target(x);
}

static int demo_cond_shared_open(int x)
{
#if defined(DEMO_SHARED_OPEN_BRANCH)
    if (x > 0) {
#else
    x += 1;
#endif
        x += 2;
    } else
        x -= 1;
    return demo_of_target(x);
}

static int demo_conditional_tail_sentinel(void)
{
    return demo_of_target(0);
}

#define DemoElfW(x) demo_type_##x
static DemoElfW(Word) demo_mixed_macro_proto(int value);
static DemoElfW(Word) demo_mixed_macro_proto(int value)
{
    return demo_of_target(value);
}

struct DemoMacroTyped {
    DemoElfW(Word) field;
};

static int demo_use_mixed_macro(void)
{
    return demo_mixed_macro_proto(4);
}

static int (demo_parenthesized_name) (int value)
{
    return demo_of_target(value);
}

static int demo_use_parenthesized(void)
{
    return demo_parenthesized_name(5);
}

static int demo_cond_split_callee(int value)
{
    return value + 1;
}

static int demo_cond_split_other(int value)
{
    return value + 2;
}

static int demo_cond_split_caller(int value)
{
    int result;
#if 1
    result = demo_cond_split_callee
#else
    result = demo_cond_split_other
#endif
        (value);
    return result;
}

extern int demo_trailing_annotation(const char *name) __THROW;
extern char *demo_trailing_upper_annotation(void) G_GNUC_MALLOC;
extern int demo_lower_annotation(const char *name) internal_function;
extern int demo_combined_annotation(void) FAST_FUNC attribute_hidden;

/*
 * Sparse-style annotations sit between the return type and the name.
 * The function is a real definition, not an annotation macro:
 *   static void __acquires(lock) f(...)
 */
static void __acquires(demo_queue) demo_acquires_annotated(int value)
{
    demo_of_target(value);
}

static void __releases(demo_queue) demo_releases_annotated(int value)
{
    demo_of_target(value);
}

int demo_kr_annotated(a)
int a;
{
    return a + 1;
}

int demo_kr_uppercase_type(a)
VALUE_TYPE *a;
{
    return a != 0;
}

void *visibility_ref(void)
{
    return (void *)&visibility_target;
}
