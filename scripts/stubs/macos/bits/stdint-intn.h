// int64_t as macOS has it: stdint-uintn.h, beside this one, says why.
#ifndef _BITS_STDINT_INTN_H
#define _BITS_STDINT_INTN_H 1

#include <bits/types.h>

typedef __int8_t int8_t;
typedef __int16_t int16_t;
typedef __int32_t int32_t;
__extension__ typedef long long int64_t;

#endif
