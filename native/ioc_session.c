#include "firmware.h"
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static const char identity[] = "IOC_SESSION 1 " R8_IOC_TARGET_SHA256 "\n";
static const char *phases[] = {
    "armed\n", "mode-requested\n",
    "program-claimed\n", "accepted\n", "held\n"
};
static const char *session_root;

static int owned(const char *path, int directory) {
    struct stat details;

    return lstat(path, &details) == 0 && details.st_uid == geteuid() &&
           (details.st_mode & 0022) == 0 &&
           (directory ? S_ISDIR(details.st_mode) : S_ISREG(details.st_mode));
}

static void export_reports(void) {
    const char *target = R8_IOC_REPORTS_ROOT;
    static const char *names[] = {"journal", "actions.log", "ioc-result.txt"};
    char source_path[512];
    char target_path[512];
    char staging_path[512];
    struct stat target_details;

    if (mkdir(target, 0700) != 0 && errno != EEXIST) {
        return;
    }

    if (lstat(target, &target_details) != 0 || !S_ISDIR(target_details.st_mode) ||
        target_details.st_uid != geteuid()) {
        return;
    }

    for (unsigned int index = 0; index < 3; ++index) {
        struct stat details;
        unsigned char bytes[4096];
        off_t copied = 0;
        int input;
        int output;

        if (snprintf(source_path, sizeof(source_path), "%s/%s", session_root,
                     names[index]) >= (int)sizeof(source_path) ||
            snprintf(target_path, sizeof(target_path), "%s/%s", target,
                     names[index]) >= (int)sizeof(target_path) ||
            snprintf(staging_path, sizeof(staging_path), "%s/%s.new", target,
                     names[index]) >= (int)sizeof(staging_path) ||
            !owned(source_path, 0)) {
            continue;
        }

        input = open(source_path, O_RDONLY);

        if (input < 0) {
            continue;
        }

        if (fstat(input, &details) != 0 || details.st_size < 0 ||
            details.st_size > (index == 1 ? 1048576 : 512)) {
            close(input);
            continue;
        }

        if (access(staging_path, F_OK) == 0 && owned(staging_path, 0)) {
            unlink(staging_path);
        }

        output = open(staging_path, O_WRONLY | O_CREAT | O_EXCL, 0600);

        if (output < 0) {
            close(input);
            continue;
        }

        while (copied < details.st_size) {
            size_t count = details.st_size - copied < (off_t)sizeof(bytes)
                         ? (size_t)(details.st_size - copied)
                         : sizeof(bytes);
            ssize_t received = read(input, bytes, count);

            if (received < 0 && errno == EINTR) {
                continue;
            }

            if (received < 1 || write(output, bytes, (size_t)received) != received) {
                break;
            }

            copied += received;
        }

        close(input);
        int valid = copied == details.st_size && fsync(output) == 0;

        close(output);

        if (valid) {
            rename(staging_path, target_path);
        }
    }
}

static int checkpoint(int journal, int phase) {
    size_t length = strlen(phases[phase]);

    if (lseek(journal, 0, SEEK_END) < 0 ||
        write(journal, phases[phase], length) != (ssize_t)length ||
        fsync(journal) != 0) {
        return 0;
    }

    printf("IOC_SESSION_PHASE %.*s", (int)length, phases[phase]);
    fflush(stdout);
    export_reports();

    return 1;
}

static int load_phase(int journal) {
    struct stat details;
    char bytes[512];
    ssize_t length;
    char *cursor;
    int phase = -1;

    if (fstat(journal, &details) != 0 || !S_ISREG(details.st_mode) ||
        details.st_uid != geteuid() ||
        details.st_size < (off_t)sizeof(identity) ||
        details.st_size >= (off_t)sizeof(bytes)) {
        return -1;
    }

    length = read(journal, bytes, sizeof(bytes) - 1);

    if (length != details.st_size || memchr(bytes, '\0', (size_t)length) != NULL) {
        return -1;
    }

    bytes[length] = '\0';

    if (strncmp(bytes, identity, sizeof(identity) - 1) != 0) {
        return -1;
    }

    cursor = bytes + sizeof(identity) - 1;

    while (*cursor != '\0') {
        int next;

        for (next = 0; next < 5; ++next) {
            if (strncmp(cursor, phases[next], strlen(phases[next])) == 0) {
                break;
            }
        }

        if (next == 5 || (phase == -1  ? next != 0
                      : phase == 0 ? next != 1 && next != 2 && next != 4
                      : phase == 1 ? next != 2 && next != 4
                      : phase == 2 ? next != 3 && next != 4
                                   : 1)) {
            return -1;
        }

        cursor += strlen(phases[next]);
        phase = next;
    }

    return phase;
}

