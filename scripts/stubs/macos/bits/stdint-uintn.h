// uint64_t as macOS has it, in the place of glibc's header of this name: `unsigned long long`, a
// type of its own beside size_t's `unsigned long`. Clang reads the changed files with these two
// (scripts/syntax.ts): what mixes the two types compiles on Linux and is refused on a Mac.
#ifndef _BITS_STDINT_UINTN_H
#define _BITS_STDINT_UINTN_H 1

#include <bits/types.h>

typedef __uint8_t uint8_t;
typedef __uint16_t uint16_t;
typedef __uint32_t uint32_t;
__extension__ typedef unsigned long long uint64_t;

#endif
