#include "firmware.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/pathmgr.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int same_file(const char *left, const char *right, off_t expected) {
    unsigned char first[4096];
    unsigned char second[4096];
    struct stat details;
    int source = open(left, O_RDONLY);
    int reference = open(right, O_RDONLY);
    off_t compared = 0;
    int same = source >= 0 && reference >= 0;

    if (same) {
        same = fstat(source, &details) == 0 && S_ISREG(details.st_mode) &&
               details.st_size == expected;
    }

    if (same) {
        same = fstat(reference, &details) == 0 && S_ISREG(details.st_mode) &&
               details.st_size == expected;
    }

    while (same && compared < expected) {
        size_t count = expected - compared < (off_t)sizeof(first)
                       ? (size_t)(expected - compared)
                       : sizeof(first);
        ssize_t received = read(source, first, count);

        same = received == (ssize_t)count &&
               read(reference, second, count) == received &&
               memcmp(first, second, count) == 0;
        compared += same ? received : 0;
    }

    if (source >= 0) {
        close(source);
    }

    if (reference >= 0) {
        close(reference);
    }

    return same;
}

static int regular_owned(const char *path, off_t minimum, off_t maximum) {
    struct stat details;

    return lstat(path, &details) == 0 && S_ISREG(details.st_mode) &&
           details.st_uid == geteuid() && details.st_size >= minimum &&
           details.st_size <= maximum;
}

static int load_timeout(const char *path, char *timeout, size_t capacity) {
    char *end;
    int file;
    ssize_t bytes;
    unsigned long milliseconds;

    if (!regular_owned(path, 1, 6)) {
        return 0;
    }

    file = open(path, O_RDONLY);

    if (file < 0) {
        return 0;
    }

    bytes = read(file, timeout, capacity - 1);
    close(file);

    if (bytes < 1 || bytes >= (ssize_t)capacity - 1) {
        return 0;
    }

    timeout[bytes] = '\0';
    milliseconds = strtoul(timeout, &end, 10);

    if (*timeout < '0' || *timeout > '9' || milliseconds < 1 ||
        milliseconds > 10000 ||
        (*end != '\0' && (*end != '\n' || end[1] != '\0'))) {
        return 0;
    }

    snprintf(timeout, capacity, "%lu", milliseconds);

    return 1;
}

static int copy_boot_file(const char *source, const char *target, off_t minimum,
                          off_t maximum) {
    unsigned char buffer[4096];
    struct stat details;
    off_t copied = 0;
    int input;
    int output;
    int valid = 1;

    if (!regular_owned(source, minimum, maximum) || stat(source, &details) != 0) {
        return 0;
    }

    input = open(source, O_RDONLY);

    if (input < 0) {
        return 0;
    }

    output = open(target, O_WRONLY | O_CREAT | O_EXCL, 0500);

    if (output < 0) {
        close(input);

        return 0;
    }

    while (copied < details.st_size) {
        size_t count = details.st_size - copied < (off_t)sizeof(buffer)
                       ? (size_t)(details.st_size - copied)
                       : sizeof(buffer);
        ssize_t received = read(input, buffer, count);

        if (received != (ssize_t)count ||
            write(output, buffer, count) != (ssize_t)count) {
            valid = 0;
            break;
        }

        copied += received;
    }

    close(input);

    if (close(output) != 0) {
        valid = 0;
    }

    if (valid) {
        valid = same_file(source, target, details.st_size);
    }

    if (!valid) {
        unlink(target);
    }

    return valid;
}

static int hook_matches(void) {
    struct stat launcher;

    return regular_owned("/dev/shmem/vc-can441-launch", 1024, 131072) &&
           lstat("/dev/shmem/vc-can441-launch", &launcher) == 0 &&
           same_file(R8_CAR_PATH, "/dev/shmem/vc-can441-launch",
                     launcher.st_size);
}

/* On U9050, exec from a libmc process with /dev/null on fd 0 breaks
 * stat/access in the next image (EINVAL). Keep EOF without that connection. */
static int preserve_supervised_stdin(void) {
    struct stat input;
    struct stat null;
    int ends[2];

    if (fstat(STDIN_FILENO, &input) != 0 || stat("/dev/null", &null) != 0) {
        return -1;
    }

    if (input.st_dev != null.st_dev || input.st_ino != null.st_ino) {
        return 0;
    }

    if (pipe(ends) != 0 || close(ends[1]) != 0 || dup2(ends[0], STDIN_FILENO) < 0) {
        return -1;
    }

    return close(ends[0]);
}

