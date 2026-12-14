#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#ifdef __QNXNTO__
#include <sys/iomgr.h>
#endif

typedef ssize_t (*IocWriteFunction)(int, const void *, size_t);
static IocWriteFunction original_write;
static unsigned long transfer_calls;

static int ipc6_descriptor(int descriptor) {
#if defined(__QNXNTO__)
    char path[256] = {0};
    int length =
        iofdinfo(descriptor, _FDINFO_FLAG_LOCALPATH, NULL, path, sizeof(path));
    int valid =
        length > 0 && length < (int)sizeof(path) &&
        (strcmp(path, "/dev/ipc/ipc6") == 0 || strcmp(path, "dev/ipc/ipc6") == 0);

    fprintf(stderr, "IOC_TRANSPORT_DEVICE fd=%d path=%.255s length=%d ipc6=%d\n",
            descriptor, path, length, valid);

    return valid;

#else
    (void)descriptor;

    return 0;

#endif
}

static int monotonic_ns(uint64_t *value) {
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0 || now.tv_nsec < 0 ||
        now.tv_nsec >= 1000000000L) {
        return 0;
    }

    *value = (uint64_t)now.tv_sec * 1000000000ULL + (unsigned long)now.tv_nsec;

    return 1;
}

static int configure_output(void) {
    return setvbuf(stdout, NULL, _IOLBF, 0) == 0 &&
           setvbuf(stderr, NULL, _IONBF, 0) == 0;
}

__attribute__((constructor)) static void initialize(void) {
    original_write = (IocWriteFunction)dlsym(RTLD_NEXT, "write");

    if (original_write == NULL || !configure_output()) {
        static char message[] =
            "IOC_TRANSPORT_INITIALIZATION_FAILED no_updater_main=1\n";
        struct iovec vector = {message, sizeof(message) - 1};
        ssize_t logged = writev(STDERR_FILENO, &vector, 1);

        (void)logged;
        _exit(125);
    }

    static const char message[] = "IOC_TRANSPORT_READY stdout=line_buffered "
                                  "stderr=unbuffered ipc6_zero_retry_ms=2000\n";
    ssize_t logged = original_write(STDERR_FILENO, message, sizeof(message) - 1);

    (void)logged;
}

ssize_t write(int descriptor, const void *bytes, size_t count) {
    ssize_t result = original_write(descriptor, bytes, count);
    int observed_errno = errno;
    unsigned int zero_retries = 0;

    if (descriptor > 2 && result == 0 && count != 0 &&
        ipc6_descriptor(descriptor)) {
        uint64_t started;

        if (!monotonic_ns(&started)) {
            fputs("IOC_TRANSPORT_CLOCK_FAILED retry_refused=1\n", stderr);
        }
        else{
            for (unsigned int attempt = 0; attempt < 200; ++attempt) {
                const struct timespec delay = {0, 10000000};
                uint64_t now;

                if (nanosleep(&delay, NULL) != 0) {
                    perror("IOC_TRANSPORT_RETRY_PAUSE_FAILED");
                    break;
                }

                if (!monotonic_ns(&now) || now < started ||
                    now - started >= 2000000000ULL) {
                    break;
                }

                ++zero_retries;
                result = original_write(descriptor, bytes, count);
                observed_errno = errno;

                if (result != 0) {
                    break;
                }
            }
        }
    }

    if (descriptor > 2 &&
        (count == 228 || result != (ssize_t)count || zero_retries != 0)) {
        unsigned long call = __sync_add_and_fetch(&transfer_calls, 1);

        if (result != (ssize_t)count || zero_retries != 0 || call == 1 ||
            call % 1024 == 0) {
            struct timespec now = {0, 0};
            char record[256];
            int timed = clock_gettime(CLOCK_MONOTONIC, &now) == 0;
            int length = snprintf(
                record, sizeof(record),
                "IOC_WRITE_TRACE fd=%d requested=%lu returned=%ld errno_observed=%d "
                "call=%lu uptime=%ld.%09ld clock_valid=%d zero_retries=%u "
                "last_result_preserved=1\n",
                descriptor, (unsigned long)count, (long)result, observed_errno, call,
                (long)now.tv_sec, now.tv_nsec, timed, zero_retries);

            if (length > 0 && (size_t)length < sizeof(record)) {
                ssize_t logged = original_write(STDERR_FILENO, record, (size_t)length);

                (void)logged;
            }
        }
    }

    errno = observed_errno;

    return result;
}
