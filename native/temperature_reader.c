#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct can441_sample {
    uint32_t sequence;
    uint64_t received_milliseconds;
    unsigned int available;
    unsigned int raw_temperature;
};

struct temperature_raw_sample {
    uint32_t sequence;
    uint64_t received_milliseconds;
    unsigned char telegram[22];
    unsigned int transport_usable;
};

static uint16_t little16(const unsigned char *bytes) {
    return (uint16_t)((uint16_t)bytes[0] | (uint16_t)bytes[1] << 8);
}

static uint32_t little32(const unsigned char *bytes) {
    return (uint32_t)little16(bytes) | (uint32_t)little16(bytes + 2) << 16;
}

static uint32_t can441_identifier(const unsigned char *bytes) {
    uint32_t header = little32(bytes + 8);

    return header & ((header & 0x80000000U) != 0 ? 0x1fffffffU : 0x7ffU);
}

static uint32_t can441_checksum(const unsigned char *bytes, size_t count) {
    uint32_t value = 2166136261U;

    for (size_t index = 0; index < count; ++index) {
        value = (value ^ bytes[index]) * 16777619U;
    }

    return value;
}

static int can441_receive(struct can441_sample *sample,
                          const unsigned char *bytes, size_t count,
                          uint64_t milliseconds) {
    if (count != 22 || bytes[0] != 1 || little16(bytes + 4) != 0 ||
        (bytes[11] & 0x80U) != 0 || can441_identifier(bytes) != 0x441) {
        return 0;
    }

    ++sample->sequence;

    if (sample->sequence == 0) {
        sample->sequence = 1;
    }

    sample->received_milliseconds = milliseconds;
    sample->available =
        little16(bytes + 2) == 0 && bytes[6] == 8 && bytes[21] != 255;
    sample->raw_temperature = bytes[21];

    return 1;
}

static int can441_fresh(const struct can441_sample *sample,
                        uint64_t milliseconds,
                        unsigned int timeout_milliseconds) {
    return timeout_milliseconds != 0 && sample->sequence != 0 &&
           sample->available && milliseconds >= sample->received_milliseconds &&
           milliseconds - sample->received_milliseconds < timeout_milliseconds;
}

static int temperature_raw_receive(struct temperature_raw_sample *sample,
                                   unsigned int identifier,
                                   const unsigned char *bytes, size_t count,
                                   uint64_t milliseconds) {
    if ((identifier != 0x640 && identifier != 0x647) || count != 22 ||
        bytes[0] != 1 || little16(bytes + 4) != 0 || (bytes[11] & 0x80U) != 0 ||
        can441_identifier(bytes) != identifier) {
        return 0;
    }

    ++sample->sequence;

    if (sample->sequence == 0) {
        sample->sequence = 1;
    }

    sample->received_milliseconds = milliseconds;
    memcpy(sample->telegram, bytes, sizeof(sample->telegram));
    sample->transport_usable =
        little16(bytes + 2) == 0 && bytes[6] == (identifier == 0x640 ? 6 : 8);

    return 1;
}

static int temperature_raw_fresh(const struct temperature_raw_sample *sample,
                                 uint64_t milliseconds,
                                 unsigned int timeout_milliseconds) {
    return timeout_milliseconds != 0 && sample->sequence != 0 &&
           sample->transport_usable &&
           milliseconds >= sample->received_milliseconds &&
           milliseconds - sample->received_milliseconds < timeout_milliseconds;
}

static int temperature_raw_format(const struct temperature_raw_sample *sample,
                                  unsigned int identifier,
                                  uint64_t milliseconds,
                                  unsigned int timeout_milliseconds,
                                  char *record, size_t capacity) {
    int count;

    if (identifier != 0x640 && identifier != 0x647) {
        return 0;
    }

    if (sample->sequence == 0) {
        return snprintf(record, capacity, "VCTEMP_INIT 1 %03x", identifier);
    }

    count = snprintf(record, capacity, "VCTEMP 1 %03x %u %u %u ", identifier,
                     sample->sequence,
                     (unsigned int)temperature_raw_fresh(sample, milliseconds,
                                                         timeout_milliseconds),
                     timeout_milliseconds);

    if (count < 1 || (size_t)count >= capacity) {
        return 0;
    }

    for (size_t index = 0; index < sizeof(sample->telegram); ++index) {
        if ((size_t)count + 2 >= capacity ||
            snprintf(record + count, capacity - (size_t)count, "%02x",
                     sample->telegram[index]) != 2) {
            return 0;
        }

        count += 2;
    }

    return count;
}

typedef int (*can441_open_function)(const char *, int, ...);
typedef ssize_t (*can441_read_function)(int, void *, size_t);
typedef int (*can441_close_function)(int);

