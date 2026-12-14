#include "ioc_boot_status.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "firmware.h"

typedef struct {
    uint32_t words[8];
    uint64_t bytes;
    unsigned char pending[64];
    size_t used;
} Sha256;

static uint32_t rotate(uint32_t value, unsigned int bits) {
    return (value >> bits) | (value << (32 - bits));
}

static void hash_block(Sha256 *state, const unsigned char *block) {
    static const uint32_t constants[] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu,
        0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
        0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u,
        0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u,
        0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
        0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
        0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u,
        0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u,
        0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu,
        0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t schedule[64];
    uint32_t working[8];

    for (unsigned int word = 0; word < 16; word++) {
        schedule[word] = 0;

        for (unsigned int byte = 0; byte < 4; byte++) {
            schedule[word] = (schedule[word] << 8) | block[word * 4 + byte];
        }
    }

    for (unsigned int word = 16; word < 64; word++) {
        uint32_t first = rotate(schedule[word - 15], 7) ^
                         rotate(schedule[word - 15], 18) ^
                         (schedule[word - 15] >> 3);
        uint32_t second = rotate(schedule[word - 2], 17) ^
                          rotate(schedule[word - 2], 19) ^
                          (schedule[word - 2] >> 10);

        schedule[word] = schedule[word - 16] + first + schedule[word - 7] + second;
    }

    memcpy(working, state->words, sizeof(working));

    for (unsigned int round = 0; round < 64; round++) {
        uint32_t first = working[7] +
                         (rotate(working[4], 6) ^ rotate(working[4], 11) ^
                          rotate(working[4], 25)) +
                         ((working[4] & working[5]) ^ (~working[4] & working[6])) +
                         constants[round] + schedule[round];
        uint32_t second = (rotate(working[0], 2) ^ rotate(working[0], 13) ^
                           rotate(working[0], 22)) +
                          ((working[0] & working[1]) ^ (working[0] & working[2]) ^
                           (working[1] & working[2]));

        for (unsigned int index = 7; index > 0; index--) {
            working[index] = working[index - 1];
        }

        working[4] += first;
        working[0] = first + second;
    }

    for (unsigned int index = 0; index < 8; index++) {
        state->words[index] += working[index];
    }
}

static void hash_start(Sha256 *state) {
    static const uint32_t initial[] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u,
        0xa54ff53au, 0x510e527fu, 0x9b05688cu,
        0x1f83d9abu, 0x5be0cd19u
    };

    memcpy(state->words, initial, sizeof(initial));
    state->bytes = 0;
    state->used = 0;
}

static void hash_update(Sha256 *state, const unsigned char *bytes,
                        size_t length) {
    state->bytes += length;

    while (length != 0) {
        size_t count = length < 64 - state->used ? length : 64 - state->used;

        memcpy(state->pending + state->used, bytes, count);
        state->used += count;
        bytes += count;
        length -= count;

        if (state->used == 64) {
            hash_block(state, state->pending);
            state->used = 0;
        }
    }
}

static void hash_finish(Sha256 *state, char result[65]) {
    static const char hexadecimal[] = "0123456789abcdef";
    uint64_t bits = state->bytes * 8;

    state->pending[state->used++] = 128;

    if (state->used > 56) {
        memset(state->pending + state->used, 0, 64 - state->used);
        hash_block(state, state->pending);
        state->used = 0;
    }

    memset(state->pending + state->used, 0, 56 - state->used);

    for (unsigned int index = 0; index < 8; index++) {
        state->pending[63 - index] = (unsigned char)(bits >> (index * 8));
    }

    hash_block(state, state->pending);

    for (unsigned int index = 0; index < 32; index++) {
        unsigned int byte =
            (state->words[index / 4] >> ((3 - index % 4) * 8)) & 255;

        result[index * 2] = hexadecimal[byte >> 4];
        result[index * 2 + 1] = hexadecimal[byte & 15];
    }

    result[64] = '\0';
}

