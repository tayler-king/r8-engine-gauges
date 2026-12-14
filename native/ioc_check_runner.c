#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int64_t milliseconds(void) {
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return -1;
    }

    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

int main(int count, char **arguments) {
    unsigned long limit;
    unsigned long seconds;
    unsigned long retained = 0;
    char *end;
    int descriptors[2];
    int outcome = 0;
    int stopped = 0;
    int exited = 0;
    int eof = 0;
    int timed_out = 0;
    int output_capped = 0;
    int64_t started;
    pid_t child;

    if (count < 4 || count > 20) {
        return 2;
    }

    seconds = strtoul(arguments[1], &end, 10);

    if (*arguments[1] == '\0' || *end != '\0' || seconds < 1 || seconds > 40) {
        return 2;
    }

    limit = strtoul(arguments[2], &end, 10);

    if (*arguments[2] == '\0' || *end != '\0' || limit < 256 || limit > 393216) {
        return 2;
    }

    for (int index = 3; index < count; ++index) {
        if (strstr(arguments[index], "mib2_ioc_flash") != NULL ||
            strstr(arguments[index], "--update-application") != NULL ||
            strstr(arguments[index], "--restore-application") != NULL ||
            strstr(arguments[index], "--install-startup") != NULL ||
            strstr(arguments[index], "--restore-startup") != NULL) {
            return 2;
        }
    }

    started = milliseconds();

    if (started < 0 || pipe(descriptors) != 0) {
        return 1;
    }

    child = fork();

    if (child == 0) {
        int null = open("/dev/null", O_RDONLY);

        if (setsid() < 0 || null < 0 || dup2(null, 0) < 0 ||
            dup2(descriptors[1], 1) < 0 || dup2(descriptors[1], 2) < 0) {
            _exit(126);
        }

        for (int descriptor = 3; descriptor < 1024; ++descriptor) {
            close(descriptor);
        }

        unsetenv("LD_PRELOAD");
        execv(arguments[3], arguments + 3);
        _exit(127);
    }

    close(descriptors[1]);

    if (child < 0) {
        close(descriptors[0]);

        return 1;
    }

    printf("IOC_DIAG_RUN_BEGIN child=%ld seconds=%lu byteLimit=%lu\n",
           (long)child, seconds, limit);
    fflush(stdout);

    while (!exited || !eof) {
        struct timeval interval = {0, 100000};
        fd_set readers;
        int64_t now = milliseconds();

        if (!stopped &&
            (now < started || now - started >= (int64_t)seconds * 1000 ||
             output_capped)) {
            timed_out = !output_capped;
            kill(-child, SIGKILL);
            kill(child, SIGKILL);
            stopped = 1;
        }

        FD_ZERO(&readers);
        FD_SET(descriptors[0], &readers);
        int selected = select(descriptors[0] + 1, &readers, NULL, NULL, &interval);

        if (selected > 0) {
            unsigned char bytes[4096];
            ssize_t received = read(descriptors[0], bytes, sizeof(bytes));

            if (received == 0) {
                eof = 1;
            }

            if (received > 0) {
                size_t keep = (size_t)received;

                if (keep > limit - retained) {
                    keep = (size_t)(limit - retained);
                    output_capped = 1;
                }

                if (keep != 0 && fwrite(bytes, 1, keep, stdout) != keep) {
                    output_capped = 1;
                }

                retained += keep;
                fflush(stdout);
            }

            if (received < 0 && errno != EINTR) {
                eof = 1;
            }
        }
        else if (selected < 0 && errno != EINTR) {
            output_capped = 1;
            eof = 1;
        }

        if (!exited) {
            pid_t result = waitpid(child, &outcome, WNOHANG);

            if (result == child) {
                exited = 1;
            }
            else if (result < 0 && errno != EINTR) {
                exited = 1;
                outcome = -1;
            }
        }

        if (stopped && now >= started + (int64_t)seconds * 1000 + 1000) {
            break;
        }
    }

    close(descriptors[0]);

    if (!exited) {
        waitpid(child, &outcome, 0);
    }

    int code = outcome >= 0 && WIFEXITED(outcome) ? WEXITSTATUS(outcome) : -1;

    printf("\nIOC_DIAG_RUN_END exit=%d timedOut=%d outputCapped=%d "
           "retainedBytes=%lu elapsedMilliseconds=%lld\n",
           code, timed_out, output_capped, retained,
           (long long)(milliseconds() - started));

    if (timed_out) {
        return 124;
    }

    if (output_capped) {
        return 125;
    }

    return code >= 0 ? code : 126;
}
