/*
 * files.c - files, pipes and redirection from an app (open, read, write,
 *           lseek, pipe, madvise), and bad pointers given to the OS.
 *
 *   files            checks of files and pipes; exit: how many failed
 *   files gen N      writes N numbered lines to descriptor 1 (printf)
 *   files sum        reads descriptor 0 to its end: lines, bytes, a sum
 *   files upper      copies 0 to 1 in upper case (getchar, putchar)
 *   files puts|wfile|open   gives the OS a pointer it may not use (ends)
 */
#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "../../rp2350-unix-lite/libunix/unix.h"
#endif

UNIX_APP_NEEDS (.stack = 6144);

static int s_fail, s_n;

static void
ck (int ok, const char* what)
{
  s_n++;
  if (!ok)
    {
      s_fail++;
      printf ("  FAIL %s (errno %d)\n", what, errno);
    }
}

static unsigned char
pat (unsigned i)
{
  return (unsigned char)(i * 7u + (i >> 8) * 13u + 3u);
}

static unsigned char s_buf[1500];

static void
files (void)
{
  const char* nm = "FILES.TMP";
  (void)unlink (nm);
  ck (open (nm, O_RDONLY) == -1 && errno == ENOENT, "open of no file: ENOENT");
  int f = open (nm, O_RDWR | O_CREAT | O_TRUNC, 0644);
  ck (f >= 3, "open O_CREAT");
  /* 12,000 bytes in pieces of 1 .. 1500, over cluster and sector ends. */
  unsigned at = 0u, k = 1u, bad = 0u;
  while (at < 12000u)
    {
      unsigned n = k > 12000u - at ? 12000u - at : k;
      for (unsigned i = 0u; i < n; ++i)
        s_buf[i] = pat (at + i);
      bad += write (f, s_buf, n) != (int)n;
      at += n;
      k = k * 2u + 1u > 1500u ? 3u : k * 2u + 1u;
    }
  ck (bad == 0u, "12,000 bytes written in pieces");
  ck (lseek (f, 0, SEEK_CUR) == 12000 && lseek (f, 0, SEEK_END) == 12000, "position and size");
  ck (lseek (f, 0, SEEK_SET) == 0, "lseek to the start");
  unsigned got = 0u;
  int      n;
  while ((n = read (f, s_buf, 1111u)) > 0)
    {
      for (int i = 0; i < n; ++i)
        bad += s_buf[i] != pat (got + (unsigned)i);
      got += (unsigned)n;
    }
  ck (n == 0 && got == 12000u && bad == 0u, "all read back, then the end");
  /* In the middle, over a sector's end. */
  ck (lseek (f, 5119, SEEK_SET) == 5119 && write (f, "XYZ", 3) == 3, "write in the middle");
  ck (lseek (f, -4, SEEK_CUR) == 5118 && read (f, s_buf, 5) == 5 && s_buf[0] == pat (5118u)
          && memcmp (s_buf + 1, "XYZ", 3) == 0 && s_buf[4] == pat (5122u),
      "read around it");
  /* Past the end: zeros. */
  ck (lseek (f, 700, SEEK_END) == 12700 && write (f, "end", 3) == 3, "write past the end");
  ck (lseek (f, 11999, SEEK_SET) == 11999 && read (f, s_buf, 704) == 704, "read over the gap");
  bad = s_buf[0] != pat (11999u) || memcmp (s_buf + 701, "end", 3) != 0;
  for (unsigned i = 1u; i < 701u; ++i)
    bad += s_buf[i] != 0u;
  ck (bad == 0u, "the gap is zeros");
  ck (close (f) == 0 && read (f, s_buf, 1) == -1 && errno == EBADF, "close; then EBADF");
  /* Append. */
  f = open (nm, O_WRONLY | O_APPEND);
  ck (f >= 3 && write (f, "+", 1) == 1 && read (f, s_buf, 1) == -1, "append; no read of O_WRONLY");
  close (f);
  f = open (nm, O_RDONLY);
  ck (f >= 3 && lseek (f, -4, SEEK_END) == 12700 && read (f, s_buf, 9) == 4
          && memcmp (s_buf, "end+", 4) == 0,
      "the appended byte is at the end");
#ifndef __linux__
  ck (sys_fsize (f) == 12704 && !isatty (f), "its size");
  ck (open (nm, O_WRONLY) == -1 && errno == EBUSY, "no writer while it is read: EBUSY");
  int g = open (nm, O_RDONLY);
  ck (g >= 3 && g != f && read (g, s_buf, 2) == 2 && s_buf[0] == pat (0u), "a second reader");
  close (g);
  ck (unlink (nm) == -1 && errno == EBUSY, "unlink of an open file: EBUSY");
  /* All descriptors. */
  int fd[8], c = 0;
  while (c < 8 && (fd[c] = open (nm, O_RDONLY)) >= 0)
    c++;
  ck (c == 4 && errno == EMFILE, "8 descriptors, then EMFILE");
  while (c > 0)
    close (fd[--c]);
  /* A buffer in the window (from the swap): the OS copies through a page. */
  unsigned char* v = (unsigned char*)sys_vmalloc (8192u);
  ck (v != 0 && lseek (f, 0, SEEK_SET) == 0 && read (f, v + 100, 5000) == 5000, "read into the window");
  bad = 0u;
  for (unsigned i = 0u; v != 0 && i < 5000u; i += 37u)
    bad += v[100u + i] != pat (i);
  ck (bad == 0u, "its bytes");
  if (v != 0)
    {
      ck (madvise (v, 8192u, MADV_DONTNEED) == 0 && v[100] == 0u && v[5000] == 0u,
          "madvise DONTNEED: zeros again");
      ck (madvise (v, 8192u, MADV_WILLNEED) == 0, "madvise WILLNEED");
      sys_vfree (v);
    }
  ck (madvise ((void*)0x20000000u, 4096u, MADV_DONTNEED) == -1 && errno == EINVAL,
      "madvise of memory that is not its own: EINVAL");
#endif
  close (f);
  ck (unlink (nm) == 0 && open (nm, O_RDONLY) == -1, "unlink");
}

