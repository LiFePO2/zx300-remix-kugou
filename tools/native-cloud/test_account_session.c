#define _GNU_SOURCE
/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdlib.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif
#include "account_session.h"

static char dir[256];
static void put(const char *name, const char *contents, mode_t mode)
{
    char path[512]; snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *fp = fopen(path, "wb"); assert(fp);
    if (contents) assert(fputs(contents, fp) >= 0);
    fclose(fp);
    if (chmod(path, mode)) { perror(path); assert(0); }
}

static bool token(const char *name, bool numeric)
{
    char path[512], out[64];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    return account_token_file(path, out, sizeof(out), numeric);
}

int main(int argc, char **argv)
{
#ifdef _WIN32
    snprintf(dir, sizeof(dir), "%s", argc > 1 ? argv[1] : "kgacct-test");
    (void)_mkdir(dir);
#else
    (void)argc; (void)argv;
    char tmpl[256] = "/tmp/kgacct.XXXXXX";
    assert(mkdtemp(tmpl));
    snprintf(dir, sizeof(dir), "%s", tmpl);
#endif

    /* Missing, empty and over-long values are not a saved login. */
    assert(!token("missing", false));
    put("empty", "", 0600);
    assert(!token("empty", false));
    char big[512]; memset(big, 'a', sizeof(big) - 1); big[sizeof(big) - 1] = 0;
    put("long", big, 0600);
    assert(!token("long", false));
#ifndef _WIN32
    /* Group/other readable or writable token files are rejected. */
    put("world", "fixture-token", 0644);
    assert(!token("world", false));
    put("group", "fixture-token", 0640);
    assert(!token("group", false));
#endif
    /* Owner-only token: CR/LF trimmed in place. */
    put("token", "fixture-token\r\n", 0600);
    assert(token("token", false));
    {
        char path[512], out[64];
        snprintf(path, sizeof(path), "%s/token", dir);
        assert(account_token_file(path, out, sizeof(out), false));
        assert(!strcmp(out, "fixture-token"));
        assert(!account_token_file(path, out, 8, false));
    }
    /* userid must be all digits, never a flag or path. */
    put("uid", "123456789012\n", 0600);
    assert(token("uid", true));
    put("uid_bad", "12x\n", 0600);
    assert(!token("uid_bad", true));
    put("uid_neg", "-1\n", 0600);
    assert(!token("uid_neg", true));

    struct account_session state = {.saved = true};
    account_result(&state, "daily", false, "", "error=collection_request_failed\n");
    assert(state.saved && !state.expired);
    account_result(&state, "daily", false, "", "error=account_unavailable\n");
    assert(state.saved && !state.expired);
    account_result(&state, "daily", false, "", "error=login_required\n");
    assert(state.saved && state.expired);
    account_result(&state, "account", true, "account\t1\tfixture\n", "");
    assert(state.saved && !state.expired);
    account_result(&state, "account", false, "", "error=account_unavailable");
    assert(state.saved && !state.expired);
    account_result(&state, "account", false, "", "error=login_required\n");
    assert(state.expired);
    account_result(&state, "login-poll", true, "login\t801\n", "");
    assert(state.expired);
    account_result(&state, "login-poll", true, "login\t803\n", "");
    assert(state.saved && !state.expired);
    account_result(&state, "logout", false, "", "failure");
    assert(state.saved);
    account_result(&state, "logout", true, "", "");
    assert(!state.saved && !state.expired);
    account_result(&state, "daily", false, "", "error=login_required\n");
    assert(!state.saved && !state.expired);
    account_result(&state, "account", true, "login\t8821\n", "");
    assert(!state.saved && !state.expired);
    account_result(&state, "account", true, "account\t1\tfixture\n", "");
    assert(state.saved && !state.expired);
    return 0;
}
