// SPDX-License-Identifier: GPL-3.0-or-later
#include "ime/engine.h"
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    assert(argc == 3);
    mkdir(argv[1], 0700);
    assert(engine_open(argv[2], argv[1], argv[1], argv[1]) == NULL);
    void *h = dlopen(argv[2], RTLD_NOW | RTLD_NOLOAD);
    assert(h == NULL);
    puts("engine open ok");
    return 0;
}
