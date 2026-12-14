#ifndef VC_IOC_BOOT_STATUS_H
#define VC_IOC_BOOT_STATUS_H
#include "firmware.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    int mode;
    unsigned char raw;
    uint64_t uptime_ns;
    uint32_t config_bytes;
} IocBootStatus;

static inline int ioc_boot_allows_programming(const IocBootStatus *status) {
    return status->mode == 0 && status->uptime_ns >= R8_IOC_PROGRAM_MIN_NS &&
           status->uptime_ns <= R8_IOC_PROGRAM_MAX_NS;
}

static int ioc_classify_boot_record(const unsigned char *bytes, size_t length,
                                    unsigned char *raw) {
    static const char prefix[] = "IOC_BOOTMODE=";
    const unsigned char *record = NULL;
    const unsigned char *terminator = memchr(bytes, '\0', length);
    const size_t prefix_length = sizeof(prefix) - 1;

    if (terminator == NULL) {
        return 12;
    }

    for (size_t index = 0; index + prefix_length <= length; ++index) {
        if (memcmp(bytes + index, prefix, prefix_length) != 0) {
            continue;
        }

        if (bytes + index >= terminator) {
            return 12;
        }

        if (record != NULL) {
            return 12;
        }

        if (index + prefix_length + 11 >= length) {
            return 12;
        }

        record = bytes + index + prefix_length;
    }

    if (record == NULL) {
        return 12;
    }

    *raw = record[10];

    if (*raw == 0x7e) {
        return 12;
    }

    unsigned int masked = *raw & 0xc9;

    return masked == 0x40 ? 0 : masked == 0x41 ? 10 : 12;
}

#include <time.h>
#include <unistd.h>

static int ioc_read_boot_status(IocBootStatus *status) {
    unsigned char bytes[4096];
    struct timespec now;
    size_t length;

    status->mode = 11;
    status->raw = 0;
    status->uptime_ns = 0;
    status->config_bytes = 0;
    memset(bytes, 0, sizeof(bytes));
    /* RCC MIBRoot obtains IOC_BOOTMODE from this kernel configuration string. */
    length = confstr(0x202, NULL, 0);

    if (length == 0) {
        return 11;
    }

    status->config_bytes = length <= UINT32_MAX ? (uint32_t)length : UINT32_MAX;

    if (length > sizeof(bytes)) {
        status->mode = 12;

        return 12;
    }

    const size_t expected = length;

    length = confstr(0x202, (char *)bytes, sizeof(bytes));

    if (length != expected || clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return 11;
    }

    status->uptime_ns =
        (uint64_t)now.tv_sec * 1000000000ULL + (unsigned int)now.tv_nsec;
    status->mode = ioc_classify_boot_record(bytes, length, &status->raw);

    return status->mode;
}

#endif
