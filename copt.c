/**
 * @file copt.c
 * @author Warren Mann (warren@nonvol.io)
 * @brief Command line options defined in any module, merged at link time.
 * @details Every COPT_OPTIONS array is placed in a section named
 * copt, and the linker puts them one after another. On ELF platforms it
 * defines __start_copt and __stop_copt around a section whose name
 * is a c identifier; Apple's linker does the same for
 * section$start$__DATA$copt and section$end$__DATA$copt. On Windows,
 * where lld defines neither, the arrays go in copt$m, and this file puts
 * a marker array in copt$a and another in copt$z: the GNU linker and
 * lld alike merge sections whose names differ only after a $ in the order of
 * those names, so the markers come before and after every array. The
 * section is walked as one array of pointers, skipping NULL entries: those that applications add, and any
 * zero padding the compiler or linker leaves between arrays to align them.
 *
 * copt_parse() keeps the options it has read, and their arguments, at
 * the front of argv: each one found after an operand is moved down past the
 * operands, which keep their order, so when it is done the operands are
 * together at the end.
 * @version 0.0.1
 * @date 2026-11-03
 * @copyright Copyright (c) 2026
 */

#include <string.h>

#include "copt.h"

#if defined(__APPLE__)
extern copt_t *const copt_start[] __asm("section$start$__DATA$copt");
extern copt_t *const copt_stop[] __asm("section$end$__DATA$copt");
#elif defined(_WIN32)
/// @brief The markers before and after the arrays, each a NULL entry, which
/// the walk skips. Not const, so they go in the same kind of section as the
/// applications' arrays.
__attribute__((section("copt$a"), used)) COPT_NO_SANITIZE static copt_t *copt_start[] = {NULL};
__attribute__((section("copt$z"), used)) COPT_NO_SANITIZE static copt_t *copt_stop[] = {NULL};
#else
extern copt_t *const __start_copt[];
extern copt_t *const __stop_copt[];
#define copt_start __start_copt
#define copt_stop __stop_copt
#endif

static copt_error_t copt_argument(int argc, char *const argv[], int i, void *ctx, int *used, copt_t **opt);
static copt_error_t copt_group(int argc, char *const argv[], int i, void *ctx, int *used, copt_t **opt);
static copt_t *copt_lookup(const char *name, size_t length);
static void copt_move(char **argv, int to, int from, int count);
static copt_error_t copt_run(int argc, char **argv, bool permute, void *ctx, int *index, copt_t **option);
static copt_t *const *copt_skip(copt_t *const *p);
static copt_error_t copt_take(copt_t *opt, const char *value, void *ctx);

/// @brief Makes sure the section exists, so the program links even if it
/// defines no options.
COPT_OPTIONS static copt_t *copt_none[] = {NULL};

size_t copt_count(void) {
    size_t count = 0;
    for (copt_t *const *p = copt_skip(copt_start); p < copt_stop; p = copt_skip(p + 1)) {
        count++;
    }
    return count;
}

copt_t *copt_find(const char *name) {
    if (name == NULL) {
        return NULL;
    }
    return copt_lookup(name, strlen(name));
}

copt_t *copt_get(size_t index) {
    for (copt_t *const *p = copt_skip(copt_start); p < copt_stop; p = copt_skip(p + 1)) {
        if (index == 0) {
            return *p;
        }
        index--;
    }
    return NULL;
}

copt_error_t copt_parse(int argc, char *argv[], void *ctx, int *index, copt_t **option) {
    return copt_run(argc, argv, true, ctx, index, option);
}

copt_error_t copt_parse_ordered(int argc, char *const argv[], void *ctx, int *index, copt_t **option) {
    // Without permuting, copt_run() never moves an argument, so argv
    // isn't written through the cast.
    return copt_run(argc, (char **)argv, false, ctx, index, option);
}