static int invoke(const char *adapter, const char *operation, int log) {
    int descriptors[2];
    unsigned int retained = 0;
    unsigned int remaining = 0;
    struct stat details;
    int outcome;
    pid_t child;

    if (fstat(log, &details) == 0 && details.st_size >= 0 &&
        details.st_size < 1048576) {
        remaining = 1048576U - (unsigned int)details.st_size;
    }

    if (pipe(descriptors) != 0) {
        return 126;
    }

    child = fork();

    if (child == 0) {
        int null = open("/dev/null", O_RDONLY);

        if (null < 0 || dup2(null, 0) < 0 || dup2(descriptors[1], 1) < 0 ||
            dup2(descriptors[1], 2) < 0) {
            _exit(126);
        }

        for (int descriptor = 3; descriptor < 1024; ++descriptor) {
            close(descriptor);
        }

        unsetenv("LD_PRELOAD");
        execl("/bin/sh", "sh", adapter, operation, (char *)NULL);
        _exit(127);
    }

    close(descriptors[1]);

    if (child < 0) {
        close(descriptors[0]);

        return 126;
    }

    for (;;) {
        unsigned char bytes[4096];
        ssize_t count = read(descriptors[0], bytes, sizeof(bytes));

        if (count < 0 && errno == EINTR) {
            continue;
        }

        if (count < 1) {
            break;
        }

        size_t keep = (size_t)count;

        if (keep > 16384U - retained) {
            keep = 16384U - retained;
        }

        if (keep > remaining) {
            keep = remaining;
        }

        if (keep != 0) {
            ssize_t written = write(log, bytes, keep);

            if (written != (ssize_t)keep) {
                retained = 16384;
            }
            else {
                retained += (unsigned int)keep;
                remaining -= (unsigned int)keep;
            }
        }
    }

    close(descriptors[0]);

    while (waitpid(child, &outcome, 0) < 0) {
        if (errno != EINTR) {
            return 126;
        }
    }

    int code = WIFEXITED(outcome) ? WEXITSTATUS(outcome) : 126;

    printf("IOC_SESSION_ACTION operation=%s exit=%d retainedBytes=%u\n",
           operation, code, retained);
    fflush(stdout);

    return code;
}

static int wait_step(unsigned int attempt) {
    struct timespec interval = {1, 0};

    if (attempt >= 119) {
        return 0;
    }

    while (nanosleep(&interval, &interval) != 0) {
        if (errno != EINTR) {
            return 0;
        }
    }

    return 1;
}

static int resume(int journal, int phase, const char *adapter, int log) {
    if (phase == 3) {
        puts("IOC_SESSION_ALREADY_ACCEPTED no_update=1");

        return 0;
    }

    if (phase == 4) {
        puts("IOC_SESSION_HELD no_update=1");

        return 1;
    }

    if (phase == 0 && !R8_IOC_RECOVERY && getenv("RUN_MODE") != NULL &&
        strcmp(getenv("RUN_MODE"), "swdl") == 0) {
        puts("IOC_SESSION_WAIT_INSTALLER_FINISH no_update=1");

        return 0;
    }

    for (unsigned int attempt = 0;; ++attempt) {
        int checked = invoke(adapter, "preflight", log);

        if (checked == 0) {
            break;
        }

        if (checked != 11 || !wait_step(attempt)) {
            return checkpoint(journal, 4) ? 1 : 2;
        }
    }

    if (phase < 2) {
        for (unsigned int attempt = 0;; ++attempt) {
            int mode = invoke(adapter, "probe", log);

            if (mode == 0) {
                if (!checkpoint(journal, 2)) {
                    return 2;
                }

                phase = 2;

                if (invoke(adapter, "program", log) != 0) {
                    break;
                }

                break;
            }

            if (mode == 10 && phase == 0) {
                if (!checkpoint(journal, 1)) {
                    return 2;
                }

                phase = 1;
                int requested = invoke(adapter, "request-mode", log);

                if (requested != 0 && requested != 11) {
                    return checkpoint(journal, 4) ? 1 : 2;
                }

                puts("IOC_SESSION_MODE_REQUESTED_WAIT_NEXT_BOOT no_programming=1");

                return 0;
            }
            else if (mode != 10 && mode != 11) {
                return checkpoint(journal, 4) ? 1 : 2;
            }

            if (!wait_step(attempt)) {
                return checkpoint(journal, 4) ? 1 : 2;
            }
        }
    }

    for (unsigned int attempt = 0;; ++attempt) {
        int verified = invoke(adapter, "verify", log);

        if (verified == 0) {
            return checkpoint(journal, 3) ? 0 : 2;
        }

        if ((verified != 20 && verified != 11) || attempt >= 1799 || !wait_step(0)) {
            return checkpoint(journal, 4) ? 1 : 2;
        }
    }
}

