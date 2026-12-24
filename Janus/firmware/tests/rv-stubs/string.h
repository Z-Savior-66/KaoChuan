/* freestanding 最小 string.h（仅 RISC-V 交叉编译检查用，见 README.txt）
 * 真实构建用 MounRiver 自带 newlib 的完整实现。 */
#ifndef __RV_STUB_STRING_H__
#define __RV_STUB_STRING_H__
#include <stddef.h>
void  *memcpy(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
void  *memchr(const void *s, int c, size_t n);
size_t strlen(const char *s);
#endif