copt_error_t copt_print(FILE *stream) {
    copt_t *const *p;
    size_t width = 0;
    if (stream == NULL) {
        return COPT_ERROR;
    }
    for (p = copt_skip(copt_start); p < copt_stop; p = copt_skip(p + 1)) {
        if ((*p)->option != NULL) {
            size_t length = strlen((*p)->option) + ((*p)->type == COPT_ARG_NONE ? 0 : 6);
            if (length > width) {
                width = length;
            }
        }
    }
    for (p = copt_skip(copt_start); p < copt_stop; p = copt_skip(p + 1)) {
        const copt_t *opt = *p;
        if (opt->option == NULL) {
            if (opt->description != NULL) {
                fprintf(stream, "%s\n", opt->description);
            }
            continue;
        }
        size_t length = strlen(opt->option);
        fprintf(stream, "  %s", opt->option);
        if (opt->type == COPT_ARG_REQUIRED) {
            fputs("=<arg>", stream);
            length += 6;
        } else if (opt->type == COPT_ARG_OPTIONAL) {
            fputs("[=arg]", stream);
            length += 6;
        }
        if (opt->description != NULL) {
            fputc(' ', stream);
            for (size_t dots = width - length + 2; dots > 0; dots--) {
                fputc('.', stream);
            }
            fprintf(stream, " %s", opt->description);
        }
        fputc('\n', stream);
    }
    return ferror(stream) ? COPT_ERROR : COPT_OK;
}

/// @brief Reads the option, or group of options, at argv[i].
/// @param used Set to the number of arguments taken: 1, or 2 when an option's
/// argument is the next one; or 0 if argv[i] is an operand.
/// @param opt Set to the option last found, which on an error is the option
/// the error was found with, or NULL.
/// @return COPT_OK or the error that stops parsing.
static copt_error_t copt_argument(int argc, char *const argv[], int i, void *ctx, int *used, copt_t **opt) {
    const char *arg = argv[i];
    const char *equal = strchr(arg, '=');
    size_t length = equal != NULL ? (size_t)(equal - arg) : strlen(arg);
    *used = 1;
    *opt = copt_lookup(arg, length);
    if (*opt == NULL) {
        if (arg[0] != '-' || arg[1] == '\0') {
            *used = 0;
            return COPT_OK;
        }
        if (arg[1] == '-') {
            return COPT_NO_MATCH;
        }
        return copt_group(argc, argv, i, ctx, used, opt);
    }
    switch ((*opt)->type) {
    case COPT_ARG_NONE:
        if (equal != NULL) {
            (*opt)->present = true;
            return COPT_UNEXPECTED_ARGUMENT;
        }
        return copt_take(*opt, NULL, ctx);
    case COPT_ARG_OPTIONAL:
        return copt_take(*opt, equal != NULL ? equal + 1 : NULL, ctx);
    case COPT_ARG_REQUIRED:
        if (equal != NULL) {
            return copt_take(*opt, equal + 1, ctx);
        }
        if (i + 1 < argc && argv[i + 1] != NULL) {
            *used = 2;
            return copt_take(*opt, argv[i + 1], ctx);
        }
        (*opt)->present = true;
        return COPT_MISSING_ARGUMENT;
    default:
        (*opt)->present = true;
        return COPT_ERROR;
    }
}

/// @brief Reads argv[i], which starts with a single '-' and isn't an option's
/// name, as a group of one-character options: "-in" is "-i -n".
/// @details An option that takes an argument takes the rest of the group,
/// after an '=' if it starts with one ("-n5", "-in5", "-in=5"). If nothing is
/// left, a COPT_ARG_REQUIRED option takes the next argument and a
/// COPT_ARG_OPTIONAL one has none. Arguments as for copt_argument().
static copt_error_t copt_group(int argc, char *const argv[], int i, void *ctx, int *used, copt_t **opt) {
    const char *arg = argv[i];
    char name[3] = {'-', '\0', '\0'};
    for (size_t j = 1; arg[j] != '\0'; j++) {
        name[1] = arg[j];
        *opt = copt_lookup(name, 2);
        if (*opt == NULL) {
            return COPT_NO_MATCH;
        }
        const char *rest = arg + j + 1;
        bool equal = *rest == '=';
        if (equal) {
            rest++;
        }
        switch ((*opt)->type) {
        case COPT_ARG_NONE: {
            if (equal) {
                (*opt)->present = true;
                return COPT_UNEXPECTED_ARGUMENT;
            }
            copt_error_t err = copt_take(*opt, NULL, ctx);
            if (err != COPT_OK) {
                return err;
            }
            break;
        }
        case COPT_ARG_OPTIONAL:
            return copt_take(*opt, equal || *rest != '\0' ? rest : NULL, ctx);
        case COPT_ARG_REQUIRED:
            if (equal || *rest != '\0') {
                return copt_take(*opt, rest, ctx);
            }
            if (i + 1 < argc && argv[i + 1] != NULL) {
                *used = 2;
                return copt_take(*opt, argv[i + 1], ctx);
            }
            (*opt)->present = true;
            return COPT_MISSING_ARGUMENT;
        default:
            (*opt)->present = true;
            return COPT_ERROR;
        }
    }
    return COPT_OK;
}

