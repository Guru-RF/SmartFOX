// Host tests only (mod_mem_tests.cpp): the heap model the MOD loader is given.
#pragma once
#include <cstddef>
void *arenaAlloc(size_t n);
void arenaFree(void *p);