static uint32_t little_word(const unsigned char *bytes) {
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static int verification_refused(const char *path, const char *phase, int error,
                                unsigned long expected,
                                unsigned long observed) {
    fprintf(stderr,
            "CAN441_FILE_REFUSED: path=%s phase=%s errno=%d expectedBytes=%lu "
            "observedBytes=%lu\n",
            path, phase, error, expected, observed);

    return 0;
}

static int verify_file(const char *path, unsigned long expected,
                       const char *digest, int ioc) {
    unsigned char buffer[4096];
    unsigned char header[R8_IOC_HEADER_BYTES];
    struct stat original;
    struct stat current;
    Sha256 state;
    char actual[65];
    uint32_t checksum = R8_IOC_CRC_INITIAL;
    unsigned long total = 0;
    int input;
    int valid = 1;
    int read_error = 0;

    if (expected > 67108864 || strlen(digest) != 64) {
        return verification_refused(path, "arguments", 0, expected, 0);
    }

    if (stat(path, &original) != 0) {
        return verification_refused(path, "stat", errno, expected, 0);
    }

    if (!S_ISREG(original.st_mode) || original.st_size != (off_t)expected) {
        return verification_refused(
            path, "file-type-or-size", 0, expected,
            original.st_size >= 0 ? (unsigned long)original.st_size : 0);
    }

    input = open(path, O_RDONLY);

    if (input < 0) {
        return verification_refused(path, "open", errno, expected, 0);
    }

    if (fstat(input, &current) != 0) {
        int error = errno;

        close(input);

        return verification_refused(path, "fstat-open", error, expected, 0);
    }

    if (!S_ISREG(current.st_mode) || current.st_size != original.st_size ||
        current.st_dev != original.st_dev || current.st_ino != original.st_ino) {
        fprintf(stderr,
                "CAN441_FILE_IDENTITY: path=%s pathDevice=%lu openDevice=%lu "
                "pathInode=%lu openInode=%lu\n",
                path, (unsigned long)original.st_dev, (unsigned long)current.st_dev,
                (unsigned long)original.st_ino, (unsigned long)current.st_ino);
        close(input);

        return verification_refused(path, "opened-identity", 0, expected, 0);
    }

    hash_start(&state);

    while (total < expected) {
        size_t count =
            expected - total < sizeof(buffer) ? expected - total : sizeof(buffer);
        size_t request = count;
        ssize_t received = read(input, buffer, request);

        if (received < 0 && errno == EINTR) {
            continue;
        }

        if (received < 1) {
            read_error = received < 0 ? errno : 0;
            valid = 0;
            break;
        }

        if (ioc && total < sizeof(header)) {
            size_t header_bytes = sizeof(header) - total < (size_t)received
                                ? sizeof(header) - total
                                : (size_t)received;

            memcpy(header + total, buffer, header_bytes);
        }

        hash_update(&state, buffer, (size_t)received);

        if (ioc) {
            for (size_t index = 0; index < (size_t)received; index++) {
                if (total + index < sizeof(header)) {
                    continue;
                }

                checksum ^= (uint32_t)buffer[index] << 24;

                for (unsigned int bit = 0; bit < 8; bit++) {
                    checksum =
                        (checksum << 1) ^ ((checksum & 0x80000000u) ? 0x04c11db7u : 0);
                }
            }
        }

        total += (unsigned long)received;
    }

    if (!valid) {
        close(input);

        return verification_refused(path, "read", read_error, expected, total);
    }

    if (fstat(input, &current) != 0) {
        int error = errno;

        close(input);

        return verification_refused(path, "fstat-finish", error, expected, total);
    }

    if (current.st_size != original.st_size ||
        current.st_dev != original.st_dev || current.st_ino != original.st_ino ||
        read(input, buffer, 1) != 0) {
        valid = 0;
    }

    close(input);
    hash_finish(&state, actual);

    if (!valid) {
        return verification_refused(path, "changed-or-trailing-data", 0, expected,
                                    total);
    }

    if (ioc && (expected != R8_IOC_IMAGE_BYTES ||
                little_word(header + 0x80) != R8_IOC_PAYLOAD_ADDRESS ||
                little_word(header + 0x84) != expected - sizeof(header) ||
                little_word(header + 0x88) != checksum)) {
        return verification_refused(path, "ioc-integrity", 0, expected, total);
    }

    if (strcmp(actual, digest) != 0) {
        fprintf(
            stderr,
            "CAN441_FILE_HASH_MISMATCH: path=%s expected=%s actual=%s bytes=%lu\n",
            path, digest, actual, total);

        return 0;
    }

    printf("CAN441_FILE_VERIFIED: bytes=%lu sha256=%s ioc=%d\n", total, actual,
           ioc);

    return 1;
}

static int read_exact(int file, unsigned char *bytes, size_t count,
                      off_t offset) {
    if (lseek(file, offset, SEEK_SET) != offset) {
        return 0;
    }

    while (count != 0) {
        ssize_t received = read(file, bytes, count);

        if (received < 0 && errno == EINTR) {
            continue;
        }

        if (received < 1) {
            return 0;
        }

        bytes += received;
        count -= (size_t)received;
        offset += received;
    }

    return 1;
}

static int same_file(const char *left, const char *right,
                     unsigned long expected) {
    unsigned char first[4096];
    unsigned char second[4096];
    struct stat details;
    int source = open(left, O_RDONLY);
    int reference = open(right, O_RDONLY);
    unsigned long compared = 0;
    int valid = source >= 0 && reference >= 0;

    if (valid) {
        valid = lstat(left, &details) == 0 && S_ISREG(details.st_mode) &&
                fstat(source, &details) == 0 && S_ISREG(details.st_mode) &&
                details.st_size == (off_t)expected;
    }

    if (valid) {
        valid = lstat(right, &details) == 0 && S_ISREG(details.st_mode) &&
                fstat(reference, &details) == 0 && S_ISREG(details.st_mode) &&
                details.st_size == (off_t)expected;
    }

    while (valid && compared < expected) {
        size_t count = expected - compared < sizeof(first) ? expected - compared
                                                       : sizeof(first);

        valid = read_exact(source, first, count, (off_t)compared) &&
                read_exact(reference, second, count, (off_t)compared) &&
                memcmp(first, second, count) == 0;

        if (valid) {
            compared += count;
        }
    }

    if (source >= 0) {
        close(source);
    }

    if (reference >= 0) {
        close(reference);
    }

    return valid;
}

static int stage_verified_file(const char *source, const char *target,
                               unsigned long bytes, const char *digest,
                               int ioc) {
    unsigned char buffer[4096];
    unsigned long copied = 0;
    int input;
    int output;
    int valid = 1;

    if (!verify_file(source, bytes, digest, ioc)) {
        return 0;
    }

    input = open(source, O_RDONLY);
    output = open(target, O_WRONLY | O_CREAT | O_EXCL, 0500);

    if (input < 0 || output < 0) {
        if (input >= 0) {
            close(input);
        }

        if (output >= 0) {
            close(output);
        }

        return 0;
    }

    while (copied < bytes) {
        size_t count =
            bytes - copied < sizeof(buffer) ? bytes - copied : sizeof(buffer);

        if (read(input, buffer, count) != (ssize_t)count ||
            write(output, buffer, count) != (ssize_t)count) {
            valid = 0;
            break;
        }

        copied += (unsigned long)count;
    }

    close(input);

    if (close(output) != 0) {
        valid = 0;
    }

    return valid && verify_file(target, bytes, digest, ioc);
}

static int update_result(int file, const char *phase, int code, int integrity,
                         int programmed, int marker,
                         unsigned long output_bytes) {
    char result[512];
    int bytes = snprintf(
        result, sizeof(result),
        "CAN441_IOC_APPLICATION_RESULT phase=%s exit=%d integrity=%d "
        "programmed=%d marker=%d outputBytes=%lu physicalBootVerified=0\n",
        phase, code, integrity, programmed, marker, output_bytes);

    return bytes > 0 && bytes < (int)sizeof(result) &&
           lseek(file, 0, SEEK_SET) == 0 &&
           write(file, result, (size_t)bytes) == bytes &&
           ftruncate(file, bytes) == 0 && fsync(file) == 0;
}

typedef struct {
    unsigned char first[16384];
    unsigned char last[16384];
    size_t first_bytes;
    size_t last_bytes;
    unsigned long total;
} UpdateTranscript;

static void transcript_capture(UpdateTranscript *transcript,
                               const unsigned char *bytes, size_t count) {
    size_t first = sizeof(transcript->first) - transcript->first_bytes;

    if (first > count) {
        first = count;
    }

    memcpy(transcript->first + transcript->first_bytes, bytes, first);
    transcript->first_bytes += first;

    if (count >= sizeof(transcript->last)) {
        memcpy(transcript->last, bytes + count - sizeof(transcript->last),
               sizeof(transcript->last));
        transcript->last_bytes = sizeof(transcript->last);
    }
    else {
        size_t retained = transcript->last_bytes;

        if (retained > sizeof(transcript->last) - count) {
            retained = sizeof(transcript->last) - count;
        }

        memmove(transcript->last,
                transcript->last + transcript->last_bytes - retained, retained);
        memcpy(transcript->last + retained, bytes, count);
        transcript->last_bytes = retained + count;
    }

    if (transcript->total <= 67108864) {
        unsigned long available = 67108865 - transcript->total;

        transcript->total += count < available ? (unsigned long)count : available;
    }
}

static int transcript_save(int file, const UpdateTranscript *transcript,
                           const char *phase, int code) {
    char header[256];
    static const char gap[] = "\n[bounded log: middle output omitted]\n";
    unsigned long tail_start = transcript->total - transcript->last_bytes;
    size_t skip = tail_start < transcript->first_bytes
                    ? transcript->first_bytes - tail_start
                    : 0;
    off_t length;
    int bytes =
        snprintf(header, sizeof(header),
                 "CAN441_IOC_UPDATER_LOG phase=%s exit=%d outputBytes=%lu "
                 "retainedLimit=32768 physicalBootVerified=0\n",
                 phase, code, transcript->total);

    if (bytes < 1 || bytes >= (int)sizeof(header) ||
        skip > transcript->last_bytes || lseek(file, 0, SEEK_SET) != 0 ||
        write(file, header, (size_t)bytes) != bytes ||
        write(file, transcript->first, transcript->first_bytes) !=
        (ssize_t)transcript->first_bytes) {
        return 0;
    }

    if (tail_start > transcript->first_bytes &&
        write(file, gap, sizeof(gap) - 1) != sizeof(gap) - 1) {
        return 0;
    }

    if (write(file, transcript->last + skip, transcript->last_bytes - skip) !=
        (ssize_t)(transcript->last_bytes - skip)) {
        return 0;
    }

    length = lseek(file, 0, SEEK_CUR);

    return length >= 0 && length <= 33280 && ftruncate(file, length) == 0 &&
           fsync(file) == 0;
}

static int run_application_attempt(const char *updater, const char *image,
                                   int result, int log, int ready,
                                   unsigned int timeout) {
    UpdateTranscript transcript;
    char line[1024];
    unsigned long output_bytes = 0;
    size_t used = 0;
    int descriptors[2];
    int execution[2];
    int execution_error = 0;
    int integrity = 0;
    int programmed = 0;
    int marker = 0;
    int application_mode = 0;
    int bootloader_request = 0;
    int failure = 0;
    int overdue = 0;
    int excessive_output = 0;
    int monitor_error = 0;
    int eof = 0;
    int exited = 0;
    int outcome = 0;
    int finalized_recorded = 0;
    int full_transfer = 0;
    pid_t child;
    struct timespec started;

    memset(&transcript, 0, sizeof(transcript));

    if (!update_result(result, "running", -1, 0, 0, 0, 0) ||
        !transcript_save(log, &transcript, "running", -1) ||
        pipe(descriptors) != 0 || clock_gettime(CLOCK_MONOTONIC, &started) != 0) {
        return 1;
    }

    if (pipe(execution) != 0) {
        close(descriptors[0]);
        close(descriptors[1]);

        return 1;
    }

    if (fcntl(execution[1], F_SETFD, FD_CLOEXEC) != 0) {
        close(execution[0]);
        close(execution[1]);
        close(descriptors[0]);
        close(descriptors[1]);

        return 1;
    }

    child = fork();

    if (child == 0) {
        int null = open("/dev/null", O_RDONLY);

        if (setsid() < 0 || null < 0 || dup2(null, 0) < 0 ||
            dup2(descriptors[1], 1) < 0 || dup2(descriptors[1], 2) < 0) {
            goto execution_failed;
        }

        for (int descriptor = 3; descriptor < 1024; descriptor++) {
            if (descriptor != execution[1]) {
                close(descriptor);
            }
        }

        IocBootStatus boot_status;

        if (ioc_read_boot_status(&boot_status) != 0 ||
            !ioc_boot_allows_programming(&boot_status)) {
            fputs("CAN441_IOC_BOOT_GUARD_FAILED no_programming=1\n", stderr);
            errno = EPERM;
            goto execution_failed;
        }

#ifdef IOC_TRANSPORT_SOURCE

        if (!verify_file("/dev/shmem/vc-ioc-write-trace.so", IOC_TRANSPORT_BYTES,
                         IOC_TRANSPORT_SHA256, 0) ||
            setenv("LD_PRELOAD", "/dev/shmem/vc-ioc-write-trace.so", 1) != 0) {
            errno = EPERM;
            goto execution_failed;
        }

#endif
        execl(updater, updater, "updateAppNow", image, (char *)NULL);
execution_failed:
        execution_error = errno;
        {
            ssize_t written =
                write(execution[1], &execution_error, sizeof(execution_error));

            (void)written;
        }
        _exit(127);
    }

    close(descriptors[1]);
    close(execution[1]);

    if (child < 0) {
        close(execution[0]);
        close(descriptors[0]);

        return 1;
    }

    {
        struct timeval confirmation = {4, 0};
        fd_set execution_readers;
        ssize_t received = -1;

        FD_ZERO(&execution_readers);
        FD_SET(execution[0], &execution_readers);

        if (select(execution[0] + 1, &execution_readers, NULL, NULL,
                   &confirmation) == 1) {
            do {
                received =
                    read(execution[0], &execution_error, sizeof(execution_error));
            } while (received < 0 && errno == EINTR);
        }

        close(execution[0]);

        if (received == sizeof(execution_error) && execution_error != 0) {
            char message[128];
            int length =
                snprintf(message, sizeof(message),
                         "CAN441_IOC_EXEC_FAILED errno=%d\n", execution_error);

            while (waitpid(child, &outcome, 0) < 0 && errno == EINTR) {
            }

            close(descriptors[0]);

            if (length > 0 && (size_t)length < sizeof(message)) {
                transcript_capture(&transcript, (unsigned char *)message,
                                   (size_t)length);
            }

            transcript_save(log, &transcript, "exec-failed", 127);
            update_result(result, "exec-failed", 127, 0, 0, 0, transcript.total);

            if (ready >= 0) {
                close(ready);
            }

            return 1;
        }

        if (received != 0) {
            failure = 1;

            if (ready >= 0) {
                close(ready);
            }

            ready = -1;
            update_result(result, "launch-unconfirmed", -1, 0, 0, 0, 0);
        }
    }

    if (ready >= 0) {
        ssize_t acknowledged = write(ready, "1", 1);

        (void)acknowledged;
        close(ready);
    }

    while (!eof || !exited) {
        unsigned char buffer[4096];
        struct timeval wait;
        struct timespec now;
        fd_set readers;
        int selected;

        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            failure = 1;

            if (!monitor_error) {
                update_result(result, "monitor-error", -1, integrity, programmed,
                              marker, output_bytes);
            }

            monitor_error = 1;
        }
        else if (!overdue && (now.tv_sec - started.tv_sec > timeout ||
                              (now.tv_sec - started.tv_sec == timeout &&
                               now.tv_nsec >= started.tv_nsec))) {
            overdue = 1;

            if (!finalized_recorded) {
                update_result(result, "overdue", -1, integrity, programmed, marker,
                              output_bytes);
            }
        }

        if (!excessive_output && output_bytes > 67108864) {
            excessive_output = 1;
            failure = 1;
            update_result(result, "output-limit-monitoring", -1, integrity,
                          programmed, marker, output_bytes);
        }

        FD_ZERO(&readers);

        if (!eof) {
            FD_SET(descriptors[0], &readers);
        }

        wait.tv_sec = 0;
        wait.tv_usec = 100000;
        selected =
            select(eof ? 0 : descriptors[0] + 1, &readers, NULL, NULL, &wait);

        if (selected < 0 && errno != EINTR) {
            struct timespec backoff;

            failure = 1;

            if (!monitor_error) {
                update_result(result, "monitor-error", -1, integrity, programmed,
                              marker, output_bytes);
            }

            monitor_error = 1;
            backoff.tv_sec = 0;
            backoff.tv_nsec = 100000000;
            nanosleep(&backoff, NULL);
        }

        if (selected > 0) {
            ssize_t received = read(descriptors[0], buffer, sizeof(buffer));

            if (received == 0) {
                eof = 1;

                if (used != 0) {
                    failure = 1;
                }
            }
            else if (received < 0 && errno != EINTR) {
                failure = 1;

                if (!monitor_error) {
                    update_result(result, "monitor-error", -1, integrity, programmed,
                                  marker, output_bytes);
                }

                monitor_error = 1;
            }
            else if (received > 0) {
                int previous_integrity = integrity;
                int previous_programmed = programmed;
                int previous_marker = marker;
                int previous_failure = failure;
                int head_incomplete = transcript.first_bytes < sizeof(transcript.first);

                transcript_capture(&transcript, buffer, (size_t)received);

                if (output_bytes <= 67108864) {
                    unsigned long available = 67108865 - output_bytes;

                    output_bytes += (unsigned long)received < available
                              ? (unsigned long)received
                              : available;
                }

                for (ssize_t index = 0; index < received; index++) {
                    if (buffer[index] == '\0') {
                        failure = 1;
                    }

                    if (used == sizeof(line) - 1 && buffer[index] != '\n' &&
                        buffer[index] != '\r') {
                        failure = 1;
                    }

                    if (buffer[index] == '\n' || buffer[index] == '\r' ||
                        used == sizeof(line) - 1) {
                        line[used] = '\0';
                        unsigned int actual;
                        unsigned int total;
                        unsigned int next;
                        char extra;

                        if (sscanf(line,
                                   "Transfer Data was OK!!! transmitted: actual %u (%u). "
                                   "Next packet %u%c",
                                   &actual, &total, &next, &extra) == 3 &&
                            actual > 0 && actual <= 224 && total == R8_IOC_IMAGE_BYTES &&
                            next < 256) {
                            full_transfer = 1;
                            programmed = 1;
                        }

                        if (full_transfer && strcmp(line, "Activate OK!!!") == 0) {
                            integrity = 1;
                        }

                        if (strstr(line, "Flashing IOC_App done") != NULL) {
                            programmed = 1;
                        }

                        if (strstr(line, "Create /mnt/efs-persist/iocAppFlashed") != NULL) {
                            marker = 1;
                        }

                        if (strstr(line, "IOC App is active!!!") != NULL) {
                            application_mode = 1;
                        }

                        if (strstr(line, "ShutdownResetRequest 2 to ipc2") != NULL) {
                            bootloader_request = 1;
                        }

                        if (strstr(line, "Error occured during flashing IOC App") != NULL ||
                            strstr(line, "Update IOC_App error!") != NULL ||
                            strstr(line, "Flashing IOC_Bolo") != NULL) {
                            failure = 1;
                        }

                        used = 0;
                    }
                    else{
                        line[used++] = (char)buffer[index];
                    }
                }

                /* Activation can reset RCC before the utility prints its footer. */
                if (!failure && !application_mode && !bootloader_request &&
                    full_transfer && integrity && programmed && !finalized_recorded) {
                    finalized_recorded = update_result(result, "finalized", -1, integrity,
                                                       programmed, marker, output_bytes);

                    if (!finalized_recorded) {
                        failure = 1;
                        monitor_error = 1;
                    }
                }

                if ((head_incomplete || integrity != previous_integrity ||
                     programmed != previous_programmed || marker != previous_marker ||
                     failure != previous_failure) &&
                    !transcript_save(log, &transcript, "monitoring", -1)) {
                    failure = 1;
                    monitor_error = 1;
                    update_result(result, "log-error-monitoring", -1, integrity,
                                  programmed, marker, output_bytes);
                }
            }
        }

        if (!exited) {
            pid_t finished = waitpid(child, &outcome, WNOHANG);

            if (finished == child) {
                exited = 1;
            }
            else if (finished < 0 && errno != EINTR) {
                failure = 1;

                if (!monitor_error) {
                    update_result(result, "monitor-error", -1, integrity, programmed,
                                  marker, output_bytes);
                }

                monitor_error = 1;
            }
        }
    }

    close(descriptors[0]);
    {
        int code = WIFEXITED(outcome) ? WEXITSTATUS(outcome) : -1;
        int valid = !failure && exited && code == 0 && !application_mode &&
                    !bootloader_request && integrity && programmed && marker;
        int transition = !failure && exited && code == 0 && application_mode &&
                         bootloader_request && !integrity && !programmed && !marker;

        valid = valid && full_transfer;

        if (finalized_recorded && !failure && exited && code == 0 &&
            !application_mode && !bootloader_request && !marker) {
            if (transcript_save(log, &transcript, "finalized", code)) {
                return 0;
            }

            update_result(result, "log-error", code, integrity, programmed, marker,
                          output_bytes);

            return 1;
        }

        if (!transcript_save(log, &transcript,
                             transition ? "bootloader-requested"
                         : valid    ? "accepted"
                                    : "failed",
                             code)) {
            failure = 1;
            valid = 0;
            transition = 0;
        }

        valid = update_result(result,
                              transition ? "bootloader-not-ready"
                          : valid    ? "accepted"
                                     : "failed",
                              code, integrity, programmed, marker, output_bytes) &&
                valid;

        return valid ? 0 : 1;
    }
}

