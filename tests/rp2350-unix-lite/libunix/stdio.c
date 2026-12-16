/*
 * stdio.c - libunix: printf and friends, written to the process's own
 * terminal through the OS's puts (which adds nothing).
 *
 * Conversions: %d %i %u %x %X %o %c %s %p %f %%, with the flags '-' and
 * '0', a width and a precision (also '*'), and the length 'l' (ignored:
 * int and long are both 32 bits). No 'll': no 64-bit integers. %f works
 * in single precision (about 7 significant digits) and rounds
 * halves up (printf ("%.0f", 2.5) gives 3; glibc gives 2).
 */
#include "../unix_abi.h"
#include "unix.h"

extern const unix_api_t* __unix_sys;

/* Output: a buffer, or the terminal in chunks. */
typedef struct
{
  char*  buf;  /* NULL: the terminal */
  size_t size; /* buffer size (with the final NUL) */
  size_t n;    /* characters produced so far */
  char   chunk[64];
  size_t cn;
} out_t;

static void
out_flush (out_t* o)
{
  if (!o->buf && o->cn)
    {
      o->chunk[o->cn] = '\0';
      __unix_sys->puts (o->chunk);
      o->cn = 0u;
    }
}

static void
out_c (out_t* o, char c)
{
  if (o->buf)
    {
      if (o->n + 1u < o->size)
        o->buf[o->n] = c;
    }
  else
    {
      o->chunk[o->cn++] = c;
      if (o->cn == sizeof (o->chunk) - 1u)
        out_flush (o);
    }
  o->n++;
}

static void
out_pad (out_t* o, int n, char c)
{
  while (n-- > 0)
    out_c (o, c);
}

/* An unsigned number in a base, into tmp (backwards); returns its length. */
static int
utoa_rev (uint32_t v, unsigned base, int upper, char* tmp)
{
  const char* dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
  int         n   = 0;
  do
    {
      tmp[n++] = dig[v % base];
      v /= base;
    }
  while (v);
  return n;
}

static void
out_num (out_t* o, uint32_t v, unsigned base, int upper, int neg, int width,
         int prec, int left, int zero)
{
  char tmp[12];
  int  len = utoa_rev (v, base, upper, tmp);
  if (prec == 0 && v == 0u)
    len = 0;
  int digits = (prec > len) ? prec : len;
  int total  = digits + (neg ? 1 : 0);
  if (!left && !(zero && prec < 0))
    out_pad (o, width - total, ' ');
  if (neg)
    out_c (o, '-');
  if (!left && zero && prec < 0)
    out_pad (o, width - total, '0');
  out_pad (o, digits - len, '0');
  while (len > 0)
    out_c (o, tmp[--len]);
  if (left)
    out_pad (o, width - total, ' ');
}

/* %f in single precision: the double from va_arg is turned into a float
 * once, and the rest runs on the FPU (the M33's is single-precision; double
 * arithmetic would pull libgcc's software routines, about 4 KB, into every
 * app that prints a float). About 7 significant digits. */
static void
out_float (out_t* o, float v, int width, int prec, int left, int zero)
{
  if (prec < 0)
    prec = 6;
  if (prec > 9)
    prec = 9;
  int neg = v < 0.0f;
  if (neg)
    v = -v;
  uint32_t scale = 1u;
  for (int i = 0; i < prec; ++i)
    scale *= 10u;
  if (v >= 4294967040.0f) /* too big for this simple printf */
    {
      const char* s = neg ? "-big" : "big";
      while (*s)
        out_c (o, *s++);
      return;
    }
  uint32_t ip   = (uint32_t)v;
  float    frac = (v - (float)ip) * (float)scale + 0.5f;
  uint32_t fp   = (uint32_t)frac;
  if (fp >= scale) /* rounding carried into the integer part */
    {
      fp -= scale;
      ip++;
    }
  char tmp[12];
  int  il    = utoa_rev (ip, 10u, 0, tmp);
  int  total = il + (prec ? prec + 1 : 0) + (neg ? 1 : 0);
  if (!left && !zero)
    out_pad (o, width - total, ' ');
  if (neg)
    out_c (o, '-');
  if (!left && zero)
    out_pad (o, width - total, '0');
  while (il > 0)
    out_c (o, tmp[--il]);
  if (prec)
    {
      out_c (o, '.');
      char ft[12];
      int  fl = utoa_rev (fp, 10u, 0, ft);
      out_pad (o, prec - fl, '0');
      while (fl > 0)
        out_c (o, ft[--fl]);
    }
  if (left)
    out_pad (o, width - total, ' ');
}

