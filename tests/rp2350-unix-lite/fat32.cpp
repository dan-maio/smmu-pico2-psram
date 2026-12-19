/*
 * fat32.cpp - Minimal bare-metal FAT32 filesystem driver on MBR Partition 1.
 *
 * Every SD sector transfer acquires tlb_port_lock() (RP2350 SIO spinlock 31)
 * so Core 0 FAT32 filesystem operations and Core 1 libtlb_smmu.a microSD swap
 * transfers share SPI1 cleanly with zero bus contention or corruption.
 */

#include "fat32.h"

#include <tlb_smmu/backend.h>
#include <tlb_smmu/port.h>

#include <cctype>
#include <cstdio>
#include <cstring>

namespace
{
  constexpr uint32_t kEocMark = 0x0FFFFFF8u;

  inline uint16_t
  le16 (const uint8_t* p)
  {
    return static_cast<uint16_t> (p[0]) | (static_cast<uint16_t> (p[1]) << 8);
  }

  inline uint32_t
  le32 (const uint8_t* p)
  {
    return static_cast<uint32_t> (p[0]) | (static_cast<uint32_t> (p[1]) << 8)
           | (static_cast<uint32_t> (p[2]) << 16)
           | (static_cast<uint32_t> (p[3]) << 24);
  }

  inline void
  put_le16 (uint8_t* p, uint16_t v)
  {
    p[0] = static_cast<uint8_t> (v & 0xFFu);
    p[1] = static_cast<uint8_t> (v >> 8);
  }