static int run_application_update(const char *updater, const char *image,
                                  const char *result_path, int ready,
                                  unsigned int timeout) {
    char log_path[1024];
    int result = open(result_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    int length;
    int log;
    int code;

    if (result < 0) {
        return 1;
    }

    length =
        snprintf(log_path, sizeof(log_path), "%s.attempt-1.log", result_path);
    log = length > 0 && length < (int)sizeof(log_path)
            ? open(log_path, O_WRONLY | O_CREAT | O_EXCL, 0600)
            : -1;

    if (log < 0) {
        update_result(result, "log-unavailable", -1, 0, 0, 0, 0);
        close(result);

        return 1;
    }

    /* A clean reset request can return while MMX is still shutting down. Only
       the reboot-aware controller can confirm readiness for a separate write. */
    code = run_application_attempt(updater, image, result, log, ready, timeout);
    close(log);
    close(result);

    return code;
}

static int detach_application_update(const char *updater, const char *image,
                                     const char *result_path,
                                     unsigned int timeout, int clear_lock) {
    int descriptors[2];
    pid_t worker;

    if (pipe(descriptors) != 0) {
        return 1;
    }

    worker = fork();

    if (worker == 0) {
        int ready = descriptors[1];
        int null;
        int code;

        close(descriptors[0]);

        if (setsid() < 0 || signal(SIGHUP, SIG_IGN) == SIG_ERR ||
            signal(SIGPIPE, SIG_IGN) == SIG_ERR ||
            signal(SIGCHLD, SIG_DFL) == SIG_ERR) {
            _exit(1);
        }

        alarm(0);
        null = open("/dev/null", O_RDWR);

        if (null < 0) {
            _exit(1);
        }

        for (int descriptor = 0; descriptor < 3; descriptor++) {
            if (dup2(null, descriptor) < 0) {
                _exit(1);
            }
        }

        for (int descriptor = 3; descriptor < 1024; descriptor++) {
            if (descriptor != ready) {
                close(descriptor);
            }
        }

        code = run_application_update(updater, image, result_path, ready, timeout);

        if (clear_lock) {
            unlink("/dev/shmem/vc-can441-ioc-update.lock");
        }

        _exit(code);
    }

    close(descriptors[1]);

    if (worker < 0) {
        close(descriptors[0]);

        return 1;
    }

    {
        struct timeval wait;
        fd_set readers;
        char ready = 0;
        int valid;

        FD_ZERO(&readers);
        FD_SET(descriptors[0], &readers);
        wait.tv_sec = 5;
        wait.tv_usec = 0;
        valid = select(descriptors[0] + 1, &readers, NULL, NULL, &wait) == 1 &&
                read(descriptors[0], &ready, 1) == 1 && ready == '1';
        close(descriptors[0]);

        if (!valid) {
            return 1;
        }

        printf("CAN441_IOC_APPLICATION_STARTED: pid=%ld result=%s\n", (long)worker,
               result_path);

        return 0;
    }
}

static int start_application_update(const char *image, int restore) {
    IocBootStatus boot_status;

    if (ioc_read_boot_status(&boot_status) != 0 ||
        !ioc_boot_allows_programming(&boot_status)) {
        fputs("CAN441_IOC_BOOT_GUARD_FAILED no_programming=1\n", stderr);

        return 1;
    }

    const char *staged_updater =
        restore ? "/dev/shmem/vc-can441-stock-restore-updater"
              : "/dev/shmem/vc-can441-stock-updater";
    const char *staged_image = restore ? "/dev/shmem/vc-can441-restore.bin"
                                     : "/dev/shmem/vc-can441-update.bin";
    const char *result_path = restore
                                ? IOC_RESULT_DIRECTORY "/ioc-restore-result.txt"
                                : IOC_RESULT_DIRECTORY "/ioc-update-result.txt";
    const char *digest = restore ? R8_IOC_STOCK_SHA256 : R8_IOC_PATCHED_SHA256;
    const char *preload = getenv("LD_PRELOAD");
    int lock;

    if ((preload != NULL && *preload != '\0' &&
         strcmp(preload, "/opt/sys/lib/libmc.so") != 0) ||
        access(result_path, F_OK) == 0) {
        return 1;
    }

    lock = open("/dev/shmem/vc-can441-ioc-update.lock",
                O_WRONLY | O_CREAT | O_EXCL, 0600);

    if (lock < 0) {
        return 1;
    }

    close(lock);

    if (!stage_verified_file(R8_IOC_UPDATER_PATH, staged_updater,
                             R8_IOC_UPDATER_BYTES, R8_IOC_UPDATER_SHA256, 0)
#ifdef IOC_TRANSPORT_SOURCE
        || !stage_verified_file(IOC_TRANSPORT_SOURCE,
                                "/dev/shmem/vc-ioc-write-trace.so",
                                IOC_TRANSPORT_BYTES, IOC_TRANSPORT_SHA256, 0)
#endif
        || !stage_verified_file(image, staged_image, R8_IOC_IMAGE_BYTES, digest,
                                1)) {
        unlink("/dev/shmem/vc-can441-ioc-update.lock");

        return 1;
    }

    return detach_application_update(staged_updater, staged_image, result_path,
                                     300, 1);
}

static int show_application_result(const char *path) {
    static const char accepted[] =
        "CAN441_IOC_APPLICATION_RESULT phase=accepted exit=0 integrity=1 "
        "programmed=1 marker=1 outputBytes=";
    const char *prefix = accepted;
    static const char finalized[] =
        "CAN441_IOC_APPLICATION_RESULT phase=finalized exit=-1 integrity=1 "
        "programmed=1 marker=1 outputBytes=";
    static const char activated[] =
        "CAN441_IOC_APPLICATION_RESULT phase=finalized exit=-1 integrity=1 "
        "programmed=1 marker=0 outputBytes=";
    char canonical[513];
    char record[513];
    char *end;
    struct stat details;
    unsigned long output_bytes;
    ssize_t bytes;
    int length;
    int input;

    if (lstat(path, &details) != 0 || !S_ISREG(details.st_mode) ||
        details.st_uid != geteuid() || details.st_size < 1 ||
        details.st_size >= (off_t)sizeof(record)) {
        return 1;
    }

    input = open(path, O_RDONLY);

    if (input < 0) {
        return 1;
    }

    bytes = read(input, record, sizeof(record) - 1);
    close(input);

    if (bytes != details.st_size || bytes < 1 || record[bytes - 1] != '\n' ||
        memchr(record, '\0', (size_t)bytes) != NULL) {
        return 1;
    }

    record[bytes] = '\0';
    fputs(record, stdout);

    if (strncmp(record, finalized, sizeof(finalized) - 1) == 0 ||
        strncmp(record, activated, sizeof(activated) - 1) == 0) {
        IocBootStatus boot_status;

        if (ioc_read_boot_status(&boot_status) != 10) {
            return 1;
        }

        prefix = strncmp(record, finalized, sizeof(finalized) - 1) == 0 ? finalized
                                                                    : activated;
    }

    if (strncmp(record, prefix, strlen(prefix)) != 0) {
        return 1;
    }

    const char *number = record + strlen(prefix);

    if (*number < '0' || *number > '9') {
        return 1;
    }

    errno = 0;
    output_bytes = strtoul(number, &end, 10);

    if (errno != 0 || output_bytes == 0 || end == number ||
        strcmp(end, " physicalBootVerified=0\n") != 0) {
        return 1;
    }

    length = snprintf(canonical, sizeof(canonical),
                      "%s%lu physicalBootVerified=0\n", prefix, output_bytes);

    return length > 0 && length == bytes &&
           memcmp(record, canonical, (size_t)bytes) == 0
             ? 0
             : 1;
}

static int show_application_logs(const char *operation) {
    const char *name = strcmp(operation, "restore") == 0
                         ? "ioc-restore-result.txt"
                         : "ioc-update-result.txt";

    for (unsigned int attempt = 1; attempt <= 2; attempt++) {
        char path[256];
        unsigned char buffer[4096];
        struct stat details;
        int length =
            snprintf(path, sizeof(path), IOC_RESULT_DIRECTORY "/%s.attempt-%u.log",
                     name, attempt);
        int input;
        size_t total = 0;

        if (length < 1 || length >= (int)sizeof(path)) {
            return 1;
        }

        if (lstat(path, &details) != 0) {
            if (errno == ENOENT) {
                continue;
            }

            return 1;
        }

        if (!S_ISREG(details.st_mode) || details.st_uid != geteuid() ||
            details.st_size < 0 || details.st_size > 33280) {
            return 1;
        }

        input = open(path, O_RDONLY);

        if (input < 0) {
            return 1;
        }

        printf("CAN441_UPDATER_ATTEMPT %u\n", attempt);

        while (total < (size_t)details.st_size) {
            size_t count = (size_t)details.st_size - total;

            if (count > sizeof(buffer)) {
                count = sizeof(buffer);
            }

            ssize_t bytes = read(input, buffer, count);

            if (bytes < 0 && errno == EINTR) {
                continue;
            }

            if (bytes < 1 ||
                fwrite(buffer, 1, (size_t)bytes, stdout) != (size_t)bytes) {
                close(input);

                return 1;
            }

            total += (size_t)bytes;
        }

        close(input);
        puts("");
    }

    return 0;
}

int main(int count, char **arguments) {
    alarm(30);
#ifdef R8_IOC_READ_ONLY

    if (count < 2 || (strcmp(arguments[1], "--check-file") != 0 &&
                      strcmp(arguments[1], "--same-file") != 0 &&
                      strcmp(arguments[1], "--check-ioc") != 0 &&
                      strcmp(arguments[1], "--check-rcc-updater") != 0)) {
        fputs("Read-only verifier: programming is not allowed\n", stderr);

        return 2;
    }

#endif

    if (count == 2 && strcmp(arguments[1], "--check-rcc-updater") == 0) {
        return verify_file("/net/rcc" R8_IOC_UPDATER_PATH, R8_IOC_UPDATER_BYTES,
                           R8_IOC_UPDATER_SHA256, 0)
               ? 0
               : 1;
    }

    if (count == 4 && strcmp(arguments[1], "--update-application") == 0 &&
        strcmp(arguments[3], "UPDATE_CAN441_APPLICATION") == 0) {
        return start_application_update(arguments[2], 0);
    }

    if (count == 4 && strcmp(arguments[1], "--restore-application") == 0 &&
        strcmp(arguments[3], "RESTORE_ORIGINAL_IOC_APPLICATION") == 0) {
        return start_application_update(arguments[2], 1);
    }

    if (count == 3 && strcmp(arguments[1], "--application-status") == 0) {
        if (strcmp(arguments[2], "update") == 0) {
            return show_application_result(IOC_RESULT_DIRECTORY
                                           "/ioc-update-result.txt");
        }

        if (strcmp(arguments[2], "restore") == 0) {
            return show_application_result(IOC_RESULT_DIRECTORY
                                           "/ioc-restore-result.txt");
        }
    }

    if (count == 3 && strcmp(arguments[1], "--application-log") == 0 &&
        (strcmp(arguments[2], "update") == 0 ||
         strcmp(arguments[2], "restore") == 0)) {
        return show_application_logs(arguments[2]);
    }

    if (count == 5 && strcmp(arguments[1], "--same-file") == 0) {
        char *end;

        errno = 0;
        unsigned long bytes = strtoul(arguments[4], &end, 10);

        if (*arguments[4] < '0' || *arguments[4] > '9' || *end != '\0' ||
            errno != 0 || bytes == 0 || bytes > 0x200000) {
            return 2;
        }

        return same_file(arguments[2], arguments[3], bytes) ? 0 : 1;
    }

    if (count == 5 && strcmp(arguments[1], "--check-file") == 0) {
        char *end;

        errno = 0;
        unsigned long bytes = strtoul(arguments[3], &end, 10);

        if (*arguments[3] < '0' || *arguments[3] > '9' || *end != '\0' ||
            errno != 0 || bytes == 0 || bytes > 67108864) {
            return 2;
        }

        return verify_file(arguments[2], bytes, arguments[4], 0) ? 0 : 1;
    }

    if (count == 4 && strcmp(arguments[1], "--check-ioc") == 0) {
        const char *digest =
            strcmp(arguments[3], "original") == 0    ? R8_IOC_STOCK_SHA256
        : strcmp(arguments[3], "candidate") == 0 ? R8_IOC_PATCHED_SHA256
                                                 : NULL;

        return digest != NULL &&
               verify_file(arguments[2], R8_IOC_IMAGE_BYTES, digest, 1)
               ? 0
               : 1;
    }

    fputs(
        "IOC application-only operation refused: invalid command or arguments\n",
        stderr);

    return 2;
}
