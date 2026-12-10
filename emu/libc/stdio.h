// Minimal libc for the WebAssembly emulator (no wasi-libc needed).
#pragma once
#include <stddef.h>
#include <stdarg.h>
int vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap) __attribute__((format(printf, 3, 0)));
int snprintf(char *buf, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
