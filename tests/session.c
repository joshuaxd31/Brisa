/* Run with one existing, caller-owned scratch directory. Never use the default profile. */
#include "../tabs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "FAIL session.c:%d: %s\n", __LINE__, #expr); exit(1); \
} } while (0)

static WCHAR folder[MAX_PATH], file[MAX_PATH], temp[MAX_PATH];

static size_t snapshot(BYTE *bytes, size_t capacity)
{
    FILE *f = _wfopen(file, L"rb");
    CHECK(f);
    size_t n = fread(bytes, 1, capacity, f);
    CHECK(feof(f) && !ferror(f) && !fclose(f));
    return n;
}

static void unchanged(const BYTE *expected, size_t n)
{
    BYTE actual[8192];
    CHECK(snapshot(actual, sizeof actual) == n && !memcmp(actual, expected, n));
}

static void undo(void)
{
    Tabs s = {0};
    Tab *keep = tab_append(&s, L"https://keep.test/");
    CHECK(keep && tab_append(&s, L""));
    s.selected = 1;
    tab_remove(&s, 0);
    CHECK(s.selected == 0 && s.count == 1 && tab_reopen(&s) && s.open[1] == keep);
    CHECK(!tab_reopen(&s));
    for (int i = 0; i <= UNDO_LIMIT; i++) {
        Tab *t = tab_append(&s, L"https://closed.test/");
        CHECK(t);
        t->zoom = 100 + i;
        tab_remove(&s, 2);
    }
    CHECK(s.undo == UNDO_LIMIT && s.count == 2);
    for (int i = UNDO_LIMIT; i > 0; i--) {
        CHECK(tab_reopen(&s));
        CHECK(s.open[s.count - 1]->zoom == 100 + i);
    }
    CHECK(!tab_reopen(&s));
    tabs_free(&s);
}

static void round_trip(void)
{
    Tabs s = {0};
    CHECK(tabs_load(&s, folder) && s.lock && s.restore && !s.count && !s.dark && !s.hide_meter);
    Tab *a = tab_append(&s, L""), *b = tab_append(&s, L"https://b.test/0");
    CHECK(a && b && tab_append(&s, L"http://c.test/"));
    s.selected = 1;
    s.dark = TRUE;
    wcscpy(a->label, L"Pesta\u00f1a");
    a->zoom = 60;
    b->zoom = 200;
    WCHAR url[64];
    for (int i = 1; i <= HISTORY + 2; i++) {
        swprintf(url, ARRAYSIZE(url), L"https://b.test/%d", i);
        CHECK(tab_visit(b, url, -1));
        b->items[b->at].scroll = i * 17;
        b->items[b->at].position = 5000000000LL + i;
    }
    CHECK(b->count == HISTORY && b->at == HISTORY - 1);
    CHECK(tab_visit(b, L"https://b.test/4", 1)); /* Leave forward history. */
    CHECK(tabs_store(&s));
    BYTE saved[8192];
    size_t n = snapshot(saved, sizeof saved);

    /* Input and the undo stack must not even change the serialized bytes. */
    b->draft = _wcsdup(L"unsubmitted address");
    b->form = _wcsdup(L"unsubmitted form");
    wcscpy(b->find, L"search text");
    CHECK(b->draft && b->form && tab_append(&s, L"https://closed.test/"));
    tab_remove(&s, 3);
    CHECK(s.undo == 1 && tabs_store(&s));
    unchanged(saved, n);
    tabs_free(&s);

    CHECK(tabs_load(&s, folder) && s.count == 3 && s.selected == 1 && !s.undo);
    CHECK(s.restore && s.dark && !s.hide_meter && !tab_reopen(&s));
    a = s.open[0];
    b = s.open[1];
    CHECK(a->zoom == 60 && !wcscmp(a->label, L"Pesta\u00f1a") && !*a->items[0].url);
    CHECK(a->items[0].scroll == -1 && a->items[0].position == -1);
    CHECK(!wcscmp(s.open[2]->items[0].url, L"http://c.test/"));
    CHECK(!b->draft && !b->form && !*b->find && b->zoom == 200 && b->count == HISTORY && b->at == 1);
    for (int j = 0; j < HISTORY; j++) {
        Entry *e = &b->items[j];
        swprintf(url, ARRAYSIZE(url), L"https://b.test/%d", j + 3);
        CHECK(!wcscmp(e->url, url) && e->scroll == (j + 3) * 17);
        CHECK(e->position == 5000000000LL + j + 3 && e->paused);
    }
    CHECK(tab_visit(b, L"https://b.test/branch", -1) && b->count == 3 && b->at == 2);

    s.restore = s.dark = FALSE;
    s.hide_meter = TRUE;
    CHECK(tabs_store(&s) && s.count == 3 && snapshot(saved, sizeof saved) == 4 * sizeof(DWORD));
    tabs_free(&s);
    CHECK(tabs_load(&s, folder) && !s.restore && !s.dark && s.hide_meter && !s.count && !s.selected);
    tabs_free(&s);
    CHECK(DeleteFileW(file));
}

