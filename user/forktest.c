#include "u_common.h"

/* forktest.c - fork once, and have the parent and child say different things.
 *
 * fork() returns twice: in the child it returns 0, and in the parent it
 * returns the child's pid. Each side prints its own message (and a value
 * from a local variable it modifies, to show that the address spaces are
 * separate), then the parent waits for the child to exit.
 */

int main(void) {
    int x = 100;

    printf("forktest: pid %d about to fork\r\n", getpid());

    int pid = fork();
    if (pid < 0) {
        printf("forktest: fork failed\r\n");
        return 1;
    }

    if (pid == 0) {
        x += 1;
        printf("child:  pid %d, fork returned %d, x = %d\r\n", getpid(), pid,
               x);

        const char* args[] = {"argstest", "hello", "world", "hi", nullptr};
        execv("argstest", args);

        exit(-1);
    }

    x -= 1;
    printf("parent: pid %d, fork returned %d (child pid), x = %d\r\n", getpid(),
           pid, x);

    int status = wait(pid);
    printf("parent: child %d exited with status %d (expected 42)\r\n", pid,
           status);
    return 0;
}
