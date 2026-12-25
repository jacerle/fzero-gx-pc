/*
 * Static .rel module registry replacing Dolphin OSLink/OSLinkFixed/OSUnlink and
 * main_rel's dynamic rel_load_module / RelDest.
 */

#include "sdk/sdk_internal.h"

#include <dolphin/os.h>
#include <dolphin/os/OSInternal.h>

#include <ctype.h>
#include <string.h>

#define FZGX_REL_MAX_ENTRIES 32u

static FzgxRelEntry s_entries[FZGX_REL_MAX_ENTRIES];
static u32 s_entry_count;

void fzgx_rel_reset(void) {
    memset(s_entries, 0, sizeof(s_entries));
    s_entry_count = 0u;
}

static const char *basename_of(const char *path) {
    const char *slash = path;
    const char *p = path;
    if (path == NULL) {
        return "";
    }
    while (*p != '\0') {
        if (*p == '/' || *p == '\\') {
            slash = p + 1;
        }
        p++;
    }
    return slash;
}

static BOOL ascii_eq_ci(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return FALSE;
    }
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return FALSE;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0') ? TRUE : FALSE;
}

BOOL fzgx_rel_register(const char *name, FzgxRelFn prolog, FzgxRelFn epilog, FzgxRelFn unresolved) {
    u32 i;
    if (name == NULL || prolog == NULL) {
        return FALSE;
    }
    for (i = 0u; i < s_entry_count; i++) {
        if (ascii_eq_ci(s_entries[i].name, name)) {
            s_entries[i].prolog = prolog;
            s_entries[i].epilog = epilog;
            s_entries[i].unresolved = unresolved;
            return TRUE;
        }
    }
    if (s_entry_count >= FZGX_REL_MAX_ENTRIES) {
        return FALSE;
    }
    s_entries[s_entry_count].name = name;
    s_entries[s_entry_count].prolog = prolog;
    s_entries[s_entry_count].epilog = epilog;
    s_entries[s_entry_count].unresolved = unresolved;
    s_entry_count++;
    return TRUE;
}

const FzgxRelEntry *fzgx_rel_find(const char *path) {
    const char *base;
    u32 i;
    if (path == NULL) {
        return NULL;
    }
    base = basename_of(path);
    for (i = 0u; i < s_entry_count; i++) {
        if (ascii_eq_ci(s_entries[i].name, path) || ascii_eq_ci(s_entries[i].name, base)) {
            OSReport("[rel] Loaded static module: %s\n", s_entries[i].name);
            return &s_entries[i];
        }
    }
    return NULL;
}

/* ---------------------------------------------------------------- OSLink / OSUnlink stubs */

void OSSetStringTable(const void *table) {
    __OSStringTable = (void *)table;
}

BOOL OSLink(OSModuleInfo *newModule, void *bss) {
    (void)newModule;
    (void)bss;
    return TRUE;
}

BOOL OSLinkFixed(OSModuleInfo *newModule, void *bss) {
    (void)newModule;
    (void)bss;
    return TRUE;
}

BOOL OSUnlink(OSModuleInfo *oldModule) {
    (void)oldModule;
    return TRUE;
}