static void failures(void)
{
    Tabs owner = {0}, other = {0};
    CHECK(tabs_load(&owner, folder) && tab_append(&owner, L"https://old.test/") && tabs_store(&owner));
    BYTE saved[512];
    size_t n = snapshot(saved, sizeof saved);
    CHECK(!tabs_load(&other, folder) && !other.lock && !other.count);
    CHECK(tab_append(&other, L"https://other.test/") && !tabs_store(&other));
    tabs_free(&other);
    unchanged(saved, n);

    CHECK(tab_append(&owner, L"https://new.test/"));
    CHECK(CreateDirectoryW(temp, NULL)); /* Cannot open the staging file. */
    CHECK(!tabs_store(&owner) && RemoveDirectoryW(temp));
    unchanged(saved, n);
    /* Allow reads, deny replacement after the staging file has been written. */
    HANDLE held = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(held != INVALID_HANDLE_VALUE && !tabs_store(&owner) && CloseHandle(held));
    CHECK(GetFileAttributesW(temp) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND);
    unchanged(saved, n);
    CHECK(tabs_store(&owner));
    tabs_free(&owner);

    held = CreateFileW(file, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(held != INVALID_HANDLE_VALUE);
    CHECK(!tabs_load(&other, folder) && !other.lock && !tabs_store(&other));
    CHECK(CloseHandle(held));
    CHECK(tabs_load(&other, folder) && other.count == 2);
    CHECK(!wcscmp(other.open[1]->items[0].url, L"https://new.test/"));
    tabs_free(&other);
    CHECK(DeleteFileW(file));
}

static void reject(const BYTE *bytes, size_t n)
{
    FILE *f = _wfopen(file, L"wb");
    CHECK(f && fwrite(bytes, 1, n, f) == n && !fclose(f));
    Tabs s = {0};
    CHECK(!tabs_load(&s, folder) && !s.count && !s.undo && !s.lock);
    CHECK(!tabs_store(&s));
    unchanged(bytes, n);
    tabs_free(&s);
}

static void validation(void)
{
    Tabs s = {0};
    CHECK(tabs_load(&s, folder) && tab_append(&s, L""));
    Tab *t = tab_append(&s, L"https://a.test");
    CHECK(t);
    wcscpy(t->label, L"OK");
    CHECK(tabs_store(&s));
    tabs_free(&s);
    BYTE valid[512], bad[512];
    size_t n = snapshot(valid, sizeof valid);
    /* BRT1 byte offsets: header, complete Home tab, then the final tab. */
    enum { TAB = 16 + 32, LENGTH = TAB + 16 + 4, URL = LENGTH + 4, SCROLL = URL + 28, POS = SCROLL + 4 };
    CHECK(n == POS + 8);
    CHECK(tabs_load(&s, folder) && s.count == 2);
    tabs_free(&s);
    for (size_t cut = 0; cut < n; cut++) reject(valid, cut);
    valid[n] = 1;
    reject(valid, n + 1);
    const struct { size_t offset; DWORD value; } mutations[] = {
        {0, 0}, {4, 12}, {4, 0}, {8, TAB_LIMIT + 1}, {12, 2},
        {TAB, 0}, {TAB, HISTORY + 1}, {TAB + 4, 1}, {TAB + 8, 59}, {TAB + 8, 201},
        {TAB + 12, ARRAYSIZE(s.open[0]->label)}, {LENGTH, URL_CAP},
        {URL, 'x' | ('x' << 16)}, {URL + 24, 0}, /* bad scheme; embedded NUL */
        {SCROLL, (DWORD)-2}, {SCROLL, 100000001}, {POS, (DWORD)-2}, {POS + 4, 8}
    };
    for (size_t i = 0; i < ARRAYSIZE(mutations); i++) {
        memcpy(bad, valid, n);
        memcpy(bad + mutations[i].offset, &mutations[i].value, sizeof(DWORD));
        reject(bad, n);
    }
    CHECK(DeleteFileW(file));
    CHECK(tabs_load(&s, folder) && !s.count); /* Failed reads released the lock. */
    tabs_free(&s);
    printf("Rejected %zu truncations, %zu invalid fields and trailing data\n", n, ARRAYSIZE(mutations));
}

int wmain(int argc, WCHAR **argv)
{
    if (argc != 2 || !*argv[1]) {
        fprintf(stderr, "usage: session.exe <existing scratch directory>\n");
        return 2;
    }
    DWORD n = GetFullPathNameW(argv[1], MAX_PATH, folder, NULL);
    CHECK(n && n < MAX_PATH - 48);
    DWORD attr = GetFileAttributesW(folder);
    CHECK(attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT));
    /* Reserve a fresh child exclusively. Never reuse or clean an existing session. */
    wcscat(folder, L"\\session-test");
    CHECK(CreateDirectoryW(folder, NULL));
    wcscat(wcscpy(file, folder), L"\\tabs.bin");
    wcscat(wcscpy(temp, file), L".tmp");
    undo();
    round_trip();
    failures();
    validation();
    CHECK(RemoveDirectoryW(folder));
    puts("PASS session");
    return 0;
}
