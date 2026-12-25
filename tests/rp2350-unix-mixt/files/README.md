---
title: "Files, pipes and redirection from an app (`files`)"
subtitle: "open, read, write, lseek, pipe, unlink, madvise on both ISAs"
date: "25 December 2026"
---

# `files`

| Command | What it does | Exit code |
|---|---|---|
| `files` | checks `open`, `read`, `write`, `lseek`, append, `unlink`, `pipe`, `errno`, buffers in the window and `madvise` | how many checks failed |
| `files gen N` | writes N numbered lines to descriptor 1 | 0 |
| `files upper` | copies descriptor 0 to 1 in upper case | 0 |
| `files sum` | reads descriptor 0 to its end, prints lines, bytes and a sum | the number of lines |
| `files puts`, `wfile`, `open` | gives the OS a pointer it may not use | ended: -11, a guest -9 or -99 |

Example, a native app into a guest and back:

```text
exec files-arm.elf gen 300 > T.TXT
cat T.TXT | files-riscv.elf upper | files-arm.elf sum
```

Build: `make -C tests/rp2350-unix-mixt/files` (both ISAs). It also builds on Linux, where
the checks that need this OS are left out.