static pthread_mutex_t can441_mutex = PTHREAD_MUTEX_INITIALIZER;
static can441_read_function can441_read_next;
static unsigned char can441_descriptors[1024];
static struct can441_sample can441_latest;
static struct temperature_raw_sample temperature_raw_latest[2];
static int temperature_raw_reports[2] = {-1, -1};
static unsigned int temperature_raw_published_fresh[2];
static unsigned int can441_timeout;
static unsigned int can441_reads;
static unsigned int can441_positive_reads;
static unsigned int can441_valid_frames;
static unsigned int can441_legacy_frames;
static unsigned int can441_read_errors;
static uint32_t can441_last_identifier = UINT32_MAX;
static ssize_t can441_last_result;
static int can441_last_error;
static int can441_last_bus = -1;
static int can441_last_type = -1;
static int can441_published_available;
static int can441_enabled;
static int can441_report = -1;
static int can441_io_report = -1;

static uint64_t can441_milliseconds(void) {
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return 0;
    }

    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static int can441_write_record(int file, char *record, int count) {
    struct stat details;

    if (file < 0 || count < 1 || count + 10 >= 128) {
        return 0;
    }

    if (fstat(file, &details) != 0 || !S_ISREG(details.st_mode) ||
        details.st_uid != geteuid() || details.st_size > 128) {
        return 0;
    }

    {
        uint32_t checksum =
            can441_checksum((const unsigned char *)record, (size_t)count);
        int suffix =
            snprintf(record + count, 128 - (size_t)count, " %08x\n", checksum);

        if (suffix != 10) {
            return 0;
        }

        count += suffix;
    }

    return pwrite(file, record, (size_t)count, 0) == count &&
           ftruncate(file, count) == 0;
}

static void can441_publish(uint64_t milliseconds) {
    char record[128];
    int count;

    if (can441_latest.sequence == 0) {
        count = snprintf(record, sizeof(record), "VC441_%s 1 %u %u",
                         can441_reads == 0 ? "INIT" : "WAIT",
                         (unsigned int)getpid(), can441_reads);
    }
    else {
        count = snprintf(record, sizeof(record), "VC441 1 %u %u %u %u",
                         can441_latest.sequence,
                         (unsigned int)can441_fresh(&can441_latest, milliseconds,
                                                    can441_timeout),
                         can441_latest.raw_temperature, can441_timeout);
    }

    if (!can441_write_record(can441_report, record, count)) {
        can441_enabled = 0;
    }
}

static void can441_publish_io(void) {
    char record[128];
    int count =
        snprintf(record, sizeof(record),
                 "VC441_IO 1 %u %u %u %u %u %ld %d %08x %d %d", can441_reads,
                 can441_positive_reads, can441_valid_frames, can441_legacy_frames,
                 can441_read_errors, (long)can441_last_result, can441_last_error,
                 can441_last_identifier, can441_last_bus, can441_last_type);

    can441_write_record(can441_io_report, record, count);
}

static void temperature_raw_publish(unsigned int index, uint64_t milliseconds) {
    char record[128];
    unsigned int identifier = index == 0 ? 0x640 : 0x647;
    int count = temperature_raw_format(&temperature_raw_latest[index], identifier,
                                       milliseconds, can441_timeout, record,
                                       sizeof(record));

    can441_write_record(temperature_raw_reports[index], record, count);
}

__attribute__((constructor)) static void can441_initialize(void) {
    const char *enabled = getenv("COCKPIT_CAN441_TAP");
    const char *timeout = getenv("COCKPIT_CAN441_TIMEOUT_MS");
    char *end;
    unsigned long parsed;

    /* Do not take a dynamic-loader lock in every IPC worker's read path. */
    can441_read_next = (can441_read_function)dlsym(RTLD_NEXT, "read");

    if (can441_read_next == NULL) {
        fputs("CAN441: unable to resolve the original read\n", stderr);

        return;
    }

    if (enabled == NULL || strcmp(enabled, "1") != 0 || timeout == NULL) {
        return;
    }

    parsed = strtoul(timeout, &end, 10);

    if (*timeout == '\0' || *end != '\0' || parsed < 1 || parsed > 10000) {
        return;
    }

    can441_timeout = (unsigned int)parsed;
    can441_report =
        open("/dev/shmem/vc-can441.feed", O_WRONLY | O_CREAT | O_EXCL, 0644);

    if (can441_report < 0) {
        return;
    }

    can441_io_report =
        open("/dev/shmem/vc-can441.io", O_WRONLY | O_CREAT | O_EXCL, 0644);
    can441_enabled = 1;
    can441_publish(can441_milliseconds());
    can441_publish_io();
    enabled = getenv("COCKPIT_TEMPERATURE_RAW_TAP");

    if (can441_enabled && enabled != NULL && strcmp(enabled, "1") == 0) {
        temperature_raw_reports[0] =
            open("/dev/shmem/vc-can640.raw", O_WRONLY | O_CREAT | O_EXCL, 0644);
        temperature_raw_reports[1] =
            open("/dev/shmem/vc-can647.raw", O_WRONLY | O_CREAT | O_EXCL, 0644);

        for (unsigned int index = 0; index < 2; ++index) {
            if (temperature_raw_reports[index] >= 0) {
                temperature_raw_publish(index, can441_milliseconds());
            }
        }
    }
}