  inline void
  put_le32 (uint8_t* p, uint32_t v)
  {
    p[0] = static_cast<uint8_t> (v & 0xFFu);
    p[1] = static_cast<uint8_t> ((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t> ((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t> (v >> 24);
  }

  /* SPI1-safe sector read/write serialized under tlb_port_lock(). */
  int
  sd_read_locked (uint32_t lba, uint32_t count, void* dst)
  {
    uint32_t s = tlb_port_lock ();
    int      r = tlb_sd_read_sectors (lba, count, dst);
    if (r != 0)
      r = tlb_sd_read_sectors (lba, count, dst);
    tlb_port_unlock (s);
    return r;
  }

  int
  sd_write_locked (uint32_t lba, uint32_t count, const void* src)
  {
    uint32_t s = tlb_port_lock ();
    int      r = tlb_sd_write_sectors (lba, count, src);
    if (r != 0)
      r = tlb_sd_write_sectors (lba, count, src);
    tlb_port_unlock (s);
    return r;
  }

  inline uint32_t
  clus_to_lba (const fat32_vol_t* v, uint32_t clus)
  {
    return v->data_lba + (clus - 2u) * v->secs_per_clus;
  }

  int
  fat_get (const fat32_vol_t* v, uint32_t clus, uint32_t* next_out)
  {
    uint8_t  sec[512];
    uint32_t fat_sec = v->fat_lba + (clus / 128u);
    uint32_t fat_off = (clus % 128u) * 4u;
    if (sd_read_locked (fat_sec, 1u, sec) != 0)
      return -1;
    *next_out = le32 (sec + fat_off) & 0x0FFFFFFFu;
    return 0;
  }

  int
  fat_set (const fat32_vol_t* v, uint32_t clus, uint32_t val)
  {
    uint8_t  sec[512];
    uint32_t rel_sec = clus / 128u;
    uint32_t fat_off = (clus % 128u) * 4u;
    if (sd_read_locked (v->fat_lba + rel_sec, 1u, sec) != 0)
      return -1;
    uint32_t cur = le32 (sec + fat_off);
    put_le32 (sec + fat_off, (cur & 0xF0000000u) | (val & 0x0FFFFFFFu));
    for (uint8_t f = 0u; f < v->num_fats; ++f)
      {
        uint32_t lba = v->fat_lba + static_cast<uint32_t> (f) * v->secs_per_fat
                       + rel_sec;
        if (sd_write_locked (lba, 1u, sec) != 0)
          return -2;
      }
    return 0;
  }

  void
  fat_free_chain (const fat32_vol_t* v, uint32_t start_clus)
  {
    uint32_t c = start_clus;
    while (c >= 2u && c < kEocMark)
      {
        uint32_t next = 0u;
        if (fat_get (v, c, &next) != 0)
          break;
        (void)fat_set (v, c, 0u);
        c = next;
      }
  }

  int
  fat_alloc_clus (const fat32_vol_t* v, uint32_t hint, uint32_t* out_clus)
  {
    uint8_t  sec[512];
    uint32_t start_sec = (hint >= 2u ? hint : 2u) / 128u;
    uint32_t max_secs  = v->secs_per_fat;
    /* Scan first 256 FAT sectors (32,768 clusters = 512+ MB) for a free slot. */
    if (max_secs > 256u)
      max_secs = 256u;

    for (uint32_t s_off = 0u; s_off < max_secs; ++s_off)
      {
        uint32_t rel = (start_sec + s_off) % max_secs;
        if (sd_read_locked (v->fat_lba + rel, 1u, sec) != 0)
          return -1;
        for (uint32_t i = 0u; i < 128u; ++i)
          {
            uint32_t c = rel * 128u + i;
            if (c < 2u || c >= v->total_clus + 2u)
              continue;
            if ((le32 (sec + i * 4u) & 0x0FFFFFFFu) == 0u)
              {
                if (fat_set (v, c, 0x0FFFFFFFu) != 0)
                  return -2;
                *out_clus = c;
                return 0;
              }
          }
      }
    return -3;
  }

  void
  format_83_pretty (const uint8_t raw[11], char out[13])
  {
    int pos = 0;
    int end = 7;
    while (end >= 0 && raw[end] == ' ')
      end--;
    for (int i = 0; i <= end; ++i)
      out[pos++] = static_cast<char> (raw[i]);

    int eend = 10;
    while (eend >= 8 && raw[eend] == ' ')
      eend--;
    if (eend >= 8)
      {
        out[pos++] = '.';
        for (int i = 8; i <= eend; ++i)
          out[pos++] = static_cast<char> (raw[i]);
      }
    out[pos] = '\0';
  }

  /* Long file names (VFAT): up to FAT32_NAME_MAX - 1 characters, ASCII.
   * A long name is stored in LFN entries (13 characters each) right
   * before its 8.3 entry, the last part first. */
  constexpr unsigned kLfnChars = 13u;
  constexpr unsigned kLfnMax   = (FAT32_NAME_MAX - 1u + kLfnChars - 1u) / kLfnChars;
  /* Where the 13 characters of an LFN entry are. */
  constexpr uint8_t kLfnOff[kLfnChars] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

  struct dir_pos
  {
    uint32_t lba;
    uint32_t idx; /* 0..15 */
  };

  /* A file's directory entries: its 8.3 entry and its LFN entries. */
  struct dir_hit
  {
    dir_pos  sfn;
    dir_pos  lfn[kLfnMax];
    unsigned nlfn;
    uint8_t  e[32];
    char     name[FAT32_NAME_MAX]; /* the long name, else the 8.3 one */
  };

  uint8_t
  lfn_checksum (const uint8_t* sfn)
  {
    uint8_t sum = 0u;
    for (unsigned i = 0u; i < 11u; ++i)
      sum = static_cast<uint8_t> (((sum & 1u) << 7) + (sum >> 1) + sfn[i]);
    return sum;
  }

  bool
  name_eq (const char* a, const char* b)
  {
    for (; *a && *b; ++a, ++b)
      if (std::toupper (static_cast<unsigned char> (*a))
          != std::toupper (static_cast<unsigned char> (*b)))
        return false;
    return *a == *b;
  }

  /* Calls fn (hit) for each file and folder of the root directory (not
   * the volume label); fn returns true to stop. 1: stopped, 0: the end,
   * < 0: a read error. */
  template <class F>
  int
  dir_walk (const fat32_vol_t* v, F fn)
  {
    uint8_t  sec[512];
    uint32_t clus = v->root_clus;
    dir_hit  h{};
    unsigned want = 0u; /* the LFN part expected next, 0: none */
    uint8_t  sum  = 0u;
    bool     lok  = false;
    while (clus >= 2u && clus < kEocMark)
      {
        const uint32_t base = clus_to_lba (v, clus);
        for (uint32_t s = 0u; s < v->secs_per_clus; ++s)
          {
            if (sd_read_locked (base + s, 1u, sec) != 0)
              return -1;
            for (uint32_t i = 0u; i < 16u; ++i)
              {
                const uint8_t* e = sec + i * 32u;
                if (e[0] == 0x00u)
                  return 0;
                if (e[0] == 0xE5u)
                  {
                    want = 0u;
                    continue;
                  }
                if ((e[11] & 0x3Fu) == 0x0Fu) /* an LFN part */
                  {
                    const unsigned n = e[0] & 0x1Fu;
                    if (e[0] & 0x40u)
                      {
                        want   = n;
                        sum    = e[13];
                        h.nlfn = 0u;
                        lok    = n >= 1u && n <= kLfnMax;
                        if (lok)
                          std::memset (h.name, 0, sizeof h.name);
                      }
                    if (want == 0u || n != want || e[13] != sum)
                      {
                        want = 0u;
                        continue;
                      }
                    if (lok)
                      {
                        h.lfn[h.nlfn++] = { base + s, i };
                        for (unsigned k = 0u; k < kLfnChars; ++k)
                          {
                            const unsigned at = (n - 1u) * kLfnChars + k;
                            const uint16_t c  = le16 (e + kLfnOff[k]);
                            if (at < FAT32_NAME_MAX - 1u && c != 0u && c != 0xFFFFu)
                              h.name[at] = (c < 0x80u) ? static_cast<char> (c) : '?';
                          }
                      }
                    want--;
                    if (want == 0u)
                      want = 0x100u; /* all parts: the 8.3 entry comes next */
                    continue;
                  }
                if (e[11] & 0x08u) /* the volume label */
                  {
                    want = 0u;
                    continue;
                  }
                const bool has_lfn = want == 0x100u && lok && sum == lfn_checksum (e);
                want               = 0u;
                if (!has_lfn)
                  {
                    h.nlfn = 0u;
                    format_83_pretty (e, h.name);
                  }
                h.sfn = { base + s, i };
                std::memcpy (h.e, e, 32u);
                if (fn (static_cast<const dir_hit&> (h)))
                  return 1;
              }
          }
        uint32_t next = 0u;
        if (fat_get (v, clus, &next) != 0)
          return -2;
        clus = next;
      }
    return 0;
  }

  /* A name as given to the API, as a file name: without leading '/'; an
   * 11-character name without a dot is the padded 8.3 form apps pass to
   * sys_write_file / sys_read_file ("HELLO   LOG": HELLO.LOG). */
  const char*
  norm_name (const char* name, char out[FAT32_NAME_MAX])
  {
    while (*name == '/')
      name++;
    if (std::strlen (name) != 11u || std::strchr (name, '.') != nullptr)
      return name;
    uint8_t raw[11];
    for (unsigned i = 0u; i < 11u; ++i)
      raw[i] = static_cast<uint8_t> (std::toupper (static_cast<unsigned char> (name[i])));
    format_83_pretty (raw, out);
    return out;
  }

  /* The root entry of `name` (its long or its 8.3 name, any case). 1:
   * found (*out filled), 0: not found, < 0: an error. */
  int
  find_name (const fat32_vol_t* v, const char* name, dir_hit* out)
  {
    char nb[FAT32_NAME_MAX];
    name = norm_name (name, nb);
    char sn[13];
    return dir_walk (v, [&] (const dir_hit& h) {
      format_83_pretty (h.e, sn);
      if (!name_eq (h.name, name) && !name_eq (sn, name))
        return false;
      *out = h;
      return true;
    });
  }

  /* `need` consecutive free entries of the root directory, in order. 0:
   * found, -3: not enough room (the directory is not extended). */
  int
  find_free_run (const fat32_vol_t* v, unsigned need, dir_pos* run)
  {
    uint8_t  sec[512];
    uint32_t clus = v->root_clus;
    unsigned got  = 0u;
    bool     end  = false; /* past the end marker: all free */
    while (clus >= 2u && clus < kEocMark)
      {
        const uint32_t base = clus_to_lba (v, clus);
        for (uint32_t s = 0u; s < v->secs_per_clus; ++s)
          {
            if (!end && sd_read_locked (base + s, 1u, sec) != 0)
              return -1;
            for (uint32_t i = 0u; i < 16u; ++i)
              {
                const uint8_t c = sec[i * 32u];
                end             = end || c == 0x00u;
                if (end || c == 0xE5u)
                  {
                    run[got++] = { base + s, i };
                    if (got == need)
                      return 0;
                  }
                else
                  got = 0u;
              }
          }
        uint32_t next = 0u;
        if (fat_get (v, clus, &next) != 0)
          return -2;
        clus = next;
      }
    return -3;
  }

  /* Writes one 32-byte directory entry at p. */
  int
  dir_put (dir_pos p, const uint8_t* e)
  {
    uint8_t sec[512];
    if (sd_read_locked (p.lba, 1u, sec) != 0)
      return -1;
    std::memcpy (sec + p.idx * 32u, e, 32u);
    return sd_write_locked (p.lba, 1u, sec) == 0 ? 0 : -1;
  }

  /* Marks one directory entry deleted. */
  int
  dir_delete (dir_pos p)
  {
    uint8_t sec[512];
    if (sd_read_locked (p.lba, 1u, sec) != 0)
      return -1;
    sec[p.idx * 32u] = 0xE5u;
    return sd_write_locked (p.lba, 1u, sec) == 0 ? 0 : -1;
  }

  /* Whether `name` is its own 8.3 name: 1-8 characters, maybe a dot and
   * 1-3 more, upper case, no character 8.3 refuses. Then no LFN. */
  bool
  is_plain_83 (const char* name)
  {
    const char* dot = std::strchr (name, '.');
    const size_t n  = std::strlen (name);
    const size_t b  = dot ? static_cast<size_t> (dot - name) : n;
    if (b == 0u || b > 8u || (dot && (n - b - 1u == 0u || n - b - 1u > 3u)))
      return false;
    for (const char* c = name; *c; ++c)
      {
        if (c == dot)
          continue;
        const unsigned char u = static_cast<unsigned char> (*c);
        if (u < 0x21u || u >= 0x7Fu || std::islower (u) || std::strchr ("\"*+,./:;<=>?[\\]|", u))
          return false;
      }
    return true;
  }

  /* A unique 8.3 name for the long name `name`: BASE~N.EXT (N 1..999). */
  int
  make_short (const fat32_vol_t* v, const char* name, uint8_t out11[11])
  {
    std::memset (out11, ' ', 11u);
    const char* dot = std::strrchr (name, '.');
    char        base[9];
    unsigned    nb = 0u;
    for (const char* c = name; *c && c != dot && nb < 8u; ++c)
      {
        const unsigned char u = static_cast<unsigned char> (std::toupper (static_cast<unsigned char> (*c)));
        if (std::isalnum (u) || u == '-' || u == '_')
          base[nb++] = static_cast<char> (u);
      }
    if (nb == 0u)
      base[nb++] = '_';
    unsigned ne = 0u;
    for (const char* c = dot ? dot + 1 : ""; *c && ne < 3u; ++c)
      {
        const unsigned char u = static_cast<unsigned char> (std::toupper (static_cast<unsigned char> (*c)));
        if (std::isalnum (u) || u == '-' || u == '_')
          out11[8u + ne++] = u;
      }
    for (unsigned n = 1u; n <= 999u; ++n)
      {
        char tail[6];
        const int tl = std::snprintf (tail, sizeof tail, "~%u", n);
        const unsigned keep = (nb + static_cast<unsigned> (tl) > 8u) ? 8u - static_cast<unsigned> (tl) : nb;
        std::memset (out11, ' ', 8u);
        std::memcpy (out11, base, keep);
        std::memcpy (out11 + keep, tail, static_cast<size_t> (tl));
        bool used = false;
        const int r = dir_walk (v, [&] (const dir_hit& h) {
          used = std::memcmp (h.e, out11, 11u) == 0;
          return used;
        });
        if (r < 0)
          return r;
        if (!used)
          return 0;
      }
    return -4;
  }
} // namespace

extern "C"
{
  void
  fat32_to_83 (const char* human, char out11[11])
  {
    std::memset (out11, ' ', 11u);
    if (!human)
      return;
    /* If already 11-char 8.3 padded (no dot, length == 11), copy uppercased. */
    if (std::strlen (human) == 11u && std::strchr (human, '.') == nullptr
        && human[0] != '/')
      {
        for (int i = 0; i < 11; ++i)
          out11[i] = static_cast<char> (
              std::toupper (static_cast<unsigned char> (human[i])));
        return;
      }
    while (*human == '/')
      human++;
    int pos = 0;
    while (*human && *human != '.' && pos < 8)
      out11[pos++] = static_cast<char> (
          std::toupper (static_cast<unsigned char> (*human++)));
    const char* dot = std::strchr (human, '.');
    if (dot)
      {
        dot++;
        pos = 8;
        while (*dot && pos < 11)
          out11[pos++] = static_cast<char> (
              std::toupper (static_cast<unsigned char> (*dot++)));
      }
  }

  int
  fat32_mount (fat32_vol_t* vol)
  {
    if (!vol)
      return -1;
    std::memset (vol, 0, sizeof (*vol));

    uint8_t mbr[512];
    if (sd_read_locked (0u, 1u, mbr) != 0)
      return -2;
    if (mbr[510] != 0x55u || mbr[511] != 0xAAu)
      return -3;

    uint32_t p_lba  = 0u;
    uint32_t p_secs = 0u;
    for (unsigned i = 0u; i < 4u; ++i)
      {
        const uint8_t* e = mbr + 446u + i * 16u;
        if (e[4] == 0x0Bu || e[4] == 0x0Cu)
          {
            p_lba  = le32 (e + 8);
            p_secs = le32 (e + 12);
            break;
          }
      }
    if (p_lba == 0u || p_secs == 0u)
      return -4;

    uint8_t bpb[512];
    if (sd_read_locked (p_lba, 1u, bpb) != 0)
      return -5;
    if (bpb[510] != 0x55u || bpb[511] != 0xAAu)
      return -6;
    if (le16 (bpb + 11) != 512u)
      return -7;

    uint16_t rsvd  = le16 (bpb + 14);
    uint8_t  nfats = bpb[16];
    uint32_t fsz   = le32 (bpb + 36);
    uint32_t rclus = le32 (bpb + 44);
    uint8_t  spc   = bpb[13];
    if (nfats == 0u || fsz == 0u || spc == 0u || rclus < 2u)
      return -8;

    vol->part_lba      = p_lba;
    vol->part_sectors  = p_secs;
    vol->fat_lba       = p_lba + rsvd;
    vol->secs_per_fat  = fsz;
    vol->num_fats      = nfats;
    vol->secs_per_clus = spc;
    vol->root_clus     = rclus;
    vol->data_lba      = vol->fat_lba + static_cast<uint32_t> (nfats) * fsz;
    vol->total_clus    = (p_secs - (vol->data_lba - p_lba)) / spc;
    vol->mounted       = 1u;
    return 0;
  }

  int
  fat32_list_root (const fat32_vol_t* vol, fat32_list_cb_t cb, void* ctx)
  {
    if (!vol || !vol->mounted || !cb)
      return -1;
    int count = 0;
    int r     = dir_walk (vol, [&] (const dir_hit& h) {
      fat32_dirent_info_t info;
      std::memcpy (info.name, h.name, sizeof info.name);
      info.attr       = h.e[11];
      info.first_clus = (static_cast<uint32_t> (le16 (h.e + 20)) << 16) | le16 (h.e + 26);
      info.size       = le32 (h.e + 28);
      cb (&info, ctx);
      count++;
      return false;
    });
    return r < 0 ? -2 : count;
  }

  int
  fat32_file_open (const fat32_vol_t* vol, const char* name, fat32_file_t* out)
  {
    if (!vol || !vol->mounted || !name || !out)
      return -1;
    dir_hit h;
    if (find_name (vol, name, &h) <= 0)
      return -2;
    const uint8_t* entry = h.e;
    out->vol           = vol;
    out->size          = le32 (entry + 28);
    out->first_clus    = (static_cast<uint32_t> (le16 (entry + 20)) << 16)
                         | le16 (entry + 26);
    out->cluster_bytes = vol->secs_per_clus * 512u;
    out->secs_per_clus = vol->secs_per_clus;
    out->cache_lba     = 0u;
    out->cache_valid   = false;
    return 0;
  }

  int
  fat32_file_chain (fat32_file_t* f, uint32_t* map, uint32_t cap, uint32_t* count)
  {
    if (!f || !f->vol || !map || !count)
      return -1;
    const uint32_t n = f->size == 0u
                           ? 0u
                           : (f->size + f->cluster_bytes - 1u) / f->cluster_bytes;
    *count = n;
    if (n > cap)
      return -5;
    uint8_t  fatsec[512];
    uint32_t fat_lba = 0xFFFFFFFFu;
    uint32_t clus    = f->first_clus;
    for (uint32_t i = 0u; i < n; ++i)
      {
        if (clus < 2u || clus >= kEocMark)
          return -4;
        map[i] = clus;
        if (i + 1u == n)
          break;
        const uint32_t lba = f->vol->fat_lba + clus / 128u;
        if (lba != fat_lba)
          {
            if (sd_read_locked (lba, 1u, fatsec) != 0)
              return -4;
            fat_lba = lba;
          }
        const uint32_t next = le32 (fatsec + (clus % 128u) * 4u) & 0x0FFFFFFFu;
        if (next >= kEocMark)
          return -4;
        clus = next;
      }
    return 0;
  }

  int
  fat32_file_read_at (fat32_file_t* f, const uint32_t* map, uint32_t count,
                      uint32_t offset, void* dst, uint32_t len)
  {
    if (!f || !f->vol || !map || (!dst && len))
      return -1;
    if (offset > f->size || len > f->size - offset)
      return -2;
    uint8_t* out = static_cast<uint8_t*> (dst);
    uint32_t rem = len;
    uint32_t off = offset;
    while (rem > 0u)
      {
        const uint32_t ci = off / f->cluster_bytes;
        if (ci >= count)
          return -3;
        const uint32_t in_clus = off % f->cluster_bytes;
        const uint32_t sec_in  = in_clus / 512u;
        const uint32_t in_sec  = in_clus % 512u;
        const uint32_t lba =
            clus_to_lba (f->vol, map[ci]) + sec_in;
        if (in_sec == 0u && rem >= 512u)
          {
            uint32_t nsec = rem / 512u;
            const uint32_t in_clus_secs = f->secs_per_clus - sec_in;
            if (nsec > in_clus_secs)
              nsec = in_clus_secs;
            if (sd_read_locked (lba, nsec, out) != 0)
              return -3;
            f->cache_valid = false;
            const uint32_t n = nsec * 512u;
            out += n;
            off += n;
            rem -= n;
            continue;
          }
        if (!f->cache_valid || f->cache_lba != lba)
          {
            if (sd_read_locked (lba, 1u, f->cache) != 0)
              return -3;
            f->cache_lba   = lba;
            f->cache_valid = true;
          }
        uint32_t n = 512u - in_sec;
        if (n > rem)
          n = rem;
        std::memcpy (out, f->cache + in_sec, n);
        out += n;
        off += n;
        rem -= n;
      }
    return 0;
  }

  int
  fat32_read_file (const fat32_vol_t* vol, const char* name, void* dst,
                   uint32_t max_len, uint32_t* out_len)
  {
    if (!vol || !vol->mounted || !name || !dst)
      return -1;
    dir_hit h;
    if (find_name (vol, name, &h) <= 0)
      return -2;
    const uint8_t* entry = h.e;

    uint32_t fsize = le32 (entry + 28);
    uint32_t clus  = (static_cast<uint32_t> (le16 (entry + 20)) << 16)
                     | le16 (entry + 26);
    uint32_t to_read = (fsize < max_len) ? fsize : max_len;
    uint32_t rem     = to_read;
    uint8_t* out     = static_cast<uint8_t*> (dst);
    uint8_t  sec[512];

    while (rem > 0u && clus >= 2u && clus < kEocMark)
      {
        uint32_t base = clus_to_lba (vol, clus);
        for (uint32_t s = 0u; s < vol->secs_per_clus && rem > 0u; ++s)
          {
            if (sd_read_locked (base + s, 1u, sec) != 0)
              return -3;
            uint32_t chunk = (rem < 512u) ? rem : 512u;
            std::memcpy (out, sec, chunk);
            out += chunk;
            rem -= chunk;
          }
        if (rem > 0u)
          {
            uint32_t next = 0u;
            if (fat_get (vol, clus, &next) != 0)
              return -4;
            clus = next;
          }
      }
    if (out_len)
      *out_len = to_read - rem;
    return 0;
  }

  int
  fat32_read_chunks (const fat32_vol_t* vol, const char* name, fat32_chunk_cb_t cb,
                     void* ctx, uint32_t* out_len)
  {
    if (out_len)
      *out_len = 0u;
    if (!vol || !vol->mounted || !name || !cb)
      return -1;
    dir_hit h;
    if (find_name (vol, name, &h) <= 0)
      return -2;
    const uint8_t* entry = h.e;
    uint32_t       rem   = le32 (entry + 28);
    uint32_t       clus  = (static_cast<uint32_t> (le16 (entry + 20)) << 16)
                    | le16 (entry + 26);
    uint32_t       done  = 0u;
    uint8_t        sec[512];
    while (rem > 0u && clus >= 2u && clus < kEocMark)
      {
        const uint32_t base = clus_to_lba (vol, clus);
        for (uint32_t s = 0u; s < vol->secs_per_clus && rem > 0u; ++s)
          {
            if (sd_read_locked (base + s, 1u, sec) != 0)
              return -3;
            const uint32_t chunk = (rem < 512u) ? rem : 512u;
            const int      r     = cb (sec, chunk, ctx);
            rem -= chunk;
            done += chunk;
            if (out_len)
              *out_len = done;
            if (r != 0)
              return r;
          }
        if (rem > 0u)
          {
            uint32_t next = 0u;
            if (fat_get (vol, clus, &next) != 0)
              return -4;
            clus = next;
          }
      }
    return 0;
  }

  int
  fat32_write_file (const fat32_vol_t* vol, const char* name, const void* src,
                    uint32_t len)
  {
    if (!vol || !vol->mounted || !name || (len > 0u && !src))
      return -1;
    char nb[FAT32_NAME_MAX];
    name = norm_name (name, nb);
    if (*name == '\0' || std::strlen (name) >= FAT32_NAME_MAX)
      return -1;

    /* An existing file keeps its entries (its long name too); a new one
     * gets them now, after its data. */
    dir_hit  h;
    int      f    = find_name (vol, name, &h);
    uint8_t  sfn[11];
    dir_pos  run[kLfnMax + 1u];
    unsigned nlfn = 0u;
    if (f < 0)
      return -2;
    if (f == 1)
      {
        uint32_t old_clus = (static_cast<uint32_t> (le16 (h.e + 20)) << 16)
                            | le16 (h.e + 26);
        if (old_clus >= 2u)
          fat_free_chain (vol, old_clus);
        std::memcpy (sfn, h.e, 11u);
      }
    else
      {
        if (is_plain_83 (name))
          fat32_to_83 (name, reinterpret_cast<char*> (sfn));
        else
          {
            if (make_short (vol, name, sfn) != 0)
              return -3;
            nlfn = static_cast<unsigned> ((std::strlen (name) + kLfnChars - 1u) / kLfnChars);
          }
        if (find_free_run (vol, nlfn + 1u, run) != 0)
          return -3; /* root dir cluster full */
      }

    /* Allocate cluster chain and write file bytes. */
    uint32_t first_clus = 0u, prev_clus = 0u;
    uint32_t clus_bytes = vol->secs_per_clus * 512u;
    uint32_t rem        = len;
    const uint8_t* in   = static_cast<const uint8_t*> (src);
    uint8_t        sec[512];

    uint32_t nclus = (len == 0u) ? 0u : ((len + clus_bytes - 1u) / clus_bytes);
    for (uint32_t k = 0u; k < nclus; ++k)
      {
        uint32_t c = 0u;
        if (fat_alloc_clus (vol, prev_clus ? prev_clus + 1u : 3u, &c) != 0)
          {
            if (first_clus)
              fat_free_chain (vol, first_clus);
            return -4;
          }
        if (first_clus == 0u)
          first_clus = c;
        if (prev_clus != 0u)
          (void)fat_set (vol, prev_clus, c);
        prev_clus = c;

        uint32_t base = clus_to_lba (vol, c);
        for (uint32_t s = 0u; s < vol->secs_per_clus; ++s)
          {
            std::memset (sec, 0, sizeof (sec));
            if (rem > 0u)
              {
                uint32_t chunk = (rem < 512u) ? rem : 512u;
                std::memcpy (sec, in, chunk);
                in += chunk;
                rem -= chunk;
              }
            if (sd_write_locked (base + s, 1u, sec) != 0)
              return -5;
          }
      }

    /* The LFN entries (last part first), then the 8.3 entry. */
    uint8_t e[32];
    if (f != 1)
      {
        const uint8_t sum = lfn_checksum (sfn);
        const size_t  nl  = std::strlen (name);
        for (unsigned k = 0u; k < nlfn; ++k)
          {
            const unsigned part = nlfn - k; /* 1-based */
            std::memset (e, 0, 32u);
            e[0]  = static_cast<uint8_t> (part | (k == 0u ? 0x40u : 0u));
            e[11] = 0x0Fu;
            e[13] = sum;
            for (unsigned c = 0u; c < kLfnChars; ++c)
              {
                const size_t at = (part - 1u) * kLfnChars + c;
                const uint16_t ch = at < nl ? static_cast<uint8_t> (name[at]) : (at == nl ? 0u : 0xFFFFu);
                put_le16 (e + kLfnOff[c], ch);
              }
            if (dir_put (run[k], e) != 0)
              return -6;
          }
        h.sfn = run[nlfn];
      }
    std::memset (e, 0, 32u);
    std::memcpy (e, sfn, 11u);
    e[11] = 0x20u; /* ARCHIVE */
    put_le16 (e + 20, static_cast<uint16_t> (first_clus >> 16));
    put_le16 (e + 26, static_cast<uint16_t> (first_clus & 0xFFFFu));
    put_le32 (e + 28, len);
    if (dir_put (h.sfn, e) != 0)
      return -7;

    return 0;
  }

  int
  fat32_remove_file (const fat32_vol_t* vol, const char* name)
  {
    if (!vol || !vol->mounted || !name)
      return -1;
    dir_hit h;
    if (find_name (vol, name, &h) <= 0)
      return -2;

    uint32_t first_clus = (static_cast<uint32_t> (le16 (h.e + 20)) << 16)
                          | le16 (h.e + 26);
    if (first_clus >= 2u)
      fat_free_chain (vol, first_clus);

    for (unsigned k = 0u; k < h.nlfn; ++k)
      if (dir_delete (h.lfn[k]) != 0)
        return -3;
    return dir_delete (h.sfn);
  }
}
