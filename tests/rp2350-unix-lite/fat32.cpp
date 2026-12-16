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

  /* Find a directory entry in root directory by 11-byte 8.3 name.
   * If found: fills out_lba, out_idx (0..15), out_entry (32 B) and returns 1.
   * Also records first free slot in free_lba/free_idx if free_lba != nullptr. */
  int
  find_root_entry (const fat32_vol_t* v, const char name11[11],
                   uint32_t* out_lba, uint32_t* out_idx, uint8_t out_entry[32],
                   uint32_t* free_lba, uint32_t* free_idx)
  {
    uint8_t sec[512];
    bool    got_free = false;
    uint32_t clus    = v->root_clus;

    while (clus >= 2u && clus < kEocMark)
      {
        uint32_t base_lba = clus_to_lba (v, clus);
        for (uint32_t s = 0u; s < v->secs_per_clus; ++s)
          {
            if (sd_read_locked (base_lba + s, 1u, sec) != 0)
              return -1;
            for (uint32_t i = 0u; i < 16u; ++i)
              {
                const uint8_t* e = sec + i * 32u;
                if (e[0] == 0x00u)
                  {
                    if (free_lba && !got_free)
                      {
                        *free_lba = base_lba + s;
                        *free_idx = i;
                        got_free  = true;
                      }
                    return 0; /* end of directory */
                  }
                if (e[0] == 0xE5u)
                  {
                    if (free_lba && !got_free)
                      {
                        *free_lba = base_lba + s;
                        *free_idx = i;
                        got_free  = true;
                      }
                    continue;
                  }
                if ((e[11] & 0x0Fu) == 0x0Fu || (e[11] & 0x08u))
                  continue; /* LFN or volume label */
                if (std::memcmp (e, name11, 11u) == 0)
                  {
                    if (out_lba)
                      *out_lba = base_lba + s;
                    if (out_idx)
                      *out_idx = i;
                    if (out_entry)
                      std::memcpy (out_entry, e, 32u);
                    return 1;
                  }
              }
          }
        uint32_t next = 0u;
        if (fat_get (v, clus, &next) != 0)
          return -2;
        clus = next;
      }
    return 0;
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
    uint8_t  sec[512];
    uint32_t clus  = vol->root_clus;
    int      count = 0;

    while (clus >= 2u && clus < kEocMark)
      {
        uint32_t base = clus_to_lba (vol, clus);
        for (uint32_t s = 0u; s < vol->secs_per_clus; ++s)
          {
            if (sd_read_locked (base + s, 1u, sec) != 0)
              return -2;
            for (uint32_t i = 0u; i < 16u; ++i)
              {
                const uint8_t* e = sec + i * 32u;
                if (e[0] == 0x00u)
                  return count;
                if (e[0] == 0xE5u)
                  continue;
                if ((e[11] & 0x0Fu) == 0x0Fu || (e[11] & 0x08u))
                  continue;
                fat32_dirent_info_t info;
                format_83_pretty (e, info.name);
                info.attr       = e[11];
                info.first_clus = (static_cast<uint32_t> (le16 (e + 20)) << 16)
                                  | le16 (e + 26);
                info.size = le32 (e + 28);
                cb (&info, ctx);
                count++;
              }
          }
        uint32_t next = 0u;
        if (fat_get (vol, clus, &next) != 0)
          return -3;
        clus = next;
      }
    return count;
  }

  int
  fat32_read_file (const fat32_vol_t* vol, const char* name, void* dst,
                   uint32_t max_len, uint32_t* out_len)
  {
    if (!vol || !vol->mounted || !name || !dst)
      return -1;
    char name11[11];
    fat32_to_83 (name, name11);

    uint8_t entry[32];
    int     f = find_root_entry (vol, name11, nullptr, nullptr, entry, nullptr,
                                 nullptr);
    if (f <= 0)
      return -2;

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
  fat32_write_file (const fat32_vol_t* vol, const char* name, const void* src,
                    uint32_t len)
  {
    if (!vol || !vol->mounted || !name || (len > 0u && !src))
      return -1;
    char name11[11];
    fat32_to_83 (name, name11);

    uint32_t dir_lba = 0u, dir_idx = 0u, free_lba = 0u, free_idx = 0u;
    uint8_t  entry[32];
    int      f = find_root_entry (vol, name11, &dir_lba, &dir_idx, entry,
                                  &free_lba, &free_idx);
    if (f < 0)
      return -2;

    if (f == 1)
      {
        uint32_t old_clus = (static_cast<uint32_t> (le16 (entry + 20)) << 16)
                            | le16 (entry + 26);
        if (old_clus >= 2u)
          fat_free_chain (vol, old_clus);
      }
    else
      {
        if (free_lba == 0u)
          return -3; /* root dir cluster full */
        dir_lba = free_lba;
        dir_idx = free_idx;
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

    /* Write/update 32-byte directory entry. */
    if (sd_read_locked (dir_lba, 1u, sec) != 0)
      return -6;
    uint8_t* e = sec + dir_idx * 32u;
    std::memset (e, 0, 32u);
    std::memcpy (e, name11, 11u);
    e[11] = 0x20u; /* ARCHIVE */
    put_le16 (e + 20, static_cast<uint16_t> (first_clus >> 16));
    put_le16 (e + 26, static_cast<uint16_t> (first_clus & 0xFFFFu));
    put_le32 (e + 28, len);
    if (sd_write_locked (dir_lba, 1u, sec) != 0)
      return -7;

    return 0;
  }

  int
  fat32_remove_file (const fat32_vol_t* vol, const char* name)
  {
    if (!vol || !vol->mounted || !name)
      return -1;
    char name11[11];
    fat32_to_83 (name, name11);

    uint32_t dir_lba = 0u, dir_idx = 0u;
    uint8_t  entry[32];
    int      f = find_root_entry (vol, name11, &dir_lba, &dir_idx, entry,
                                  nullptr, nullptr);
    if (f <= 0)
      return -2;

    uint32_t first_clus = (static_cast<uint32_t> (le16 (entry + 20)) << 16)
                          | le16 (entry + 26);
    if (first_clus >= 2u)
      fat_free_chain (vol, first_clus);

    uint8_t sec[512];
    if (sd_read_locked (dir_lba, 1u, sec) != 0)
      return -3;
    sec[dir_idx * 32u] = 0xE5u;
    return sd_write_locked (dir_lba, 1u, sec);
  }
}
