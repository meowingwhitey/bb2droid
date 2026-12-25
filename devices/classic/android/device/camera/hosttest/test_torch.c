// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * Host test of the torch of camera.q20 (../torch.c, ../torch_node.c). run.sh builds it on Linux with the
 * stand-in log header of stub/, twice:
 *   test_torch       torch.c with a fake kernel in place of torch_node.c: the node's value follows a write only
 *                    after a number of reads (the kernel's work item), a switch-on can be refused, a write can
 *                    fail, and the test can switch the torch off as the kernel's limit would
 *   test_torch_node  torch_node.c against real files in a scratch folder (Q20_TEST_ROOT)
 * Every case runs in a child process of its own with a time limit, so a deadlock shows as a failure.
 *
 *   test_torch [case ...]     all cases when none is named; exit status 0 when every case passed
 */
#define _GNU_SOURCE 1
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "torch.h"

#ifndef Q20_TEST_ROOT
#error Q20_TEST_ROOT must name the scratch folder (run.sh sets it)
#endif

FILE *q20_test_log;
static int g_failed;
static const char *g_case;

#define CHECK(cond, ...)                                              \
    do {                                                              \
        if (!(cond)) {                                                \
            fprintf(stderr, "FAIL %s line %d: ", g_case, __LINE__);   \
            fprintf(stderr, __VA_ARGS__);                             \
            fputc('\n', stderr);                                      \
            g_failed = 1;                                             \
        }                                                             \
    } while (0)

__attribute__((unused)) static long now_ms(void) {
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

__attribute__((unused)) static void nap_ms(long ms) {
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};

    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

__attribute__((unused)) static int log_has(const char *text) {
    char path[256], line[512];
    FILE *f;
    int found = 0;

    snprintf(path, sizeof(path), "%s/log.txt", Q20_TEST_ROOT);
    f = fopen(path, "r");
    if (!f) return 0;
    while (!found && fgets(line, sizeof(line), f)) found = strstr(line, text) != NULL;
    fclose(f);
    return found;
}

#ifndef Q20_TEST_NODE_IO
/* ------------------------------------------------------------------ the fake kernel (state cases) */

static pthread_mutex_t k_lock = PTHREAD_MUTEX_INITIALIZER;
static int k_exists = 1;  /* the node exists */
static int k_lit;         /* what a read gives */
static int k_want = -1;   /* a request the kernel has not done yet */
static int k_left;        /* reads until it is done */
static int k_delay = 3;   /* reads a request takes (the work item) */
static int k_refuse;      /* switch-on requests are never done (a failed check) */
static int k_write_errno; /* writes fail with this errno */
static int k_reads, k_writes, k_last_write = -1;

int q20_torch_node_read(const char *node) {
    int value;

    CHECK(!strcmp(node, Q20_TORCH_NODE), "read of %s", node);
    pthread_mutex_lock(&k_lock);
    if (!k_exists) {
        pthread_mutex_unlock(&k_lock);
        return -ENOENT;
    }
    k_reads++;
    if (k_want >= 0 && k_left-- <= 0) {
        if (!(k_want == 1 && k_refuse)) k_lit = k_want;
        k_want = -1;
    }
    value = k_lit;
    pthread_mutex_unlock(&k_lock);
    return value;
}

int q20_torch_node_write(const char *node, int on) {
    CHECK(!strcmp(node, Q20_TORCH_NODE), "write of %s", node);
    CHECK(on == 0 || on == 1, "write of %d", on);
    pthread_mutex_lock(&k_lock);
    if (!k_exists || k_write_errno) {
        int err = k_exists ? k_write_errno : ENOENT;
        pthread_mutex_unlock(&k_lock);
        return -err;
    }
    k_writes++;
    k_last_write = on;
    k_want = on;
    k_left = k_delay;
    pthread_mutex_unlock(&k_lock);
    return 0;
}

static void kernel_switches_off(void) {
    pthread_mutex_lock(&k_lock);
    k_lit = 0;
    k_want = -1;
    pthread_mutex_unlock(&k_lock);
}

static int reads(void) {
    int n;

    pthread_mutex_lock(&k_lock);
    n = k_reads;
    pthread_mutex_unlock(&k_lock);
    return n;
}

/* ------------------------------------------------------------------ reports */

static pthread_mutex_t r_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t r_cond = PTHREAD_COND_INITIALIZER;
static int r_value[64], r_count, r_inside_set, r_wrong_thread, r_state_seen[64];
static pthread_t g_main;
static struct q20_torch *g_torch;
static volatile int g_in_set;

static void report(void *ctx, int on) {
    /* Calls back into the unit: this deadlocks if the report is made with the unit's lock held. */
    int state = g_torch ? q20_torch_is_on(g_torch) : -1;

    CHECK(ctx == &r_value, "report context %p", ctx);
    pthread_mutex_lock(&r_lock);
    if (r_count < 64) {
        r_state_seen[r_count] = state;
        r_value[r_count++] = on;
    }
    /* Inside means on the caller's thread: the report thread can be at work before q20_torch_set() has returned. */
    r_inside_set |= g_in_set && pthread_equal(pthread_self(), g_main);
    r_wrong_thread |= pthread_equal(pthread_self(), g_main);
    pthread_cond_broadcast(&r_cond);
    pthread_mutex_unlock(&r_lock);
}

/* Waits until there are n reports or ms have passed; returns the number of reports. */
static int wait_reports(int n, long ms) {
    struct timespec end;
    int count;

    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_sec += ms / 1000;
    end.tv_nsec += (ms % 1000) * 1000000L;
    if (end.tv_nsec >= 1000000000L) {
        end.tv_sec++;
        end.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&r_lock);
    while (r_count < n && pthread_cond_timedwait(&r_cond, &r_lock, &end) == 0) {
    }
    count = r_count;
    pthread_mutex_unlock(&r_lock);
    return count;
}

static int set(int on) {
    int rc;

    g_in_set = 1;
    rc = q20_torch_set(g_torch, on);
    g_in_set = 0;
    return rc;
}

static void open_torch(void) {
    g_main = pthread_self();
    CHECK(q20_torch_open(&g_torch, Q20_TORCH_NODE, report, &r_value) == 0, "open");
}

static void check_reports_clean(void) {
    CHECK(!r_inside_set, "a report was made from inside q20_torch_set");
    CHECK(!r_wrong_thread, "a report was made on the caller's thread");
}

/* ------------------------------------------------------------------ cases */

static void case_no_node(void) {
    struct q20_torch *torch = (struct q20_torch *)&r_value;

    k_exists = 0;
    CHECK(q20_torch_open(&torch, Q20_TORCH_NODE, report, &r_value) == -ENOENT, "open without a node");
    CHECK(torch == NULL, "handle without a node");
    CHECK(k_writes == 0, "%d writes without a node", k_writes);
}

static void case_found_on(void) {
    k_lit = 1;
    open_torch();
    CHECK(k_last_write == 0, "a torch found on is switched off (last write %d)", k_last_write);
    CHECK(!q20_torch_is_on(g_torch), "state after the switch-off");
    CHECK(wait_reports(1, 300) == 0, "no report: the framework starts with the torch off");
    CHECK(log_has("found on at start; switched off"), "log line");
    q20_torch_close(g_torch);
}

static void case_on_off(void) {
    open_torch();
    CHECK(set(1) == 0, "switch-on");
    CHECK(q20_torch_is_on(g_torch), "state on");
    CHECK(k_writes == 1 && k_last_write == 1, "one write of 1 (%d writes, last %d)", k_writes, k_last_write);
    CHECK(wait_reports(1, 1000) == 1 && r_value[0] == 1, "report on");
    CHECK(set(0) == 0, "switch-off");
    CHECK(!q20_torch_is_on(g_torch), "state off");
    CHECK(wait_reports(2, 1000) == 2 && r_value[1] == 0, "report off");
    CHECK(wait_reports(3, 300) == 2, "exactly two reports");
    CHECK(log_has("I torch: on") && log_has("I torch: off"), "log lines");
    check_reports_clean();
    q20_torch_close(g_torch);
}

static void case_slow_kernel(void) {
    /* The work item takes 30 reads (about 300 ms): still inside the confirmation time. */
    k_delay = 30;
    open_torch();
    CHECK(set(1) == 0, "switch-on confirmed late");
    CHECK(wait_reports(1, 1000) == 1 && r_value[0] == 1, "report on");
    q20_torch_close(g_torch);
}

static void case_refused(void) {
    long start;
    int rc;

    k_refuse = 1;
    open_torch();
    start = now_ms();
    rc = set(1);
    CHECK(rc == -EUSERS, "a refused switch-on gives -EUSERS (the framework's catchable error), not %d", rc);
    CHECK(now_ms() - start >= Q20_TORCH_CONFIRM_MS - 50 && now_ms() - start < Q20_TORCH_CONFIRM_MS + 1500,
          "waited %ld ms", now_ms() - start);
    CHECK(k_last_write == 0, "the request is withdrawn (last write %d)", k_last_write);
    CHECK(!q20_torch_is_on(g_torch), "state stays off");
    CHECK(wait_reports(1, 300) == 0, "no report");
    CHECK(log_has("did not switch it on"), "log line");
    q20_torch_close(g_torch);
}

static void case_write_fails(void) {
    open_torch();
    k_write_errno = EACCES;
    CHECK(set(1) == -EUSERS, "a failed write gives -EUSERS");
    CHECK(!q20_torch_is_on(g_torch), "state stays off");
    CHECK(wait_reports(1, 300) == 0, "no report");
    CHECK(log_has("cannot write"), "log line");
    q20_torch_close(g_torch);
}

static void case_kernel_switches_off(void) {
    open_torch();
    CHECK(set(1) == 0, "switch-on");
    CHECK(wait_reports(1, 1000) == 1, "report on");
    kernel_switches_off();
    CHECK(wait_reports(2, Q20_TORCH_WATCH_MS + 1500) == 2 && r_value[1] == 0, "report off after the kernel's");
    CHECK(!q20_torch_is_on(g_torch), "state off");
    CHECK(log_has("the kernel switched it off"), "log line");
    check_reports_clean();
    q20_torch_close(g_torch);
}

static void case_no_reads_while_off(void) {
    int before;

    open_torch();
    before = reads();
    nap_ms(2500);
    CHECK(reads() == before, "%d reads while off", reads() - before);
    q20_torch_close(g_torch);
}

static void case_reads_while_on(void) {
    int before, n;

    open_torch();
    CHECK(set(1) == 0, "switch-on");
    before = reads();
    nap_ms(3500);
    n = reads() - before;
    CHECK(n >= 2 && n <= 5, "%d reads in 3.5 s while on (one per %d ms)", n, Q20_TORCH_WATCH_MS);
    q20_torch_close(g_torch);
}

static void case_same_state(void) {
    open_torch();
    CHECK(set(0) == 0, "switch-off while off");
    CHECK(wait_reports(1, 300) == 0, "no report");
    CHECK(set(1) == 0 && set(1) == 0, "switch-on twice");
    CHECK(wait_reports(2, 1000) == 1, "one report for two switch-ons");
    q20_torch_close(g_torch);
}

static void case_quick_toggle(void) {
    int i;

    /* Twenty changes in a row: every report is a real state, the last one is the final state, and the
     * reports alternate (no state twice in a row). */
    open_torch();
    for (i = 0; i < 20; i++) CHECK(set(i % 2 == 0) == 0, "change %d", i);
    nap_ms(500);
    pthread_mutex_lock(&r_lock);
    CHECK(r_count >= 0 && (r_count == 0 || r_value[r_count - 1] == 0), "last report %d of %d",
          r_count ? r_value[r_count - 1] : -1, r_count);
    for (i = 1; i < r_count; i++) CHECK(r_value[i] != r_value[i - 1], "report %d repeats the state", i);
    if (r_count) CHECK(r_value[0] == 1, "first report on");
    pthread_mutex_unlock(&r_lock);
    check_reports_clean();
    q20_torch_close(g_torch);
}

static void case_read_fails_while_on(void) {
    open_torch();
    CHECK(set(1) == 0, "switch-on");
    CHECK(wait_reports(1, 1000) == 1, "report on");
    pthread_mutex_lock(&k_lock);
    k_exists = 0;
    pthread_mutex_unlock(&k_lock);
    nap_ms(2500);
    CHECK(q20_torch_is_on(g_torch), "an unreadable node does not change the state");
    CHECK(wait_reports(2, 100) == 1, "no report");
    CHECK(log_has("cannot read"), "log line");
    q20_torch_close(g_torch);
}

/* The camera with the flash unit is open: the LED is its flash, switched without reports (the camera service shows
 * the torch as not available meanwhile); at the close the state is taken as known, without a report either. */
static void case_held_by_the_camera(void) {
    open_torch();
    CHECK(set(1) == 0, "switch-on (the tile)");
    CHECK(wait_reports(1, 1000) == 1 && r_value[0] == 1, "report on");
    q20_torch_hold(g_torch, 1);
    CHECK(set(0) == 0, "the opening camera switches it off");
    CHECK(set(1) == 0 && set(0) == 0, "the camera fires its flash");
    CHECK(wait_reports(2, 500) == 1, "no report while held");
    CHECK(set(1) == 0, "flash on");
    kernel_switches_off();
    CHECK(wait_reports(2, Q20_TORCH_WATCH_MS + 1500) == 1, "the kernel's own switch-off is not reported while held");
    CHECK(!q20_torch_is_on(g_torch), "but the state follows it");
    q20_torch_hold(g_torch, 0);
    CHECK(wait_reports(2, 500) == 1, "no report at the release");
    CHECK(set(1) == 0 && wait_reports(2, 1000) == 2 && r_value[1] == 1, "reports again after the release");
    check_reports_clean();
    q20_torch_close(g_torch);
}

static const struct {
    const char *name;
    void (*run)(void);
} k_cases[] = {
    {"held_by_the_camera", case_held_by_the_camera},
    {"no_node", case_no_node},
    {"found_on", case_found_on},
    {"on_off", case_on_off},
    {"slow_kernel", case_slow_kernel},
    {"refused", case_refused},
    {"write_fails", case_write_fails},
    {"kernel_switches_off", case_kernel_switches_off},
    {"no_reads_while_off", case_no_reads_while_off},
    {"reads_while_on", case_reads_while_on},
    {"same_state", case_same_state},
    {"quick_toggle", case_quick_toggle},
    {"read_fails_while_on", case_read_fails_while_on},
};

#else
/* ------------------------------------------------------------------ node I/O against real files */

static void path_of(char *out, size_t len, const char *name) {
    snprintf(out, len, "%s/%s", Q20_TEST_ROOT, name);
}

static void put(const char *name, const char *content) {
    char p[256];
    FILE *f;

    path_of(p, sizeof(p), name);
    f = fopen(p, "w");
    CHECK(f != NULL, "create %s", p);
    if (f) {
        fputs(content, f);
        fclose(f);
    }
}

static int read_of(const char *name) {
    char p[256];

    path_of(p, sizeof(p), name);
    return q20_torch_node_read(p);
}

static void content_of(const char *name, char *out, size_t len) {
    char p[256];
    FILE *f;
    size_t n = 0;

    path_of(p, sizeof(p), name);
    f = fopen(p, "r");
    if (f) {
        n = fread(out, 1, len - 1, f);
        fclose(f);
    }
    out[n] = 0;
}

static void case_read_values(void) {
    static const struct {
        const char *content;
        int want;
    } k[] = {{"1\n", 1}, {"0\n", 0}, {"1", 1}, {"0", 0}, {"255\n", 1}, {"00\n", 0},
             {"", -EINVAL}, {"x\n", -EINVAL}, {"1 \n", -EINVAL}, {"-1\n", -EINVAL}, {"\n", -EINVAL}};
    size_t i;

    for (i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        put("brightness", k[i].content);
        CHECK(read_of("brightness") == k[i].want, "%zu: '%s' read %d, want %d", i, k[i].content,
              read_of("brightness"), k[i].want);
    }
    CHECK(read_of("missing") == -ENOENT, "a missing node");
}

static void case_write_values(void) {
    char p[256], c[32];

    put("brightness", "0\n");
    path_of(p, sizeof(p), "brightness");
    CHECK(q20_torch_node_write(p, 1) == 0, "write 1");
    content_of("brightness", c, sizeof(c));
    CHECK(!strcmp(c, "1\n"), "content '%s'", c);
    CHECK(q20_torch_node_write(p, 0) == 0, "write 0");
    content_of("brightness", c, sizeof(c));
    CHECK(!strcmp(c, "0\n"), "content '%s'", c);
}

static void case_write_does_not_create_or_truncate(void) {
    char p[256], c[32];
    struct stat st;

    path_of(p, sizeof(p), "missing");
    CHECK(q20_torch_node_write(p, 1) == -ENOENT, "write to a missing node");
    CHECK(stat(p, &st) != 0, "the missing node was created");
    put("brightness", "0\nrest");
    path_of(p, sizeof(p), "brightness");
    CHECK(q20_torch_node_write(p, 1) == 0, "write 1");
    content_of("brightness", c, sizeof(c));
    CHECK(!strcmp(c, "1\nrest"), "the node was truncated: '%s'", c);
}

static void case_write_to_a_folder(void) {
    char p[256];

    path_of(p, sizeof(p), "folder");
    CHECK(mkdir(p, 0755) == 0, "mkdir");
    CHECK(q20_torch_node_write(p, 1) < 0, "write to a folder");
    CHECK(q20_torch_node_read(p) < 0, "read of a folder");
}

static const struct {
    const char *name;
    void (*run)(void);
} k_cases[] = {
    {"node_read_values", case_read_values},
    {"node_write_values", case_write_values},
    {"node_write_does_not_create_or_truncate", case_write_does_not_create_or_truncate},
    {"node_write_to_a_folder", case_write_to_a_folder},
};
#endif

/* ------------------------------------------------------------------ runner */

static int run_case(int i) {
    pid_t pid;
    int status;
    char cmd[512];

    snprintf(cmd, sizeof(cmd), "rm -rf '%s' && mkdir -p '%s'", Q20_TEST_ROOT, Q20_TEST_ROOT);
    if (system(cmd)) return 1;
    fflush(NULL);
    pid = fork();
    if (pid == 0) {
        char p[256];

        alarm(15);
        g_case = k_cases[i].name;
        snprintf(p, sizeof(p), "%s/log.txt", Q20_TEST_ROOT);
        q20_test_log = fopen(p, "w");
        k_cases[i].run();
        fflush(NULL);
        _exit(g_failed);
    }
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return 1;
    if (WIFSIGNALED(status)) {
        fprintf(stderr, "FAIL %s: %s\n", k_cases[i].name,
                WTERMSIG(status) == SIGALRM ? "no end within 15 s (a deadlock?)" : strsignal(WTERMSIG(status)));
        return 1;
    }
    return WEXITSTATUS(status) != 0;
}

int main(int argc, char **argv) {
    int failed = 0, ran = 0;

    for (size_t i = 0; i < sizeof(k_cases) / sizeof(k_cases[0]); i++) {
        int wanted = argc < 2;

        for (int a = 1; a < argc; a++) wanted |= !strcmp(argv[a], k_cases[i].name);
        if (!wanted) continue;
        ran++;
        if (run_case((int)i)) {
            failed++;
            printf("FAIL %s\n", k_cases[i].name);
        } else {
            printf("ok   %s\n", k_cases[i].name);
        }
    }
    printf("CAMERA-HOSTTEST pass=%d fail=%d\n", ran - failed, failed);
    return failed || !ran;
}
