/* freestanding 最小 stdio.h（仅交叉编译检查用，见 README.txt） */
#ifndef __RV_STUB_STDIO_H__
#define __RV_STUB_STDIO_H__
#include <stddef.h>
#include <stdarg.h>
int printf(const char *fmt, ...);
int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int snprintf(char *buf, size_t n, const char *fmt, ...);
int puts(const char *s);
#endif
