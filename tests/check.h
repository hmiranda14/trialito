#pragma once
#include <cstdio>
inline int g_failures = 0;
#define CHECK(cond, ...) do { const bool ok_ = (cond); printf("%s  ", ok_ ? "ok  " : "FAIL"); printf(__VA_ARGS__); printf("\n"); if (!ok_) ++g_failures; } while (0)