int main(int count, char **arguments) {
    const char *root = R8_IOC_SESSION_ROOT;
    char adapter[512];
    char journal_path[512];
    char log_path[512];
    char armed_path[512];
    char armed_stage[512];
    struct flock lock;
    int journal;
    int log;
    int code = 2;
    int arming;

    if (count != 2) {
        return 2;
    }

    arming = strcmp(arguments[1], "--arm") == 0;

    if (!arming && strcmp(arguments[1], "--resume") != 0) {
        return 2;
    }

    if (!arming) {
        if (setsid() < 0 && errno != EPERM) {
            return 2;
        }

        if (signal(SIGHUP, SIG_IGN) == SIG_ERR ||
            signal(SIGPIPE, SIG_IGN) == SIG_ERR ||
            signal(SIGCHLD, SIG_DFL) == SIG_ERR) {
            return 2;
        }
    }

    session_root = root;

    if (!owned(root, 1) ||
        snprintf(adapter, sizeof(adapter), "%s/adapter.sh", root) >=
        (int)sizeof(adapter) ||
        snprintf(journal_path, sizeof(journal_path), "%s/journal", root) >=
        (int)sizeof(journal_path) ||
        snprintf(log_path, sizeof(log_path), "%s/actions.log", root) >=
        (int)sizeof(log_path) ||
        snprintf(armed_path, sizeof(armed_path), "%s/armed", root) >=
        (int)sizeof(armed_path) ||
        snprintf(armed_stage, sizeof(armed_stage), "%s/armed.new", root) >=
        (int)sizeof(armed_stage) ||
        !owned(adapter, 0)) {
        return 2;
    }

    if (!arming &&
        (!owned(journal_path, 0) || !owned(armed_path, 0) || !owned(log_path, 0))) {
        return 2;
    }

    journal = open(journal_path, O_RDWR | (arming ? O_CREAT | O_EXCL : 0), 0600);

    if (journal < 0 || fcntl(journal, F_SETFD, FD_CLOEXEC) != 0) {
        return 2;
    }

    memset(&lock, 0, sizeof(lock));
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;

    if (fcntl(journal, F_SETLK, &lock) != 0) {
        close(journal);
        puts("IOC_SESSION_BUSY no_update=1");

        return 1;
    }

    log = open(log_path, O_WRONLY | O_APPEND | (arming ? O_CREAT | O_EXCL : 0),
               0600);

    if (log >= 0) {
        struct stat details;

        if (fstat(log, &details) != 0 || !S_ISREG(details.st_mode) ||
            details.st_uid != geteuid() || details.st_size > 1048576) {
            close(log);
            log = -1;
        }
    }

    if (log >= 0) {
        if (arming) {
            if (invoke(adapter, "preflight", log) == 0 &&
                write(journal, identity, sizeof(identity) - 1) ==
                sizeof(identity) - 1 &&
                checkpoint(journal, 0)) {
                int armed = open(armed_stage, O_WRONLY | O_CREAT | O_EXCL, 0600);

                if (armed >= 0) {
                    int valid = write(armed, identity, sizeof(identity) - 1) ==
                                sizeof(identity) - 1 &&
                                fsync(armed) == 0;

                    close(armed);

                    if (valid && access(armed_path, F_OK) != 0 &&
                        rename(armed_stage, armed_path) == 0) {
                        code = 0;
                    }
                }
            }
        }
        else {
            int phase = load_phase(journal);

            if (phase >= 0) {
                code = resume(journal, phase, adapter, log);
            }
        }

        close(log);
    }

    close(journal);
    export_reports();
    printf("IOC_SESSION_END exit=%d physicalBootVerified=0\n", code);

    return code;
}
