/*
 * string.c - libunix: string.h and stdlib.h functions (the compiler may
 * also call memcpy / memset / memmove / memcmp by itself).
 */
#include "unix.h"

void*
memcpy (void* dst, const void* src, size_t n)
{
  unsigned char*       d = (unsigned char*)dst;
  const unsigned char* s = (const unsigned char*)src;
  while (n--)
    *d++ = *s++;
  return dst;
}

void*
memmove (void* dst, const void* src, size_t n)
{
  unsigned char*       d = (unsigned char*)dst;
  const unsigned char* s = (const unsigned char*)src;
  if (d < s)
    while (n--)
      *d++ = *s++;
  else
    while (n--)
      d[n] = s[n];
  return dst;
}

void*
memset (void* dst, int c, size_t n)
{
  unsigned char* d = (unsigned char*)dst;
  while (n--)
    *d++ = (unsigned char)c;
  return dst;
}

int
memcmp (const void* a, const void* b, size_t n)
{
  const unsigned char* x = (const unsigned char*)a;
  const unsigned char* y = (const unsigned char*)b;
  for (; n; --n, ++x, ++y)
    if (*x != *y)
      return *x - *y;
  return 0;
}

size_t
strlen (const char* s)
{
  size_t n = 0u;
  while (s[n])
    n++;
  return n;
}

int
strcmp (const char* a, const char* b)
{
  while (*a && *a == *b)
    a++, b++;
  return (unsigned char)*a - (unsigned char)*b;
}

int
strncmp (const char* a, const char* b, size_t n)
{
  for (; n; --n, ++a, ++b)
    if (*a != *b || !*a)
      return (unsigned char)*a - (unsigned char)*b;
  return 0;
}

char*
strcpy (char* dst, const char* src)
{
  char* d = dst;
  while ((*d++ = *src++))
    ;
  return dst;
}

char*
strcat (char* dst, const char* src)
{
  strcpy (dst + strlen (dst), src);
  return dst;
}

char*
strncpy (char* dst, const char* src, size_t n)
{
  size_t i = 0u;
  for (; i < n && src[i]; ++i)
    dst[i] = src[i];
  for (; i < n; ++i)
    dst[i] = '\0';
  return dst;
}

char*
strchr (const char* s, int c)
{
  for (;; ++s)
    {
      if (*s == (char)c)
        return (char*)s;
      if (!*s)
        return 0;
    }
}

long
strtol (const char* s, char** end, int base)
{
  while (*s == ' ' || *s == '\t')
    s++;
  int neg = 0;
  if (*s == '-' || *s == '+')
    neg = (*s++ == '-');
  if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
    {
      s += 2;
      base = 16;
    }
  else if (base == 0)
    base = (s[0] == '0') ? 8 : 10;
  unsigned long v = 0u;
  for (;; ++s)
    {
      int d;
      if (*s >= '0' && *s <= '9')
        d = *s - '0';
      else if (*s >= 'a' && *s <= 'z')
        d = *s - 'a' + 10;
      else if (*s >= 'A' && *s <= 'Z')
        d = *s - 'A' + 10;
      else
        break;
      if (d >= base)
        break;
      v = v * (unsigned long)base + (unsigned long)d;
    }
  if (end)
    *end = (char*)s;
  return neg ? -(long)v : (long)v;
}

int atoi (const char* s) { return (int)strtol (s, 0, 10); }
int abs (int v) { return v < 0 ? -v : v; }
