#define _POSIX_C_SOURCE 200809L
#include "ioc_boot_status.h"
#include "firmware.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

int main(int count, char **arguments) {
    IocBootStatus status = {11, 0, 0, 0};
    int code;
    int program_ready = 0;
    int reader_ready = 0;

    if (count != 1 &&
        (count != 2 || (strcmp(arguments[1], "--program-ready") != 0 &&
                        strcmp(arguments[1], "--reader-ready") != 0))) {
        return 2;
    }

    program_ready = count == 2 && strcmp(arguments[1], "--program-ready") == 0;
    reader_ready = count == 2 && strcmp(arguments[1], "--reader-ready") == 0;
    alarm(5);
    code = ioc_read_boot_status(&status);
    status.mode = code;

    if (program_ready && code == 0 && !ioc_boot_allows_programming(&status)) {
        code = status.uptime_ns < R8_IOC_PROGRAM_MIN_NS ? 11 : 12;
    }

    if (reader_ready &&
        (status.mode != 10 || status.uptime_ns > R8_READER_START_MAX_NS)) {
        code = 12;
    }

    printf("IOC_BOOT_STATUS source=RCC_confstr_0x202 mode=%s raw=%02x "
           "masked=%02x uptime_ns=%llu config_bytes=%u programming_allowed=%d "
           "startup_snapshot=1\n",
           status.mode == 0    ? "bootloader"
         : status.mode == 10 ? "application"
                             : "unknown",
           status.raw, status.raw & 0xc9, (unsigned long long)status.uptime_ns,
           status.config_bytes, ioc_boot_allows_programming(&status));

    if (code != 0 && code != 10) {
        fprintf(stderr, "IOC_BOOT_STATUS_UNAVAILABLE exit=%d errno=%d\n", code,
                errno);
    }

    return code;
}
