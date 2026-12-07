/* btree: a key-value store in one file. Reads commands from standard input:
 *
 *   put KEY VALUE     store VALUE (the rest of the line) under KEY
 *   get KEY           print the value, or (not found)
 *   del KEY           remove KEY (prints (not found) if absent)
 *   scan [FROM [TO]]  print "KEY VALUE" for keys in [FROM, TO), in order
 *   count             print the number of keys
 *   begin / commit / rollback
 *   check             verify the tree; print ok or the problem
 *   stats             print depth, page counts, and cache figures
 */
#include "btree.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static btree_t g_bt; /* holds the page cache: keep it off the stack */

/* Splits off the next space-separated word. */
static char *next_word(char **line)
{
    char *s = *line;
    while (*s == ' ') {
        s++;
    }
    if (*s == '\0') {
        *line = s;
        return NULL;
    }
    char *word = s;
    while (*s != ' ' && *s != '\0') {
        s++;
    }
    if (*s == ' ') {
        *s++ = '\0';
    }
    *line = s;
    return word;
}

static void scan(char *from, char *to)
{
    static bt_cursor_t cur;
    const uint8_t *start = (const uint8_t *)(from ? from : "");
    if (bt_seek(&cur, &g_bt, start, from ? strlen(from) : 0) != BT_OK) {
        puts("error: cannot read the tree");
        return;
    }
    for (; cur.valid; bt_next(&cur)) {
        size_t klen;
        size_t vlen;
        const uint8_t *key = bt_cursor_key(&cur, &klen);
        if (to && key_compare(key, klen, (const uint8_t *)to, strlen(to)) >= 0) {
            break;
        }
        const uint8_t *val = bt_cursor_value(&cur, &vlen);
        printf("%.*s %.*s\n", (int)klen, (const char *)key, (int)vlen, (const char *)val);
    }
}

/* Runs one command line. Returns false if it failed. */
static bool run(char *line)
{
    char *cmd = next_word(&line);
    if (cmd == NULL || cmd[0] == '#') {
        return true; /* blank line or comment */
    }
    if (strcmp(cmd, "put") == 0) {
        char *key = next_word(&line);
        if (key == NULL) {
            puts("error: put needs a key");
            return false;
        }
        int rc = bt_put(&g_bt, (uint8_t *)key, strlen(key), (uint8_t *)line, strlen(line));
        if (rc == BT_TOO_LARGE) {
            printf("error: keys hold 1 to %d bytes, values at most %d\n", MAX_KEY, MAX_VALUE);
        } else if (rc != BT_OK) {
            puts("error: put failed");
        }
        return rc == BT_OK;
    }
    if (strcmp(cmd, "get") == 0 || strcmp(cmd, "del") == 0) {
        char *key = next_word(&line);
        if (key == NULL) {
            printf("error: %s needs a key\n", cmd);
            return false;
        }
        int rc;
        if (cmd[0] == 'g') {
            uint8_t val[MAX_VALUE];
            size_t vlen;
            rc = bt_get(&g_bt, (uint8_t *)key, strlen(key), val, &vlen);
            if (rc == BT_OK) {
                printf("%.*s\n", (int)vlen, (const char *)val);
            }
        } else {
            rc = bt_delete(&g_bt, (uint8_t *)key, strlen(key));
        }
        if (rc == BT_NOT_FOUND) {
            puts("(not found)");
        } else if (rc != BT_OK) {
            printf("error: %s failed\n", cmd);
            return false;
        }
        return true;
    }
    if (strcmp(cmd, "scan") == 0) {
        char *from = next_word(&line);
        char *to = next_word(&line);
        scan(from, to);
        return true;
    }
    if (strcmp(cmd, "count") == 0) {
        printf("%llu\n", (unsigned long long)g_bt.keys);
        return true;
    }
    if (strcmp(cmd, "begin") == 0 || strcmp(cmd, "commit") == 0 || strcmp(cmd, "rollback") == 0) {
        int rc = cmd[0] == 'b'   ? bt_begin(&g_bt)
                 : cmd[0] == 'c' ? bt_commit(&g_bt)
                                 : bt_rollback(&g_bt);
        if (rc != BT_OK) {
            printf("error: %s failed\n", cmd);
        }
        return rc == BT_OK;
    }
    if (strcmp(cmd, "check") == 0) {
        char err[256];
        if (bt_check(&g_bt, err, sizeof(err)) == BT_OK) {
            puts("ok");
            return true;
        }
        printf("check failed: %s\n", err);
        return false;
    }
    if (strcmp(cmd, "stats") == 0) {
        bt_stats_t s;
        if (bt_stats(&g_bt, &s) != BT_OK) {
            puts("error: cannot read the tree");
            return false;
        }
        const pager_stats_t *p = &g_bt.pager.stats;
        printf("keys %llu\ndepth %d\nleaves %zu\ninternal %zu\npages %zu\nfree %zu\nfill %.0f%%\n",
               (unsigned long long)s.keys,
               s.depth,
               s.leaves,
               s.internals,
               s.pages,
               s.free,
               s.fill * 100);
        printf("cache hits %zu\npage reads %zu\npage writes %zu\njournaled %zu\nrecovered %zu\n",
               p->hits,
               p->reads,
               p->writes,
               p->journaled,
               p->recoveries);
        return true;
    }
    printf("error: unknown command '%s'\n", cmd);
    return false;
}

int main(int argc, char *argv[])
{
    if (argc != 2) {
        fprintf(stderr, "Usage: %s FILE   (commands on standard input)\n", argv[0]);
        return 2;
    }
    if (bt_open(&g_bt, argv[1]) != BT_OK) {
        fprintf(stderr, "%s: cannot open, or not a btree-store file\n", argv[1]);
        return 3;
    }
    if (g_bt.pager.stats.recoveries > 0) {
        fprintf(stderr, "recovered: rolled back an unfinished transaction\n");
    }
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    int status = 0;
    while ((len = getline(&line, &cap, stdin)) >= 0) {
        if (len > 0 && line[len - 1] == '\n') {
            line[--len] = '\0';
        }
        if (!run(line)) {
            status = 1;
        }
    }
    free(line);
    bt_close(&g_bt);
    return status;
}
