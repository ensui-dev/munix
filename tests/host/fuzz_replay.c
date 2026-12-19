/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Replays inputs through the fuzz harness without libFuzzer (any C compiler, sanitizers when available):
 *   fuzz_replay FILE...
 * Used by tools/tests/test_fuzz_regress.py for the inputs in tests/host/fuzz_regress/<module>/, each of which once
 * crashed or hung a module. Exit 0 when every file ran through.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        if (!f)
            return 2;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *buf = malloc(n > 0 ? (size_t)n : 1u);
        if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n)
            return 3;
        fclose(f);
        LLVMFuzzerTestOneInput(buf, (size_t)n);
        free(buf);
    }
    return 0;
}
