/*
 * These are C++ keywords but legal C identifiers.  A C file must be able to
 * call functions with these names.
 */
int new(int value)
{
    return value + 1;
}

int delete(int value)
{
    return new(value);
}

int class(int value)
{
    return delete(value);
}

int reserved_name_probe(void)
{
    return class(1);
}

/*
 * Section/init annotations after the declarator are macros, not the name.
 * __gss_desc is a real variable whose name starts with __ and must remain
 * the declarator, not the type.
 */
#define __read_mostly
#define __initmv
#define __maybe_unused

struct annotation_ops {
    void (*setup)(void);
};

static void annotation_setup(void)
{
}

static struct annotation_ops annotation_link_ops __read_mostly = {
    .setup = annotation_setup,
};

struct annotation_ops annotation_mv __initmv = {
    .setup = annotation_setup,
};

extern const struct annotation_ops __gss_desc;
const struct annotation_ops __gss_desc = { 0 };

int annotation_flags __maybe_unused = 1;

/*
 * A static variable in this translation unit must bind only here; it must
 * not swallow the project function visibility_target() referenced from
 * main.c.  The reverse direction (local use) must stay a variable use.
 */
static bool visibility_target __read_mostly;

int visibility_local_use(void)
{
    return visibility_target;
}
