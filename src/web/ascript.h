// Arabic contextual shaping (see ascript.c).
#ifndef ASCRIPT_H
#define ASCRIPT_H
#include <stdint.h>

int      arabic_join_type(uint32_t cp);   // 0 other, 1 dual, 2 right, 3 non-joining, 4 transparent
uint32_t arabic_form(uint32_t cp, int prev_left, int next_right);

#endif