int main(int count, char **arguments) {
    if (count == 5 && strcmp(arguments[1], "--prepare-boot") == 0) {
        char timeout[32];
        const char *preload = getenv("LD_PRELOAD");
        char *enable_arguments[] = {
            "/dev/shmem/vc-can441-launch", "--enable",
            arguments[2], timeout, NULL
        };

        alarm(10);

        if (access("/tmp/swdl_start", F_OK) == 0 ||
            access("/dev/shmem/vc-can441.timeout", F_OK) == 0 ||
            (preload != NULL && *preload != '\0' &&
             strcmp(preload, "/opt/sys/lib/libmc.so") != 0) ||
            !load_timeout(arguments[4], timeout, sizeof(timeout)) ||
            !same_file(R8_CAR_PATH, arguments[2], R8_CAR_BYTES) ||
            !copy_boot_file(arguments[2], "/dev/shmem/car", R8_CAR_BYTES,
                            R8_CAR_BYTES) ||
            !copy_boot_file(arguments[0], "/dev/shmem/vc-can441-launch", 1024,
                            131072) ||
            !copy_boot_file(arguments[3], "/dev/shmem/libvc_can441_tap.so", 1024,
                            131072)) {
            fputs("CAN441_BOOT_PREPARATION_REFUSED: stock identity, explicit policy "
                  "or exclusive RAM preparation failed\n",
                  stderr);

            return 1;
        }

        execv(enable_arguments[0], enable_arguments);
        perror("CAN441 boot preparation exec failed");

        return 1;
    }

    if (count == 5 && strcmp(arguments[1], "--same-file") == 0) {
        char *end;
        unsigned long bytes = strtoul(arguments[4], &end, 10);

        if (*arguments[4] == '\0' || *end != '\0' || bytes < 1 || bytes > 2097152) {
            return 1;
        }

        return same_file(arguments[2], arguments[3], (off_t)bytes) ? 0 : 1;
    }

    if (count == 4 && strcmp(arguments[1], "--enable") == 0) {
        char timeout[32];
        char *end;
        unsigned long milliseconds = strtoul(arguments[3], &end, 10);
        int file;
        int bytes;

        if (*arguments[3] == '\0' || *end != '\0' || milliseconds < 1 ||
            milliseconds > 10000 ||
            !same_file(R8_CAR_PATH, arguments[2], R8_CAR_BYTES) ||
            !same_file("/dev/shmem/car", arguments[2], R8_CAR_BYTES) ||
            !regular_owned("/dev/shmem/vc-can441-launch", 1024, 131072) ||
            !regular_owned("/dev/shmem/libvc_can441_tap.so", 1024, 131072)) {
            fputs("CAN441 launch refused: stock bytes, RAM files or explicit timeout "
                  "failed verification\n",
                  stderr);

            return 1;
        }

        file =
            open("/dev/shmem/vc-can441.timeout", O_WRONLY | O_CREAT | O_EXCL, 0600);

        if (file < 0) {
            perror("CAN441 launch refused: timeout record creation");

            return 1;
        }

        bytes = snprintf(timeout, sizeof(timeout), "%lu\n", milliseconds);

        if (bytes < 1 || write(file, timeout, (size_t)bytes) != bytes ||
            close(file) != 0) {
            perror("CAN441 launch refused: timeout record write");

            return 1;
        }

        if (pathmgr_symlink("/dev/shmem/vc-can441-launch", R8_CAR_PATH) != 0) {
            perror("CAN441 launch refused: car namespace alias");
            unlink("/dev/shmem/vc-can441.timeout");

            return 1;
        }

        puts("CAN441_RAM_LAUNCH_ENABLED: no process stopped or started; no "
             "internal filesystem changed");

        return 0;
    }

    if (count == 2 && strcmp(arguments[1], "--disable") == 0) {
        if (!hook_matches()) {
            fputs("CAN441 rollback refused: namespace does not match this staged "
                  "launcher\n",
                  stderr);

            return 1;
        }

        if (pathmgr_unlink(R8_CAR_PATH) != 0) {
            return 1;
        }

        unlink("/dev/shmem/vc-can441.timeout");
        puts("CAN441_RAM_LAUNCH_DISABLED: original namespace restored; reboot also "
             "removes RAM aliases");

        return 0;
    }

    if (arguments[0] == NULL || strcmp(arguments[0], R8_CAR_PATH) != 0 ||
        !regular_owned("/dev/shmem/car", R8_CAR_BYTES, R8_CAR_BYTES)) {
        fputs("Usage: vc-can441-launch --enable STOCK_CAR EXPLICIT_TIMEOUT_MS | "
              "--disable\n",
              stderr);

        return 1;
    }

    {
        char timeout[32];
        const char *preload = getenv("LD_PRELOAD");
        const char *observer = "/dev/shmem/libvc_can441_tap.so";

        if (preload != NULL && *preload != '\0') {
            if (strcmp(preload, "/opt/sys/lib/libmc.so") != 0) {
                fputs("CAN441 launch refused: unexpected inherited LD_PRELOAD\n",
                      stderr);

                return 1;
            }

            observer = "/dev/shmem/libvc_can441_tap.so:/opt/sys/lib/libmc.so";
        }

        if (!load_timeout("/dev/shmem/vc-can441.timeout", timeout, sizeof(timeout))) {
            return 1;
        }

        if (preload != NULL && *preload != '\0' &&
            preserve_supervised_stdin() != 0) {
            perror("CAN441: cannot preserve supervised reader input");

            return 1;
        }

        if (setenv("COCKPIT_TEMPERATURE_RAW_TAP", "1", 1) != 0) {
            return 1;
        }

        if (setenv("COCKPIT_CAN441_TAP", "1", 1) != 0 ||
            setenv("COCKPIT_CAN441_TIMEOUT_MS", timeout, 1) != 0 ||
            setenv("LD_PRELOAD", observer, 1) != 0) {
            return 1;
        }

        execv("/dev/shmem/car", arguments);
        perror("CAN441 stock car exec failed");

        return 1;
    }
}