static int
format (out_t* o, const char* f, va_list ap)
{
  for (; *f; ++f)
    {
      if (*f != '%')
        {
          out_c (o, *f);
          continue;
        }
      ++f;
      int left = 0, zero = 0, width = 0, prec = -1;
      for (;; ++f)
        if (*f == '-')
          left = 1;
        else if (*f == '0')
          zero = 1;
        else
          break;
      if (*f == '*')
        {
          width = va_arg (ap, int);
          if (width < 0)
            {
              left  = 1;
              width = -width;
            }
          ++f;
        }
      else
        while (*f >= '0' && *f <= '9')
          width = width * 10 + (*f++ - '0');
      if (*f == '.')
        {
          ++f;
          prec = 0;
          if (*f == '*')
            {
              prec = va_arg (ap, int);
              ++f;
            }
          else
            while (*f >= '0' && *f <= '9')
              prec = prec * 10 + (*f++ - '0');
        }
      while (*f == 'l' || *f == 'h' || *f == 'z')
        ++f;
      switch (*f)
        {
        case 'd':
        case 'i':
          {
            int32_t v = va_arg (ap, int32_t);
            out_num (o, v < 0 ? 0u - (uint32_t)v : (uint32_t)v, 10u, 0, v < 0,
                     width, prec, left, zero);
            break;
          }
        case 'u':
          out_num (o, va_arg (ap, uint32_t), 10u, 0, 0, width, prec, left, zero);
          break;
        case 'x':
        case 'X':
          out_num (o, va_arg (ap, uint32_t), 16u, *f == 'X', 0, width, prec,
                   left, zero);
          break;
        case 'o':
          out_num (o, va_arg (ap, uint32_t), 8u, 0, 0, width, prec, left, zero);
          break;
        case 'p':
          out_c (o, '0');
          out_c (o, 'x');
          out_num (o, (uint32_t)(uintptr_t)va_arg (ap, void*), 16u, 0, 0, 8, -1,
                   0, 1);
          break;
        case 'c':
          if (!left)
            out_pad (o, width - 1, ' ');
          out_c (o, (char)va_arg (ap, int));
          if (left)
            out_pad (o, width - 1, ' ');
          break;
        case 's':
          {
            const char* s = va_arg (ap, const char*);
            if (!s)
              s = "(null)";
            int len = 0;
            while (s[len] && (prec < 0 || len < prec))
              len++;
            if (!left)
              out_pad (o, width - len, ' ');
            for (int i = 0; i < len; ++i)
              out_c (o, s[i]);
            if (left)
              out_pad (o, width - len, ' ');
            break;
          }
        case 'f':
        case 'F':
          out_float (o, (float)va_arg (ap, double), width, prec, left, zero);
          break;
        case '%':
          out_c (o, '%');
          break;
        case '\0':
          --f; /* a lone '%' at the end */
          break;
        default: /* unknown: print it as it is */
          out_c (o, '%');
          out_c (o, *f);
          break;
        }
    }
  return (int)o->n;
}

int
vsnprintf (char* buf, size_t size, const char* fmt, va_list ap)
{
  out_t o;
  o.buf  = buf;
  o.size = size;
  o.n    = 0u;
  o.cn   = 0u;
  int n  = format (&o, fmt, ap);
  if (size)
    buf[(o.n < size) ? o.n : size - 1u] = '\0';
  return n;
}

int
snprintf (char* buf, size_t size, const char* fmt, ...)
{
  va_list ap;
  va_start (ap, fmt);
  int n = vsnprintf (buf, size, fmt, ap);
  va_end (ap);
  return n;
}

int
vprintf (const char* fmt, va_list ap)
{
  out_t o;
  o.buf  = 0;
  o.size = 0u;
  o.n    = 0u;
  o.cn   = 0u;
  int n  = format (&o, fmt, ap);
  out_flush (&o);
  return n;
}

int
printf (const char* fmt, ...)
{
  va_list ap;
  va_start (ap, fmt);
  int n = vprintf (fmt, ap);
  va_end (ap);
  return n;
}

int
puts (const char* s)
{
  __unix_sys->puts (s);
  __unix_sys->puts ("\n");
  return 1;
}

int
putchar (int c)
{
  char b[2] = { (char)c, '\0' };
  __unix_sys->puts (b);
  return (unsigned char)c;
}
