/*
 * fat32.h - Minimal, SPI1-lock-safe bare-metal FAT32 driver for MBR Part 1
 *           (coexists safely with libtlb_smmu.a 1 GB swap on MBR Part 2!).
 */

#ifndef RP2350_UNIX_FAT32_H_
#define RP2350_UNIX_FAT32_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct fat32_vol
{
  uint32_t part_lba;
  uint32_t part_sectors;
  uint32_t fat_lba;
  uint32_t data_lba;
  uint32_t secs_per_fat;
  uint32_t secs_per_clus;
  uint32_t root_clus;
  uint32_t total_clus;
  uint8_t  num_fats;
  uint8_t  mounted;
} fat32_vol_t;

/* The longest name, with its NUL: long file names (VFAT) are read and
 * written; a name that is not plain upper-case 8.3 gets one. */
#define FAT32_NAME_MAX 64u

typedef struct fat32_dirent_info
{
  char     name[FAT32_NAME_MAX]; /* "hello-arm.elf\0" (the long name, else 8.3) */
  uint32_t size;
  uint32_t first_clus;
  uint8_t  attr;
} fat32_dirent_info_t;

typedef void (*fat32_list_cb_t) (const fat32_dirent_info_t* ent, void* ctx);

int  fat32_mount (fat32_vol_t* vol);
void fat32_to_83 (const char* human, char out11[11]);
int  fat32_list_root (const fat32_vol_t* vol, fat32_list_cb_t cb, void* ctx);
int  fat32_read_file (const fat32_vol_t* vol, const char* name, void* dst,
                      uint32_t max_len, uint32_t* out_len);
/* The file `name` in pieces of at most 512 bytes, in order: cb (data,
 * len, ctx) for each (non-zero: stop, returned). *out_len: the bytes
 * given. 0, or <0 as fat32_read_file. */
typedef int (*fat32_chunk_cb_t) (const uint8_t* data, uint32_t len, void* ctx);
int  fat32_read_chunks (const fat32_vol_t* vol, const char* name, fat32_chunk_cb_t cb,
                        void* ctx, uint32_t* out_len);

/* Random access to one root file: the caller supplies the cluster map
 * (fat32_file_chain fills it once) and the reader caches one data sector. */
typedef struct fat32_file
{
  const fat32_vol_t* vol;
  uint32_t           size;
  uint32_t           first_clus;
  uint32_t           cluster_bytes;
  uint32_t           secs_per_clus;
  uint32_t           cache_lba;
  uint8_t            cache[512];
  bool               cache_valid;
} fat32_file_t;

/* Open a root file for random reads. 0 on success, <0 if not found/error. */
int fat32_file_open (const fat32_vol_t* vol, const char* name, fat32_file_t* out);
/* Fill map[0..count) with the file's cluster chain (count = clusters for
 * its size). <0 if cap is too small or the chain is bad. */
int fat32_file_chain (fat32_file_t* f, uint32_t* map, uint32_t cap, uint32_t* count);
/* Read len bytes at byte offset from the open file. 0 on success, <0 error. */
int fat32_file_read_at (fat32_file_t* f, const uint32_t* map, uint32_t count,
                        uint32_t offset, void* dst, uint32_t len);
int  fat32_write_file (const fat32_vol_t* vol, const char* name,
                       const void* src, uint32_t len);
int  fat32_remove_file (const fat32_vol_t* vol, const char* name);

/* Open files: reads, writes and appends at any offset (not past the end).
 * Many readers or one writer per file; fat32_write_file and
 * fat32_remove_file refuse an open one (-8). The caller keeps the handle
 * where it is until fat32_fh_close. */
#define FAT32_O_WRITE 1u
#define FAT32_O_CREAT 2u
#define FAT32_O_TRUNC 4u

typedef struct fat32_dir_pos
{
  uint32_t lba;
  uint32_t idx; /* 0..15 */
} fat32_dir_pos_t;

typedef struct fat32_fh
{
  struct fat32_fh*   next;
  const fat32_vol_t* vol;
  fat32_dir_pos_t    sfn; /* its directory entry */
  uint32_t           size;
  uint32_t           first_clus;
  uint32_t           cur_ci, cur_clus; /* where the last access was */
  uint32_t           buf_lba;
  bool               write;
  bool               dirty; /* buf */
  bool               meta;  /* size or first_clus: the directory entry */
  uint8_t            buf[512] __attribute__ ((aligned (4)));
} fat32_fh_t;

int     fat32_fh_open (const fat32_vol_t* vol, const char* name, unsigned mode, fat32_fh_t* f);
int32_t fat32_fh_read (fat32_fh_t* f, uint32_t off, void* dst, uint32_t len);
int32_t fat32_fh_write (fat32_fh_t* f, uint32_t off, const void* src, uint32_t len);
int     fat32_fh_sync (fat32_fh_t* f);
int     fat32_fh_close (fat32_fh_t* f);
unsigned fat32_open_count (void); /* files open now */

#ifdef __cplusplus
}
#endif

#endif /* RP2350_UNIX_FAT32_H_ */
