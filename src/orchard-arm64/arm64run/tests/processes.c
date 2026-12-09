// Processes and threads the program starts: fork with threads in the child, vfork, system(),
// posix_spawn and execve of an arm64-only program (this one), and a thread started suspended.
// Also, with an argument "null" (or "null-thread"), a call through a null function pointer, which
// has to end the program as a crash (exit 134), not as a success.
#include <mach/mach.h>
#include <pthread.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
static volatile int ran;
static void *set_ran(void *p) { (void)p; ran = 1; return NULL; }
static void (*volatile null_function)(void);   // volatile: a literal null call is "unreachable" to the compiler
static void *call_null(void *p) { (void)p; null_function(); return NULL; }

static int check(const char *what, int ok) {
    printf("%-34s %s\n", what, ok ? "ok" : "WRONG");
    return ok;
}

static int status_of(pid_t pid) {
    int st = -1;
    if (pid < 0 || waitpid(pid, &st, 0) != pid) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "null")) { call_null(NULL); return 0; }
    if (argc > 1 && !strcmp(argv[1], "null-thread")) {
        pthread_t t;
        pthread_create(&t, NULL, call_null, NULL);
        pthread_join(t, NULL);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "child"))   // started by posix_spawn or execve below
        return !strcmp(argv[0], "renamed") ? 5 : 1;

    int ok = 1;
    pthread_t t;
    pthread_create(&t, NULL, set_ran, NULL);   // threads before the fork
    pthread_join(t, NULL);

    pid_t pid = fork();
    if (pid == 0) {
        ran = 0;
        pthread_create(&t, NULL, set_ran, NULL);
        pthread_join(t, NULL);
        _exit(ran ? 7 : 1);
    }
    ok &= check("fork, a thread in the child", status_of(pid) == 7);

    pid = vfork();
    if (pid == 0) _exit(3);
    ok &= check("vfork", status_of(pid) == 3);

    int st = system("test -z \"$DYLD_SHARED_REGION\" && test -z \"$DYLD_SHARED_CACHE_DIR\"");
    ok &= check("system(), clean environment", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    char *args[] = {"renamed", "child", NULL};
    int e = posix_spawn(&pid, argv[0], NULL, NULL, args, environ);
    int got = e ? -e : status_of(pid);
    if (got != 5) printf("  posix_spawn: %d\n", got);
    ok &= check("posix_spawn of an arm64 program", got == 5);

    pid = fork();
    if (pid == 0) { execve(argv[0], args, environ); _exit(1); }
    got = status_of(pid);
    if (got != 5) printf("  execve: %d\n", got);
    ok &= check("execve of an arm64 program", got == 5);

    ran = 0;
    pthread_create_suspended_np(&t, NULL, set_ran, NULL);
    usleep(200000);
    int waited = ran == 0;
    thread_resume(pthread_mach_thread_np(t));
    pthread_join(t, NULL);
    ok &= check("thread started suspended", waited && ran);
    return ok ? 0 : 1;
}