static int can441_open(const char *symbol, const char *path, int flags,
                       mode_t mode) {
    can441_open_function original =
        (can441_open_function)dlsym(RTLD_NEXT, symbol);
    int descriptor;
    int error;

    if (original == NULL) {
        errno = ENOSYS;

        return -1;
    }

    descriptor = original(path, flags, mode);
    error = errno;

    if (descriptor >= 0 && descriptor < (int)sizeof(can441_descriptors)) {
        pthread_mutex_lock(&can441_mutex);
        int tracked = can441_enabled && path != NULL &&
                      strcmp(path, "/dev/ipc/ipc8") == 0 &&
                      (flags & O_ACCMODE) != O_WRONLY;

        __atomic_store_n(&can441_descriptors[descriptor], tracked,
                         __ATOMIC_RELEASE);
        pthread_mutex_unlock(&can441_mutex);
    }

    errno = error;

    return descriptor;
}

int open(const char *path, int flags, ...) {
    mode_t mode = 0;

    if ((flags & O_CREAT) != 0) {
        va_list arguments;

        va_start(arguments, flags);
        mode = (mode_t)va_arg(arguments, int);
        va_end(arguments);
    }

    return can441_open("open", path, flags, mode);
}

int open64(const char *path, int flags, ...) {
    mode_t mode = 0;

    if ((flags & O_CREAT) != 0) {
        va_list arguments;

        va_start(arguments, flags);
        mode = (mode_t)va_arg(arguments, int);
        va_end(arguments);
    }

    return can441_open("open64", path, flags, mode);
}

ssize_t read(int descriptor, void *bytes, size_t count) {
    can441_read_function original = can441_read_next;
    ssize_t received;
    int error;

    if (original == NULL) {
        /* A different library's initializer can read before ours runs. */
        int saved = errno;

        original = (can441_read_function)dlsym(RTLD_NEXT, "read");

        if (original == NULL) {
            errno = ENOSYS;

            return -1;
        }

        errno = saved;
    }

    received = original(descriptor, bytes, count);

    if ((unsigned int)descriptor >= sizeof(can441_descriptors) ||
        !__atomic_load_n(&can441_descriptors[descriptor], __ATOMIC_ACQUIRE)) {
        return received;
    }

    error = errno;
    {
        pthread_mutex_lock(&can441_mutex);

        if (can441_enabled &&
            __atomic_load_n(&can441_descriptors[descriptor], __ATOMIC_RELAXED)) {
            const unsigned char *message = bytes;
            uint64_t milliseconds = can441_milliseconds();
            int changed = 0;
            int available;

            ++can441_reads;
            can441_last_result = received;
            can441_last_error = received < 0 ? error : 0;
            can441_last_identifier = UINT32_MAX;
            can441_last_bus = -1;
            can441_last_type = received > 0 ? message[0] : -1;

            if (received < 0) {
                ++can441_read_errors;
            }

            if (received > 0) {
                ++can441_positive_reads;
            }

            if (received >= 6 && message[0] == 1) {
                can441_last_bus = little16(message + 4);
            }

            if (received >= 12 && message[0] == 1) {
                can441_last_identifier = little32(message + 8);
            }

            if (received == 22 && message[0] == 1 && can441_last_bus == 0 &&
                (message[11] & 0x80U) == 0 && message[6] <= 8) {
                ++can441_valid_frames;

                if (can441_identifier(message) == 0x134) {
                    ++can441_legacy_frames;
                }
            }

            if (milliseconds != 0 && received > 0) {
                changed = can441_receive(&can441_latest, bytes, (size_t)received,
                                         milliseconds);
            }

            available = can441_fresh(&can441_latest, milliseconds, can441_timeout);

            if (changed || available != can441_published_available ||
                (can441_latest.sequence == 0 && (can441_reads & 255U) == 1U)) {
                can441_publish(milliseconds);
                can441_published_available = available;
            }

            if ((can441_reads & 255U) == 1U) {
                can441_publish_io();
            }

            for (unsigned int index = 0; index < 2; ++index) {
                if (temperature_raw_reports[index] < 0) {
                    continue;
                }

                unsigned int identifier = index == 0 ? 0x640 : 0x647;
                int raw_changed =
                    milliseconds != 0 && received > 0 &&
                    temperature_raw_receive(&temperature_raw_latest[index], identifier,
                                            bytes, (size_t)received, milliseconds);
                unsigned int fresh = (unsigned int)temperature_raw_fresh(
                    &temperature_raw_latest[index], milliseconds, can441_timeout);

                if (raw_changed || fresh != temperature_raw_published_fresh[index]) {
                    temperature_raw_publish(index, milliseconds);
                    temperature_raw_published_fresh[index] = fresh;
                }
            }
        }

        pthread_mutex_unlock(&can441_mutex);
    }
    errno = error;

    return received;
}

int close(int descriptor) {
    can441_close_function original =
        (can441_close_function)dlsym(RTLD_NEXT, "close");

    if (original == NULL) {
        errno = ENOSYS;

        return -1;
    }

    if (descriptor >= 0 && descriptor < (int)sizeof(can441_descriptors)) {
        pthread_mutex_lock(&can441_mutex);
        __atomic_store_n(&can441_descriptors[descriptor], 0, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&can441_mutex);
    }

    return original(descriptor);
}
