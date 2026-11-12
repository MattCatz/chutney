/* riu_r BANK [OFFSET]: one 16-bit register of the SoC's register block
 * (the RIU), or a whole bank, in Miyoo's riu_r's arguments (hex) and
 * output, which Onion's read_uuid parses. The block is mapped from
 * /dev/mem at its fixed address: Miyoo's asks /dev/msys for it. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#define RIU_BASE 0x1f000000UL
#define BANK_SIZE 0x200UL   /* 128 registers, 4 bytes apart */

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "usage: riu_r BANK [OFFSET]\n");
        return 1;
    }
    unsigned long bank = strtoul(argv[1], NULL, 16);
    long page = sysconf(_SC_PAGESIZE);
    unsigned long addr = RIU_BASE + bank * BANK_SIZE;
    unsigned long start = addr & ~(page - 1);
    size_t len = addr - start + BANK_SIZE;

    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0) {
        fprintf(stderr, "Can't open /dev/mem\n");
        return 1;
    }
    uint8_t *map = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, start);
    if (map == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    volatile uint16_t *reg = (volatile uint16_t *)(map + (addr - start));

    if (argc == 3) {
        unsigned long off = strtoul(argv[2], NULL, 16);
        if (off >= BANK_SIZE / 4) {
            fprintf(stderr, "offset past the bank\n");
            return 1;
        }
        printf("BANK:0x%lX 16bit-offset 0x%02lX\n0x%04X\n", bank, off, reg[off * 2]);
        return 0;
    }
    printf("BANK:0x%lX\n", bank);
    for (unsigned long off = 0; off < BANK_SIZE / 4; off++) {
        if (off % 8 == 0) printf("%02lX: ", off);
        printf("0x%04X ", reg[off * 2]);
        if (off % 8 == 7) printf("\n");
    }
    return 0;
}
