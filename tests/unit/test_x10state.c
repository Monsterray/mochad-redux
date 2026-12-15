/*
 * Tests for the RF security sensor table in x10state.c.
 * The table holds 512 entries; the last slot must be usable and extra
 * sensors must be dropped without writing past the table.
 */
#include <stdio.h>

#include "global.h"
#include "protocol_stubs.h"
#include "x10state.h"

#define TABLE_SIZE 512

static void add_sensor(unsigned int n) {
    unsigned char addr[3];

    addr[0] = 0;
    addr[1] = (unsigned char)(n >> 8);
    addr[2] = (unsigned char)n;
    hua_sec_event(addr, 0x04, 0);
}

int main(void) {
    unsigned int n;
    int failures = 0;

    hua_sec_init();
    for (n = 1; n <= TABLE_SIZE + 5; n++)
        add_sensor(n);

    for (n = 1; n <= TABLE_SIZE; n++) {
        if (hua_getstatus_sec(0, n) != 1) {
            fprintf(stderr, "FAIL sensor %u was not stored\n", n);
            failures++;
        }
    }
    if (hua_getstatus_sec(0, TABLE_SIZE + 1) != -1) {
        fprintf(stderr, "FAIL sensor %u beyond the table was stored\n", TABLE_SIZE + 1);
        failures++;
    }
    if (failures)
        return 1;
    puts("PASS: x10state sensor table");
    return 0;
}
