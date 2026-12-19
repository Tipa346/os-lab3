#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#define SHM_NAME "Local\\lab3"
#else
#include <csignal>
#include <pthread.h>
#define SHM_NAME "/lab3"
#endif

#include "platform.h"
#include "shared.h"

extern "C" {
#include "proclaunch.h"
}

static const int64_t TICK_MS  = 300;
static const int64_t LOG_MS   = 1000;
static const int64_t COPY_MS  = 3000;
static const char   *LOG_FILE = "lab3.log";

static std::atomic<bool> g_stop{false};
static std::atomic<bool> g_done{false};
static FILE *g_log = nullptr;
static char  g_self[4096];

static pl_process g_child[2];
static int        g_running[2];
static void log_line(const char *fmt, ...) {
    char t[40];
    format_time(t, sizeof t);
    fprintf(g_log, "%s [pid %lld] ", t, (long long)my_pid());
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

static int run_copy(int n) {
    SharedData *d = shared_data();
    if (n == 1) {
        shared_lock(); log_line("start (copy 1)"); d->counter += 10; shared_unlock();
        shared_lock(); log_line("exit (copy 1)"); shared_unlock();
    } else {
        shared_lock(); log_line("start (copy 2)"); d->counter *= 2; shared_unlock();
        sleep_ms(2000);                      
        shared_lock(); d->counter /= 2; log_line("exit (copy 2)"); shared_unlock();
    }
    shared_close();
    fclose(g_log);
    return 0;
}
static bool copy_alive(int i) {
    if (!g_running[i]) return false;
    int code;
    if (pl_poll(&g_child[i], &code) == 0) return true;
    g_running[i] = 0;
    return false;
}

static void start_copies() {
    for (int i = 0; i < 2; i++) {
        if (copy_alive(i)) {
            shared_lock();
            log_line("copy %d (pid %ld) is still running, not started",
                     i + 1, (long)g_child[i].pid);
            shared_unlock();
            continue;
        }
        const char *args[] = { g_self, i == 0 ? "--copy1" : "--copy2", NULL };
        g_running[i] = (pl_start(args, &g_child[i]) == 0);
        if (!g_running[i]) {
            shared_lock();
            log_line("failed to start copy %d", i + 1);
            shared_unlock();
        }
    }
}

static void timer_thread() {
    const int64_t me = my_pid();
    int64_t next_tick = mono_ms() + TICK_MS;
    int64_t next_log = 0, next_copies = 0;
    bool was_leader = false;

    while (!g_stop) {
        int64_t left = next_tick - mono_ms();
        if (left > 0) { sleep_ms(left > 50 ? 50 : left); continue; }
        next_tick += TICK_MS;                   

        for (int i = 0; i < 2; i++) copy_alive(i); 

        shared_lock();
        SharedData *d = shared_data();
        d->counter += 1;
        int64_t now = mono_ms();
        if (d->leader_pid == me) {
            d->leader_beat = now;
        } else if (d->leader_pid == 0 || now - d->leader_beat > 1000) {
            d->leader_pid = me;
            d->leader_beat = now;
            log_line("became the leader");
        }
        bool leader = (d->leader_pid == me);
        if (leader && !was_leader) { next_log = now; next_copies = now + COPY_MS; }
        was_leader = leader;

        if (leader && now >= next_log) {
            log_line("counter = %lld", (long long)d->counter);
            if (now - next_log > LOG_MS) next_log = now;  
            next_log += LOG_MS;
        }
        bool launch = leader && now >= next_copies;
        if (launch) {
            if (now - next_copies > COPY_MS) next_copies = now;
            next_copies += COPY_MS;
        }
        shared_unlock();

        if (launch) start_copies();                 
    }
}


#ifdef _WIN32
static BOOL WINAPI on_ctrl(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT) {
        g_stop = true;
        CloseHandle(GetStdHandle(STD_INPUT_HANDLE));
        for (int i = 0; i < 50 && !g_done; i++) Sleep(100);
        return TRUE;
    }
    return FALSE;
}
#else
static void on_sigint(int) { g_stop = true; }
#endif
static void handle_input() {
    char line[128];
    while (!g_stop && fgets(line, sizeof line, stdin)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n-1] == '\n' || line[n-1] == '\r' || line[n-1] == ' '))
            line[--n] = '\0';
        if (n == 0) continue;
        if (strcmp(line, "q") == 0) break;

        char *end;
        long long v = strtoll(line, &end, 10);
        if (*end == '\0') {
            shared_lock();
            shared_data()->counter = v;
            log_line("counter set to %lld by user", v);
            shared_unlock();
        } else {
            printf("Введите целое число или q для выхода\n");
        }
    }
}

/* ---------- main ---------- */

int main(int argc, char **argv) {
    int copy = 0;
    if (argc > 1 && strcmp(argv[1], "--copy1") == 0) copy = 1;
    if (argc > 1 && strcmp(argv[1], "--copy2") == 0) copy = 2;

    if (!self_path(g_self, sizeof g_self)) {
        fprintf(stderr, "cannot get own path\n");
        return 1;
    }
    if (copy) ignore_ctrl_c();
    g_log = fopen(LOG_FILE, "a");
    if (!g_log) { perror("fopen lab3.log"); return 1; }
    if (!shared_open(SHM_NAME)) {
        fprintf(stderr, "cannot open shared memory\n");
        return 1;
    }
    if (copy) return run_copy(copy);

    shared_lock();
    log_line("start");
    shared_unlock();

    std::thread timer;
#ifdef _WIN32
    SetConsoleCtrlHandler(on_ctrl, TRUE);
    timer = std::thread(timer_thread);
#else
    sigset_t set, old;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    pthread_sigmask(SIG_BLOCK, &set, &old);
    timer = std::thread(timer_thread);
    pthread_sigmask(SIG_SETMASK, &old, NULL);

    struct sigaction sa = {};
    sa.sa_handler = on_sigint;
    sigaction(SIGINT, &sa, NULL);
#endif

    printf("PID %lld. Введите число - задать счётчик, q - выход. Лог: %s\n",
           (long long)my_pid(), LOG_FILE);
    handle_input();
    g_stop = true;
    timer.join();

    shared_lock();
    if (shared_data()->leader_pid == my_pid()) shared_data()->leader_pid = 0;
    shared_unlock();

    for (int i = 0; i < 2; i++)
        if (g_running[i]) { int code; pl_wait(&g_child[i], &code); }

    shared_lock();
    log_line("exit");
    shared_unlock();

    shared_close();
    fclose(g_log);
    g_done = true;
    return 0;
}