/// @brief Returns the first option named by the length characters at name.
static copt_t *copt_lookup(const char *name, size_t length) {
    for (copt_t *const *p = copt_skip(copt_start); p < copt_stop; p = copt_skip(p + 1)) {
        const char *option = (*p)->option;
        if (option != NULL && strncmp(option, name, length) == 0 && option[length] == '\0') {
            return *p;
        }
    }
    return NULL;
}

/// @brief Moves the count arguments (1 or 2) at argv[from] down to argv[to],
/// and those from argv[to] to argv[from - 1] up past them, in order.
static void copt_move(char **argv, int to, int from, int count) {
    if (to < from) {
        char *moving[2] = {argv[from], count > 1 ? argv[from + 1] : NULL};
        memmove(&argv[to + count], &argv[to], (size_t)(from - to) * sizeof(argv[0]));
        for (int k = 0; k < count; k++) {
            argv[to + k] = moving[k];
        }
    }
}

/// @brief Parses the command line, for copt_parse() if permute is true
/// and for copt_parse_ordered() if not. Arguments as for those.
static copt_error_t copt_run(int argc, char **argv, bool permute, void *ctx, int *index, copt_t **option) {
    copt_t *const *p;
    copt_error_t err = COPT_OK;
    copt_t *opt = NULL;
    // argv[next] is where the next option goes; argv[i] is the next to read.
    // Without permuting they are always the same.
    int i = 1, next = 1;
    for (p = copt_skip(copt_start); p < copt_stop; p = copt_skip(p + 1)) {
        (*p)->value = NULL;
        (*p)->present = false;
        (*p)->stop_value = 0;
    }
    if (argc < 1) {
        next = argc < 0 ? 0 : argc;
    } else if (argv == NULL) {
        i = 0;
        err = COPT_ERROR;
        goto done;
    }
    while (i < argc) {
        int used;
        opt = NULL;
        if (argv[i] == NULL) {
            err = COPT_ERROR;
            goto done;
        }
        if (strcmp(argv[i], "--") == 0) {
            copt_move(argv, next, i, 1);
            next++;
            break;
        }
        err = copt_argument(argc, argv, i, ctx, &used, &opt);
        if (err != COPT_OK) {
            goto done;
        }
        if (used == 0) {
            if (!permute) {
                break;
            }
            i++;
            continue;
        }
        copt_move(argv, next, i, used);
        next += used;
        i += used;
    }
    i = next;
    opt = NULL;
    for (p = copt_skip(copt_start); p < copt_stop; p = copt_skip(p + 1)) {
        if ((*p)->option != NULL && !(*p)->present && (*p)->missing != NULL) {
            int stop = (*p)->missing(*p, ctx);
            if (stop != 0) {
                (*p)->stop_value = stop;
                opt = *p;
                err = COPT_STOPPED;
                break;
            }
        }
    }
done:
    if (index != NULL) {
        *index = i;
    }
    if (option != NULL) {
        *option = err == COPT_OK ? NULL : opt;
    }
    return err;
}

/// @brief Returns p, or the first entry after it that isn't NULL, or
/// copt_stop.
static copt_t *const *copt_skip(copt_t *const *p) {
    while (p < copt_stop && *p == NULL) {
        p++;
    }
    return p;
}

/// @brief Records that opt was given, with value, and calls its validate
/// callback.
/// @return COPT_OK, or COPT_STOPPED if the callback returned
/// non-zero, which is kept in opt->stop_value.
static copt_error_t copt_take(copt_t *opt, const char *value, void *ctx) {
    opt->present = true;
    opt->value = value;
    int stop = opt->validate != NULL ? opt->validate(opt, ctx) : 0;
    if (stop != 0) {
        opt->stop_value = stop;
        return COPT_STOPPED;
    }
    return COPT_OK;
}
