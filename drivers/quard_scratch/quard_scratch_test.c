#include <stdio.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <errno.h>

#define QUARD_SCRATCH_IOC_MAGIC      'q'
#define QUARD_SCRATCH_IOC_SET_PERIOD _IOW(QUARD_SCRATCH_IOC_MAGIC, 1, uint32_t)
#define QUARD_SCRATCH_IOC_START      _IO(QUARD_SCRATCH_IOC_MAGIC, 2)
#define QUARD_SCRATCH_IOC_STOP       _IO(QUARD_SCRATCH_IOC_MAGIC, 3)
#define QUARD_SCRATCH_IOC_GET_COUNT  _IOR(QUARD_SCRATCH_IOC_MAGIC, 4, uint32_t)

int main(void)
{
    int fd;
    uint32_t period_us = 100000; /* 100ms */
    uint32_t count;
    struct pollfd pfd;

    fd = open("/dev/quard_scratch", O_RDWR);
    if (fd < 0) {
        perror("open");
        return 1;
    }

    if (ioctl(fd, QUARD_SCRATCH_IOC_SET_PERIOD, &period_us) < 0) {
        perror("ioctl SET_PERIOD");
        return 1;
    }

    if (ioctl(fd, QUARD_SCRATCH_IOC_START) < 0) {
        perror("ioctl START");
        return 1;
    }

    pfd.fd = fd;
    pfd.events = POLLIN;

    for (int i = 0; i < 5; i++) {
        int ret = poll(&pfd, 1, 2000);
        if (ret < 0) {
            perror("poll");
            break;
        }
        if (ret == 0) {
            printf("poll timeout\n");
            continue;
        }
        if (read(fd, &count, sizeof(count)) == sizeof(count))
            printf("irq count = %u\n", count);
    }

    ioctl(fd, QUARD_SCRATCH_IOC_GET_COUNT, &count);
    printf("timer count = %u\n", count);

    ioctl(fd, QUARD_SCRATCH_IOC_STOP);
    close(fd);
    return 0;
}