static int s_pipe[2];

static int
writer (void* arg)
{
  (void)arg;
  /* 5,000 bytes: more than the pipe holds, so it has to wait. */
  unsigned bad = 0u;
  for (unsigned at = 0u; at < 5000u; at += 250u)
    {
      unsigned char b[250];
      for (unsigned i = 0u; i < 250u; ++i)
        b[i] = pat (at + i);
      bad += write (s_pipe[1], b, 250u) != 250;
    }
  close (s_pipe[1]);
  return (int)bad;
}

static void
pipes (void)
{
  ck (pipe (s_pipe) == 0, "pipe");
  ck (write (s_pipe[1], "hello", 5) == 5 && read (s_pipe[0], s_buf, 100) == 5
          && memcmp (s_buf, "hello", 5) == 0,
      "through the pipe");
  ck (lseek (s_pipe[0], 0, SEEK_CUR) == -1 && errno == ESPIPE, "no lseek: ESPIPE");
  int t = sys_thread_create (writer, 0);
  if (t >= 0) /* a guest has one thread */
    {
      unsigned got = 0u, bad = 0u;
      int      n;
      while ((n = read (s_pipe[0], s_buf, 333u)) > 0)
        {
          for (int i = 0; i < n; ++i)
            bad += s_buf[i] != pat (got + (unsigned)i);
          got += (unsigned)n;
        }
      ck (sys_thread_join (t) == 0 && got == 5000u && bad == 0u,
          "5,000 bytes from a second thread, in order, then the end");
    }
  else
    {
      close (s_pipe[1]);
      ck (read (s_pipe[0], s_buf, 1) == 0, "no writer left: the end");
    }
  close (s_pipe[0]);
#ifndef __linux__
  ck (pipe (s_pipe) == 0 && close (s_pipe[0]) == 0 && write (s_pipe[1], "x", 1) == -1
          && errno == EPIPE,
      "no reader left: EPIPE");
  close (s_pipe[1]);
#endif
}

int
main (int argc, char** argv)
{
  const char* how = argc > 1 ? argv[1] : "";
  if (strcmp (how, "gen") == 0)
    {
      int n = argc > 2 ? atoi (argv[2]) : 10;
      for (int i = 0; i < n; ++i)
        printf ("line %d of the text\n", i);
      return 0;
    }
  if (strcmp (how, "sum") == 0)
    {
      unsigned lines = 0u, bytes = 0u, sum = 0u;
      int      n;
      while ((n = read (0, s_buf, sizeof s_buf)) > 0)
        for (int i = 0; i < n; ++i)
          {
            bytes++;
            lines += s_buf[i] == '\n';
            sum = sum * 31u + s_buf[i];
          }
      printf ("%u lines, %u bytes, sum %x\n", lines, bytes, sum);
      return (int)(lines & 0x7fffffffu);
    }
  if (strcmp (how, "upper") == 0)
    {
      int c;
      while ((c = getchar ()) != EOF)
        putchar (c >= 'a' && c <= 'z' ? c - 32 : c);
      return 0;
    }
#ifndef __linux__
  char* volatile wild = (char*)0x68000000u; /* nothing is mapped there */
  if (strcmp (how, "puts") == 0)
    printf ("%d\n", puts (wild));
  else if (strcmp (how, "wfile") == 0)
    (void)sys_write_file ("BAD.TMP", wild, 100u);
  else if (strcmp (how, "open") == 0)
    (void)open ((char*)0x50000000u, O_RDONLY);
  else if (strcmp (how, "kputs") == 0) /* the OS's memory (the guests' mailbox): -u only */
    printf ("%d\n", puts ((char*)0x2007F000u));
  else if (strcmp (how, "kwfile") == 0)
    (void)sys_write_file ("BAD.TMP", (char*)0x2007F000u, 100u);
  if (how[0])
    return 77; /* it should not get here */
#endif
  files ();
  pipes ();
  printf ("files: %d checks, %d failed\n", s_n, s_fail);
  return s_fail;
}
