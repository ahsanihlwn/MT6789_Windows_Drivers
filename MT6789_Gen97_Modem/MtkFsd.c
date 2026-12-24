/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Safe ARM64 user-mode CCCI_FS responder (mtkfsd.exe) for MT6789 Windows 11.
 *
 * SAFETY CONTRACT:
 *   - NEVER writes physical UFS partitions (nvram, nvdata, nvcfg, protect1,
 *     protect2, md1img).
 *   - Primary Android-equivalent mode: reads device-native modem NVRAM/IMEI &
 *     RF calibration directly and strictly READ-ONLY from physical UFS ext4
 *     partitions (nvdata -> Z:/V:, protect1 -> X:, protect2 -> Y:) via the
 *     allowlisted read-only MtkUfshciRoPart interface.
 *   - Optional fallback: reads from a local read-only directory (--ro-root)
 *     when MtkUfshciRoPart is unavailable or --no-ufs is passed.
 *   - ALL runtime modem writes/creates go strictly into the local Windows
 *     copy-on-write overlay directory (--overlay).
 *   - Strictly blocks ".." path traversal and unsupported OTP write/lock ops.
 *   - Includes --selftest and --probe-ufs verification modes.
 */
#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include "MtkModemCore.h"
#include "MtkModemIoctl.h"
#include "MtkExt4Ro.h"
#include "MtkMkimgRo.h"
#include "../../MT6789_UFSHCI_Storage/Shared/MtkUfsRoIoctl.h"

/* Freestanding memcpy/memset for zero-CRT /nodefaultlib mtkfsd.exe */
void *memcpy(void *dst, const void *src, size_t n) {
  volatile uint8_t *d = (volatile uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  size_t i;
  for (i = 0; i < n; ++i) d[i] = s[i];
  return dst;
}
void *memset(void *dst, int val, size_t n) {
  volatile uint8_t *d = (volatile uint8_t *)dst;
  size_t i;
  for (i = 0; i < n; ++i) d[i] = (uint8_t)val;
  return dst;
}

#define MTK_MD_FSD_MAX_HANDLES  128u
#define MTK_MD_FSD_PATH_CAP     260u
#define MTK_MD_FSD_STREAM_SLOTS 5u
#define MTK_MD_FSD_STREAM_CAP   20480u
#define MTK_MD_FSD_CHUNK_BYTES  3456u
#define MTK_MD_FSD_CONT_BIT     0x80000000u
#define MTK_MD_FSD_MAX_WHITEOUT 64u
#define MTK_MD_FSD_MAX_EXT4_DIR 512u

typedef struct _MTK_MD_FSD_SLOT {
  HANDLE          Handle;
  int             InUse;
  int             Writable;
  int             IsExt4;
  int             Ext4IsDir;
  MTK_EXT4_RO_FS *Ext4Fs;
  uint32_t        Ext4Ino;
  uint32_t        Ext4Size;
  uint32_t        Ext4Pos;
} MTK_MD_FSD_SLOT;

typedef struct _MTK_MD_FSD_STREAM {
  uint8_t  Buf[MTK_MD_FSD_STREAM_CAP];
  uint32_t Len;
  int      Active;
} MTK_MD_FSD_STREAM;

typedef struct _MTK_MD_FSD_EXT4_DIR_ITEM {
  char     Name[64];
  uint32_t Size;
  int      IsDir;
} MTK_MD_FSD_EXT4_DIR_ITEM;

typedef struct _MTK_MD_FSD_FIND_SLOT {
  HANDLE           H1;
  HANDLE           H2;
  int              Phase; /* 0 = overlay, 1 = ro_root/ufs_ext4, 2 = done */
  int              InUse;
  uint32_t         MaxLen;
  WIN32_FIND_DATAA Fd;
  char             Pat2[MTK_MD_FSD_PATH_CAP];
  char             RelDir[160];
  char             WildPat[96];
  char             Seen[512][64];
  uint32_t         SeenCount;
  MTK_MD_FSD_EXT4_DIR_ITEM Ext4Items[MTK_MD_FSD_MAX_EXT4_DIR];
  uint32_t         Ext4Count;
  uint32_t         Ext4Idx;
  int              Ext4Loaded;
} MTK_MD_FSD_FIND_SLOT;

typedef struct _UFS_RO_VOL {
  HANDLE         Dev;
  uint32_t       PartId;
  uint64_t       PartBytes;
  MTK_EXT4_RO_FS Fs;
  int            Ready;
} UFS_RO_VOL;

#define MTK_MD_FSD_MAX_FINDS    16u
static MTK_MD_FSD_SLOT gHandles[MTK_MD_FSD_MAX_HANDLES];
static MTK_MD_FSD_FIND_SLOT gFinds[MTK_MD_FSD_MAX_FINDS];
static MTK_MD_FSD_STREAM gRxStreams[MTK_MD_FSD_STREAM_SLOTS];
static char gWhiteouts[MTK_MD_FSD_MAX_WHITEOUT][160];
static uint32_t gWhiteoutCount = 0u;
static char gRoRoot[MTK_MD_FSD_PATH_CAP]  = "C:\\ProgramData\\SAN-I\\ModemRo";
static char gOverlay[MTK_MD_FSD_PATH_CAP] = "C:\\ProgramData\\SAN-I\\ModemOverlay";
static int  gTrace = 0;
static int  gForceNoUfs = 0;
static int  gNoRelease = 0;
static int  gUfsActive = 0;
static MTK_GEN97MD_TELEMETRY gTel;
static HANDLE gUfsRoHandle = INVALID_HANDLE_VALUE;
static UFS_RO_VOL gVolNvdata;
static UFS_RO_VOL gVolProtect1;
static UFS_RO_VOL gVolProtect2;
static uint8_t gCowBuf[16384];
static uint8_t gMkimgScratch[4096];

/* Fast in-RAM read-only cache for calibration & IMEI tables (e.g. LD0B_001,
 * EL91_000, EA10_002, EL90_002, EL92_000, EA51_000).
 * Eliminates repeated disk/UFS overhead so EL1 never hits its supervisor
 * watchdog timeout. Invalidated on any overlay write/delete. */
#define MTK_MD_FSD_RO_CACHE_SLOTS 8u
#define MTK_MD_FSD_RO_CACHE_MAX   262144u
typedef struct _MTK_MD_FSD_RO_CACHE {
  char     Rel[160];
  uint32_t Size;
  uint32_t Lru;
  int      Valid;
  uint8_t  Data[MTK_MD_FSD_RO_CACHE_MAX];
} MTK_MD_FSD_RO_CACHE;
static MTK_MD_FSD_RO_CACHE gRoCache[MTK_MD_FSD_RO_CACHE_SLOTS];
static uint32_t gRoCacheTick = 1u;

static int UfsVolReadBlocks(void *vctx, uint64_t lba, uint32_t count, void *buf) {
  UFS_RO_VOL *v = (UFS_RO_VOL *)vctx;
  MTK_UFS_RO_READ_REQ req;
  DWORD got = 0;
  if (!v || v->Dev == INVALID_HANDLE_VALUE || !buf || count == 0u || count > MTK_UFS_RO_MAX_READ_BLOCKS) {
    return 0;
  }
  req.PartId     = v->PartId;
  req.BlockCount = count;
  req.RelLba     = lba;
  if (!DeviceIoControl(v->Dev, IOCTL_MTK_UFS_RO_READ_BLOCKS,
                       &req, sizeof(req), buf, count * MTK_UFS_RO_BLOCK_BYTES, &got, NULL)) {
    return 0;
  }
  return (got == count * MTK_UFS_RO_BLOCK_BYTES) ? 1 : 0;
}

static int MountUfsExt4Vol(HANDLE hDev, uint32_t partId, UFS_RO_VOL *vol) {
  MTK_UFS_RO_QUERY_REQ qreq;
  MTK_UFS_RO_PART_INFO qinfo;
  DWORD got = 0;
  uint32_t i;
  for (i = 0u; i < (uint32_t)sizeof(*vol); ++i) ((uint8_t *)vol)[i] = 0u;
  vol->Dev = INVALID_HANDLE_VALUE;
  qreq.PartId = partId;
  for (i = 0u; i < (uint32_t)sizeof(qinfo); ++i) ((uint8_t *)&qinfo)[i] = 0u;
  if (!DeviceIoControl(hDev, IOCTL_MTK_UFS_RO_QUERY_PART,
                       &qreq, sizeof(qreq), &qinfo, sizeof(qinfo), &got, NULL) ||
      got < sizeof(qinfo) || !qinfo.Present || qinfo.PartitionBytes < 8192ULL) {
    return 0;
  }
  vol->Dev       = hDev;
  vol->PartId    = partId;
  vol->PartBytes = qinfo.PartitionBytes;
  if (!MtkExt4RoMount(&vol->Fs, UfsVolReadBlocks, vol, qinfo.PartitionBytes)) {
    vol->Ready = 0;
    return 0;
  }
  vol->Ready = 1;
  return 1;
}

static int InitUfsRoVolumes(void) {
  HANDLE h;
  if (gForceNoUfs) return 0;
  if (gUfsActive) return 1;
  h = CreateFileA(MTK_UFS_RO_USER_DEVICE_PATH, GENERIC_READ,
                  FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
  if (h == INVALID_HANDLE_VALUE) return 0;
  gUfsRoHandle = h;
  (void)MountUfsExt4Vol(h, MTK_UFS_RO_PART_NVDATA,   &gVolNvdata);
  (void)MountUfsExt4Vol(h, MTK_UFS_RO_PART_PROTECT1, &gVolProtect1);
  (void)MountUfsExt4Vol(h, MTK_UFS_RO_PART_PROTECT2, &gVolProtect2);
  if (!gVolNvdata.Ready) {
    CloseHandle(h);
    gUfsRoHandle = INVALID_HANDLE_VALUE;
    return 0;
  }
  gUfsActive = 1;
  return 1;
}

static int StartsWithPrefixCI(const char *s, const char *pfx, const char **out_rest) {
  uint32_t i = 0u;
  while (pfx[i]) {
    char a = s[i], b = pfx[i];
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
    if (a != b) return 0;
    ++i;
  }
  if (s[i] == 0) { *out_rest = s + i; return 1; }
  if (s[i] == '\\' || s[i] == '/') { *out_rest = s + i + 1u; return 1; }
  return 0;
}

/* Route sanitized relative path to live UFS ext4 volume matching Android ccci_fsd:
 *   Z:\ (default)  -> nvdata:/md/<rel>
 *   X:\ (Protect_f)-> protect1:/md/<rest>
 *   Y:\ (Protect_s)-> protect2:/md/<rest>
 *   V:\ (md_cmn)   -> nvdata:/md_cmn/md_cmn/<rest> */
static int RoResolveExt4(const char *rel, MTK_EXT4_RO_FS **out_fs, char *out_sub, uint32_t cap) {
  const char *rest = NULL;
  const char *base = NULL;
  MTK_EXT4_RO_FS *fs = NULL;
  uint32_t o = 0u, i = 0u;

  if (!gUfsActive || !rel || !out_fs || !out_sub || cap < 24u) return 0;
  if (StartsWithPrefixCI(rel, "Protect_f\\md", &rest)) {
    if (!gVolProtect1.Ready) return 0;
    fs = &gVolProtect1.Fs; base = "md";
  } else if (StartsWithPrefixCI(rel, "Protect_s\\md", &rest)) {
    if (!gVolProtect2.Ready) return 0;
    fs = &gVolProtect2.Fs; base = "md";
  } else if (StartsWithPrefixCI(rel, "md_cmn\\md_cmn", &rest)) {
    if (!gVolNvdata.Ready) return 0;
    fs = &gVolNvdata.Fs; base = "md_cmn/md_cmn";
  } else if (rel[0] == 'd' && rel[1] == 'r' && rel[2] == 'v' && rel[3] == '_') {
    return 0;
  } else {
    if (!gVolNvdata.Ready) return 0;
    fs = &gVolNvdata.Fs; base = "md";
    rest = (rel[0] == '.' && rel[1] == 0) ? "" : rel;
  }

  while (base[i] && o + 2u < cap) out_sub[o++] = base[i++];
  if (rest && rest[0] && !(rest[0] == '.' && rest[1] == 0)) {
    if (o + 2u < cap) out_sub[o++] = '/';
    i = 0u;
    while (rest[i] && o + 1u < cap) {
      out_sub[o++] = (rest[i] == '\\') ? '/' : rest[i];
      ++i;
    }
  }
  out_sub[o] = 0;
  *out_fs = fs;
  return 1;
}

static int RoLookupExt4(const char *rel, MTK_EXT4_RO_FS **out_fs, MTK_EXT4_STAT *out_st) {
  MTK_EXT4_RO_FS *fs = NULL;
  char sub[220];
  if (!RoResolveExt4(rel, &fs, sub, sizeof(sub))) return 0;
  if (!MtkExt4RoLookup(fs, sub, out_st)) return 0;
  if (out_fs) *out_fs = fs;
  return 1;
}

static DWORD RoGetAttr(const char *rel, const char *ro_path) {
  if (gUfsActive) {
    MTK_EXT4_RO_FS *fs = NULL;
    MTK_EXT4_STAT st;
    if (!RoLookupExt4(rel, &fs, &st)) return INVALID_FILE_ATTRIBUTES;
    if (st.IsDir) return FILE_ATTRIBUTE_DIRECTORY;
    if (st.IsReg) return FILE_ATTRIBUTE_NORMAL;
    return INVALID_FILE_ATTRIBUTES;
  }
  return GetFileAttributesA(ro_path);
}

static int RoCopyToOverlay(const char *rel, const char *ro_path, const char *ov_path) {
  if (gUfsActive) {
    MTK_EXT4_RO_FS *fs = NULL;
    MTK_EXT4_STAT st;
    HANDLE hf;
    uint64_t pos = 0ULL;
    if (!RoLookupExt4(rel, &fs, &st) || !st.IsReg) return 0;
    hf = CreateFileA(ov_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return 0;
    while (pos < st.Size) {
      uint32_t want = (uint32_t)sizeof(gCowBuf);
      uint32_t got = 0u;
      DWORD wr = 0;
      if ((uint64_t)want > st.Size - pos) want = (uint32_t)(st.Size - pos);
      if (!MtkExt4RoReadFile(fs, st.Ino, pos, gCowBuf, want, &got) || got == 0u ||
          !WriteFile(hf, gCowBuf, got, &wr, NULL) || wr != got) {
        CloseHandle(hf);
        DeleteFileA(ov_path);
        return 0;
      }
      pos += got;
    }
    CloseHandle(hf);
    return 1;
  }
  if (CopyFileA(ro_path, ov_path, FALSE)) {
    SetFileAttributesA(ov_path, FILE_ATTRIBUTE_NORMAL);
    return 1;
  }
  return 0;
}

static void InvalidateRoCache(void) {
  uint32_t i;
  for (i = 0u; i < MTK_MD_FSD_RO_CACHE_SLOTS; ++i) gRoCache[i].Valid = 0;
}

static const MTK_MD_FSD_RO_CACHE *GetOrLoadRoCache(const char *rel, const char *ro_path) {
  uint32_t i, victim = 0u, bestLru = 0xFFFFFFFFu;
  for (i = 0u; i < MTK_MD_FSD_RO_CACHE_SLOTS; ++i) {
    if (gRoCache[i].Valid && lstrcmpiA(gRoCache[i].Rel, rel) == 0) {
      gRoCache[i].Lru = ++gRoCacheTick;
      return &gRoCache[i];
    }
    if (!gRoCache[i].Valid) {
      victim = i;
      bestLru = 0u;
    } else if (gRoCache[i].Lru < bestLru) {
      bestLru = gRoCache[i].Lru;
      victim = i;
    }
  }
  if (gUfsActive) {
    MTK_EXT4_RO_FS *fs = NULL;
    MTK_EXT4_STAT st;
    uint32_t got = 0u;
    if (!RoLookupExt4(rel, &fs, &st) || !st.IsReg || st.Size > MTK_MD_FSD_RO_CACHE_MAX) {
      return NULL;
    }
    if (st.Size > 0ULL && (!MtkExt4RoReadFile(fs, st.Ino, 0ULL, gRoCache[victim].Data, (uint32_t)st.Size, &got) || got != (uint32_t)st.Size)) {
      return NULL;
    }
    lstrcpynA(gRoCache[victim].Rel, rel, (int)sizeof(gRoCache[victim].Rel));
    gRoCache[victim].Size  = (uint32_t)st.Size;
    gRoCache[victim].Lru   = ++gRoCacheTick;
    gRoCache[victim].Valid = 1;
    return &gRoCache[victim];
  } else {
    HANDLE fh;
    DWORD fsz, got = 0;
    fh = CreateFileA(ro_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                     NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (fh == INVALID_HANDLE_VALUE) return NULL;
    fsz = GetFileSize(fh, NULL);
    if (fsz == INVALID_FILE_SIZE || fsz > MTK_MD_FSD_RO_CACHE_MAX) {
      CloseHandle(fh);
      return NULL;
    }
    if (fsz > 0u && (!ReadFile(fh, gRoCache[victim].Data, fsz, &got, NULL) || got != fsz)) {
      CloseHandle(fh);
      return NULL;
    }
    CloseHandle(fh);
    lstrcpynA(gRoCache[victim].Rel, rel, (int)sizeof(gRoCache[victim].Rel));
    gRoCache[victim].Size  = fsz;
    gRoCache[victim].Lru   = ++gRoCacheTick;
    gRoCache[victim].Valid = 1;
    return &gRoCache[victim];
  }
}

static void WriteStr(const char *s) {
  DWORD n = 0, w = 0;
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  while (s && s[n]) ++n;
  if (h && h != INVALID_HANDLE_VALUE && n > 0) WriteFile(h, s, n, &w, NULL);
}

static void WriteHex32(uint32_t v) {
  static const char hx[] = "0123456789ABCDEF";
  char b[11];
  int i;
  b[0] = '0'; b[1] = 'x';
  for (i = 0; i < 8; ++i) b[2 + i] = hx[(v >> ((7 - i) * 4)) & 0xFu];
  b[10] = 0;
  WriteStr(b);
}

static void WriteI32(int32_t v) {
  char buf[16];
  int i = 0;
  uint32_t u;
  if (v < 0) { WriteStr("-"); u = (uint32_t)(-(int64_t)v); }
  else { u = (uint32_t)v; }
  if (u == 0u) { WriteStr("0"); return; }
  while (u > 0u && i < 15) { buf[i++] = (char)('0' + (u % 10u)); u /= 10u; }
  while (i > 0) { char c[2] = { buf[--i], 0 }; WriteStr(c); }
}

static void TraceFsOp(uint32_t op_id, const char *path, uint32_t flags, int32_t rc) {
  if (!gTrace && rc >= 0) return;
  WriteStr("mtkfsd: op="); WriteHex32(op_id);
  if (path && path[0]) { WriteStr(" path="); WriteStr(path); }
  if (flags != 0u) { WriteStr(" fl="); WriteHex32(flags); }
  WriteStr(" rc="); WriteI32(rc);
  WriteStr("\r\n");
}

static uint32_t rd_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr_le32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFFu); p[1] = (uint8_t)((v >> 8) & 0xFFu);
  p[2] = (uint8_t)((v >> 16) & 0xFFu); p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static int HasFlag(const char *cmd, const char *flag) {
  while (cmd && *cmd) {
    size_t j = 0;
    while (flag[j] && cmd[j] == flag[j]) ++j;
    if (flag[j] == 0) return 1;
    ++cmd;
  }
  return 0;
}

static void ParsePathFlag(const char *cmd, const char *flag, char *dst, uint32_t cap) {
  while (cmd && *cmd) {
    size_t j = 0;
    while (flag[j] && cmd[j] == flag[j]) ++j;
    if (flag[j] == 0) {
      const char *p = cmd + j;
      uint32_t k = 0u;
      int quoted = 0;
      while (*p == ' ' || *p == '=') ++p;
      if (*p == '"') { quoted = 1; ++p; }
      while (*p && k + 1u < cap) {
        if (quoted ? (*p == '"') : (*p == ' ' || *p == '\t')) break;
        dst[k++] = *p++;
      }
      if (k > 0u) dst[k] = 0;
      return;
    }
    ++cmd;
  }
}

/* Convert MTK UTF-16LE path (e.g. "Z:\NVRAM\NVD_IMEI\MP0B_001", "X:\MT00A001",
 * "Y:\MTFW_000") safely into a sanitized relative ASCII path matching stock ccci_fsd
 * drive routing (Z:=nvdata/md, X:=Protect_f\md, Y:=Protect_s\md, V:=md_cmn\md_cmn),
 * rejecting any ".." traversal. */
static int SanitizeMtkPathEx(const uint8_t *utf16, uint32_t byte_len,
                             char *out_rel, uint32_t cap, int allow_wild) {
  uint32_t i = 0u, o = 0u;
  char prev = 0;
  const char *drv_prefix = NULL;
  if (!utf16 || byte_len < 2u || cap < 24u) return 0;
  /* Route stock ccci_fsd drive letters before stripping "X:\" or "X:" */
  if (byte_len >= 4u && utf16[1] == 0u && utf16[2] == ':' && utf16[3] == 0u) {
    char d = (char)utf16[0];
    if (d >= 'a' && d <= 'z') d = (char)(d - 'a' + 'A');
    switch (d) {
      case 'Z': drv_prefix = NULL; break;
      case 'X': drv_prefix = "Protect_f\\md"; break;
      case 'Y': drv_prefix = "Protect_s\\md"; break;
      case 'V': drv_prefix = "md_cmn\\md_cmn"; break;
      case 'W': drv_prefix = "drv_W"; break;
      case 'U': drv_prefix = "drv_U"; break;
      case 'T': drv_prefix = "drv_T"; break;
      case 'S': drv_prefix = "drv_S"; break;
      case 'R': drv_prefix = "drv_R"; break;
      case 'Q': drv_prefix = "drv_Q"; break;
      default:  drv_prefix = "drv_O"; break;
    }
    if (byte_len >= 6u && (utf16[4] == '\\' || utf16[4] == '/') && utf16[5] == 0u) {
      i = 6u;
    } else {
      i = 4u;
    }
  }
  if (drv_prefix) {
    uint32_t k = 0u;
    while (drv_prefix[k] && o + 2u < cap) out_rel[o++] = drv_prefix[k++];
  }
  /* Skip any leading slashes in the remainder */
  while (i + 1u < byte_len) {
    uint16_t ch0 = (uint16_t)utf16[i] | ((uint16_t)utf16[i + 1u] << 8);
    if (ch0 == '\\' || ch0 == '/') i += 2u; else break;
  }
  if (o > 0u && i + 1u < byte_len) {
    uint16_t ch0 = (uint16_t)utf16[i] | ((uint16_t)utf16[i + 1u] << 8);
    if (ch0 != 0u && o + 1u < cap) {
      out_rel[o++] = '\\';
      prev = '\\';
    }
  }
  for (; i + 1u < byte_len && o + 1u < cap; i += 2u) {
    uint16_t ch = (uint16_t)utf16[i] | ((uint16_t)utf16[i + 1u] << 8);
    char c;
    if (ch == 0u) break;
    if (ch > 0x7Eu || ch < 0x20u) return 0;
    c = (char)ch;
    if (c == '/') c = '\\';
    if (!allow_wild && (c == '*' || c == '?')) return 0;
    if (c == ':' || c == '<' || c == '>' || c == '|') return 0;
    if (prev == '.' && c == '.') return 0; /* block ".." traversal */
    out_rel[o++] = c;
    prev = c;
  }
  while (o > 0u && out_rel[o - 1u] == '\\') --o;
  if (o == 0u) {
    out_rel[0] = '.';
    out_rel[1] = 0;
    return 1;
  }
  out_rel[o] = 0;
  return 1;
}

static int SanitizeMtkPath(const uint8_t *utf16, uint32_t byte_len, char *out_rel, uint32_t cap) {
  return SanitizeMtkPathEx(utf16, byte_len, out_rel, cap, 0);
}

static int JoinPath(const char *root, const char *rel, char *out, uint32_t cap) {
  uint32_t i = 0u, j = 0u;
  while (root[i] && i + 2u < cap) { out[i] = root[i]; ++i; }
  if (i > 0u && out[i - 1u] != '\\') out[i++] = '\\';
  while (rel[j] == '\\') ++j;
  while (rel[j] && i + 1u < cap) { out[i++] = rel[j++]; }
  out[i] = 0;
  return (i < cap) ? 1 : 0;
}

static void EnsureParentDirs(const char *full_path) {
  char tmp[MTK_MD_FSD_PATH_CAP];
  uint32_t i = 0u;
  while (full_path[i] && i + 1u < sizeof(tmp)) { tmp[i] = full_path[i]; ++i; }
  tmp[i] = 0;
  for (i = 3u; tmp[i]; ++i) {
    if (tmp[i] == '\\') {
      tmp[i] = 0;
      CreateDirectoryA(tmp, NULL);
      tmp[i] = '\\';
    }
  }
}

static void CopyBytes(void *dst, const void *src, uint32_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  uint32_t i;
  for (i = 0u; i < n; ++i) d[i] = s[i];
}

static int IsWhiteout(const char *rel) {
  uint32_t i;
  if (!rel || !rel[0]) return 0;
  for (i = 0u; i < gWhiteoutCount; ++i) {
    if (lstrcmpiA(gWhiteouts[i], rel) == 0) return 1;
  }
  return 0;
}

static void AddWhiteout(const char *rel) {
  if (!rel || !rel[0] || IsWhiteout(rel)) return;
  if (gWhiteoutCount < MTK_MD_FSD_MAX_WHITEOUT) {
    lstrcpynA(gWhiteouts[gWhiteoutCount++], rel, 160);
  }
}

static void ClearWhiteout(const char *rel) {
  uint32_t i;
  if (!rel || !rel[0]) return;
  for (i = 0u; i < gWhiteoutCount; ++i) {
    if (lstrcmpiA(gWhiteouts[i], rel) == 0) {
      if (i + 1u < gWhiteoutCount) {
        lstrcpynA(gWhiteouts[i], gWhiteouts[gWhiteoutCount - 1u], 160);
      }
      gWhiteoutCount--;
      return;
    }
  }
}

static int IsWhiteoutChild(const char *rel_dir, const char *name) {
  char full[160];
  if (!rel_dir || !rel_dir[0] || lstrcmpA(rel_dir, ".") == 0) {
    return IsWhiteout(name);
  }
  lstrcpynA(full, rel_dir, sizeof(full));
  if (lstrlenA(full) + 1 + lstrlenA(name) + 1 < (int)sizeof(full)) {
    lstrcatA(full, "\\");
    lstrcatA(full, name);
    return IsWhiteout(full);
  }
  return 0;
}

/* Reassemble multi-packet CCCI_FS requests matching stock ccci_fsd (bit 31 of hdr.data0). */
static int ReassembleFsRx(const uint8_t *pkt, uint32_t pkt_len,
                          const uint8_t **out_buf, uint32_t *out_len) {
  uint32_t data0, slot;
  int cont;
  MTK_MD_FSD_STREAM *st;
  if (!pkt || pkt_len < 20u || !out_buf || !out_len) return 0;
  data0 = rd_le32(pkt + 0u);
  slot  = rd_le32(pkt + 12u);
  if (slot >= MTK_MD_FSD_STREAM_SLOTS) return 0;
  cont = ((data0 & MTK_MD_FSD_CONT_BIT) != 0u) ? 1 : 0;
  st = &gRxStreams[slot];

  if (cont) {
    if (!st->Active) {
      if (pkt_len > MTK_MD_FSD_STREAM_CAP) return 0;
      CopyBytes(st->Buf, pkt, pkt_len);
      st->Len = pkt_len;
      st->Active = 1;
    } else {
      uint32_t add = pkt_len - 20u;
      if (add > MTK_MD_FSD_STREAM_CAP - st->Len) {
        st->Active = 0; st->Len = 0u;
        return 0;
      }
      CopyBytes(st->Buf + st->Len, pkt + 20u, add);
      st->Len += add;
    }
    return 0; /* wait for remaining fragments */
  }

  if (st->Active) {
    uint32_t add = pkt_len - 20u;
    if (add > MTK_MD_FSD_STREAM_CAP - st->Len) {
      st->Active = 0; st->Len = 0u;
      return 0;
    }
    CopyBytes(st->Buf + st->Len, pkt + 20u, add);
    st->Len += add;
    /* Copy final CCCI header (bit 31 cleared) matching ccci_fsd 0xb3bc..0xb3c4 */
    CopyBytes(st->Buf, pkt, 16u);
    wr_le32(st->Buf + 4u, st->Len);
    *out_buf = st->Buf;
    *out_len = st->Len;
    st->Active = 0;
    st->Len = 0u;
    return 1;
  }

  *out_buf = pkt;
  *out_len = pkt_len;
  return 1;
}

static int FindSeen(MTK_MD_FSD_FIND_SLOT *fs, const char *name) {
  uint32_t i;
  for (i = 0u; i < fs->SeenCount; ++i) {
    if (lstrcmpiA(fs->Seen[i], name) == 0) return 1;
  }
  if (fs->SeenCount < 512u) {
    lstrcpynA(fs->Seen[fs->SeenCount++], name, 64);
  }
  return 0;
}

static char ToLowerA(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

/* DOS/Win32-compatible case-insensitive wildcard match ("*.*" matches all). */
static int MatchWildcardCI(const char *pat, const char *str) {
  const char *p = pat, *s = str, *star_p = NULL, *star_s = NULL;
  if (!pat || !pat[0] || lstrcmpA(pat, "*") == 0 || lstrcmpA(pat, "*.*") == 0) return 1;
  while (*s) {
    if (*p == '*') {
      star_p = ++p;
      star_s = s;
    } else if (*p == '?' || ToLowerA(*p) == ToLowerA(*s)) {
      ++p; ++s;
    } else if (star_p) {
      p = star_p;
      s = ++star_s;
    } else {
      return 0;
    }
  }
  while (*p == '*') ++p;
  if (*p == '.' && p[1] == '*' && p[2] == 0) p += 2;
  return (*p == 0) ? 1 : 0;
}

typedef struct _EXT4_FIND_FILL_CTX {
  MTK_MD_FSD_FIND_SLOT *Slot;
  MTK_EXT4_RO_FS       *Fs;
} EXT4_FIND_FILL_CTX;

static int Ext4FindFillCb(void *vctx, const char *name, uint32_t ino, int is_dir) {
  EXT4_FIND_FILL_CTX *fc = (EXT4_FIND_FILL_CTX *)vctx;
  MTK_MD_FSD_FIND_SLOT *fs = fc->Slot;
  if (fs->Ext4Count >= MTK_MD_FSD_MAX_EXT4_DIR) return 0;
  if (!MatchWildcardCI(fs->WildPat, name)) return 1;
  if (IsWhiteoutChild(fs->RelDir, name)) return 1;
  {
    MTK_MD_FSD_EXT4_DIR_ITEM *it = &fs->Ext4Items[fs->Ext4Count];
    MTK_EXT4_STAT st;
    lstrcpynA(it->Name, name, sizeof(it->Name));
    it->IsDir = is_dir ? 1 : 0;
    it->Size  = 0u;
    if (!is_dir && MtkExt4RoStatInode(fc->Fs, ino, &st)) {
      it->Size = (uint32_t)st.Size;
    }
    fs->Ext4Count++;
  }
  return 1;
}

static int NextCombinedEntry(MTK_MD_FSD_FIND_SLOT *fs, WIN32_FIND_DATAA *out_fd) {
  for (;;) {
    if (fs->Phase == 0) {
      if (fs->H1 == INVALID_HANDLE_VALUE) { fs->Phase = 1; continue; }
      while (1) {
        if (lstrcmpA(fs->Fd.cFileName, ".") != 0 &&
            lstrcmpA(fs->Fd.cFileName, "..") != 0) {
          CopyBytes(out_fd, &fs->Fd, (uint32_t)sizeof(*out_fd));
          (void)FindSeen(fs, fs->Fd.cFileName);
          if (!FindNextFileA(fs->H1, &fs->Fd)) {
            FindClose(fs->H1);
            fs->H1 = INVALID_HANDLE_VALUE;
            fs->Phase = 1;
          }
          return 1;
        }
        if (!FindNextFileA(fs->H1, &fs->Fd)) {
          FindClose(fs->H1);
          fs->H1 = INVALID_HANDLE_VALUE;
          fs->Phase = 1;
          break;
        }
      }
    } else if (fs->Phase == 1) {
      if (gUfsActive) {
        if (!fs->Ext4Loaded) {
          MTK_EXT4_RO_FS *efs = NULL;
          MTK_EXT4_STAT dst;
          const char *dir_rel = fs->RelDir[0] ? fs->RelDir : ".";
          fs->Ext4Loaded = 1;
          fs->Ext4Count = 0u;
          fs->Ext4Idx = 0u;
          if (RoLookupExt4(dir_rel, &efs, &dst) && dst.IsDir) {
            EXT4_FIND_FILL_CTX fc;
            fc.Slot = fs;
            fc.Fs   = efs;
            (void)MtkExt4RoListDir(efs, dst.Ino, Ext4FindFillCb, &fc);
          }
        }
        while (fs->Ext4Idx < fs->Ext4Count) {
          const MTK_MD_FSD_EXT4_DIR_ITEM *it = &fs->Ext4Items[fs->Ext4Idx++];
          if (!IsWhiteoutChild(fs->RelDir, it->Name) && !FindSeen(fs, it->Name)) {
            uint32_t z;
            for (z = 0u; z < (uint32_t)sizeof(*out_fd); ++z) ((uint8_t *)out_fd)[z] = 0u;
            out_fd->dwFileAttributes = it->IsDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
            out_fd->nFileSizeLow     = it->Size;
            lstrcpynA(out_fd->cFileName, it->Name, (int)sizeof(out_fd->cFileName));
            return 1;
          }
        }
        fs->Phase = 2;
        return 0;
      }
      if (fs->H2 == INVALID_HANDLE_VALUE) {
        fs->H2 = FindFirstFileA(fs->Pat2, &fs->Fd);
        if (fs->H2 == INVALID_HANDLE_VALUE) { fs->Phase = 2; return 0; }
      } else {
        if (!FindNextFileA(fs->H2, &fs->Fd)) {
          FindClose(fs->H2);
          fs->H2 = INVALID_HANDLE_VALUE;
          fs->Phase = 2;
          return 0;
        }
      }
      while (1) {
        if (lstrcmpA(fs->Fd.cFileName, ".") != 0 &&
            lstrcmpA(fs->Fd.cFileName, "..") != 0 &&
            !IsWhiteoutChild(fs->RelDir, fs->Fd.cFileName) &&
            !FindSeen(fs, fs->Fd.cFileName)) {
          CopyBytes(out_fd, &fs->Fd, (uint32_t)sizeof(*out_fd));
          return 1;
        }
        if (!FindNextFileA(fs->H2, &fs->Fd)) {
          FindClose(fs->H2);
          fs->H2 = INVALID_HANDLE_VALUE;
          fs->Phase = 2;
          return 0;
        }
      }
    } else {
      return 0;
    }
  }
}

static void FillDosDirEntry(const WIN32_FIND_DATAA *fd, uint32_t max_len, uint8_t out_entry[52]) {
  uint32_t i;
  for (i = 0u; i < 52u; ++i) out_entry[i] = 0u;
  out_entry[0x0Bu] = ((fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) ? 0x10u : 0x20u;
  if (max_len > 0u && (uint32_t)lstrlenA(fd->cFileName) < max_len) out_entry[0x0Cu] = 1u;
  wr_le32(out_entry + 0x1Cu, fd->nFileSizeLow);
}

static uint32_t AsciiToUtf16(const char *src, uint8_t *dst, uint32_t cap_bytes) {
  uint32_t i = 0u, o = 0u;
  while (src[i] && o + 4u <= cap_bytes) {
    dst[o++] = (uint8_t)src[i++];
    dst[o++] = 0u;
  }
  if (o + 2u <= cap_bytes) { dst[o++] = 0u; dst[o++] = 0u; }
  return o;
}

typedef struct _EXT4_COUNT_CTX {
  MTK_EXT4_RO_FS *Fs;
  const char     *WildPat;
  uint32_t       *Files;
  uint32_t       *Bytes;
  int             Recurse;
} EXT4_COUNT_CTX;

static int Ext4CountCb(void *vctx, const char *name, uint32_t ino, int is_dir) {
  EXT4_COUNT_CTX *cc = (EXT4_COUNT_CTX *)vctx;
  if (is_dir) {
    if (cc->Recurse) {
      EXT4_COUNT_CTX sub = *cc;
      sub.WildPat = "*";
      (void)MtkExt4RoListDir(cc->Fs, ino, Ext4CountCb, &sub);
    }
  } else if (MatchWildcardCI(cc->WildPat, name)) {
    MTK_EXT4_STAT st;
    *(cc->Files) += 1u;
    if (MtkExt4RoStatInode(cc->Fs, ino, &st)) {
      *(cc->Bytes) += (uint32_t)st.Size;
    }
  }
  return 1;
}

static void Ext4CountPath(const char *rel, uint32_t *out_files, uint32_t *out_bytes, int recurse) {
  MTK_EXT4_RO_FS *fs = NULL;
  MTK_EXT4_STAT st;
  char dir_rel[160];
  const char *wild = "*";
  int slash = -1, i, has_wild = 0;

  if (!gUfsActive || !rel) return;
  for (i = 0; rel[i]; ++i) {
    if (rel[i] == '*' || rel[i] == '?') has_wild = 1;
    if (rel[i] == '\\') slash = i;
  }
  if (has_wild) {
    if (slash >= 0) {
      lstrcpynA(dir_rel, rel, (slash + 1 < (int)sizeof(dir_rel)) ? (slash + 1) : (int)sizeof(dir_rel));
      wild = rel + slash + 1;
    } else {
      lstrcpynA(dir_rel, ".", sizeof(dir_rel));
      wild = rel;
    }
  } else {
    lstrcpynA(dir_rel, rel, sizeof(dir_rel));
  }
  if (!RoLookupExt4(dir_rel, &fs, &st)) return;
  if (st.IsReg) {
    *out_files += 1u;
    *out_bytes += (uint32_t)st.Size;
  } else if (st.IsDir) {
    EXT4_COUNT_CTX cc;
    cc.Fs      = fs;
    cc.WildPat = wild;
    cc.Files   = out_files;
    cc.Bytes   = out_bytes;
    cc.Recurse = recurse;
    (void)MtkExt4RoListDir(fs, st.Ino, Ext4CountCb, &cc);
  }
}

static void CountDirTree(const char *dir_pat, uint32_t *out_files, uint32_t *out_bytes, int recurse) {
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA(dir_pat, &fd);
  char base[MTK_MD_FSD_PATH_CAP];
  int slash = -1, i;
  if (h == INVALID_HANDLE_VALUE) return;
  lstrcpynA(base, dir_pat, sizeof(base));
  for (i = 0; base[i]; ++i) if (base[i] == '\\') slash = i;
  if (slash >= 0) base[slash + 1] = 0;
  do {
    if (lstrcmpA(fd.cFileName, ".") == 0 || lstrcmpA(fd.cFileName, "..") == 0) continue;
    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
      if (recurse) {
        char sub[MTK_MD_FSD_PATH_CAP];
        lstrcpynA(sub, base, sizeof(sub));
        if (lstrlenA(sub) + lstrlenA(fd.cFileName) + 4 < (int)sizeof(sub)) {
          lstrcatA(sub, fd.cFileName);
          lstrcatA(sub, "\\*");
          CountDirTree(sub, out_files, out_bytes, 1);
        }
      }
    } else {
      *out_files += 1u;
      *out_bytes += fd.nFileSizeLow;
    }
  } while (FindNextFileA(h, &fd));
  FindClose(h);
}

static void XDeleteTree(const char *path) {
  DWORD attr = GetFileAttributesA(path);
  char pat[MTK_MD_FSD_PATH_CAP], sub[MTK_MD_FSD_PATH_CAP];
  WIN32_FIND_DATAA fd;
  HANDLE h;
  if (attr == INVALID_FILE_ATTRIBUTES) return;
  if ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0u) { DeleteFileA(path); return; }
  lstrcpynA(pat, path, sizeof(pat));
  lstrcatA(pat, "\\*");
  h = FindFirstFileA(pat, &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (lstrcmpA(fd.cFileName, ".") == 0 || lstrcmpA(fd.cFileName, "..") == 0) continue;
      lstrcpynA(sub, path, sizeof(sub));
      lstrcatA(sub, "\\");
      lstrcatA(sub, fd.cFileName);
      XDeleteTree(sub);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
  }
  RemoveDirectoryA(path);
}

static __declspec(noinline) int HandleFsPacket(const uint8_t *req, uint32_t req_len,
                          uint8_t *resp, uint32_t resp_cap, uint32_t *out_len) {
  MTK_CCCI_HEADER hdr;
  uint32_t op_id = 0u, argc = 0u;
  MTK_CCCI_LV_ARG in_args[8], out_args[4];
  uint32_t out_argc = 0u;
  uint8_t r0[4], r1[4], r2[4], r8[8];
  static uint8_t io_buf[16384];
  static uint8_t disk_info[84];
  static uint8_t dir_entry[52];
  static uint8_t hint_buf[8];
  static uint8_t file_detail[24];
  static uint8_t fname_buf[520];

  if (!MtkCcciLvParse(req, req_len, &hdr, &op_id, in_args, 8u, &argc)) return 0;
  wr_le32(r0, (uint32_t)MTK_MD_FS_NO_ERROR);
  wr_le32(r1, 0u);
  wr_le32(r2, 0u);

  switch (op_id) {
    case MTK_MD_FS_OP_GETDRIVE:
      /* MTK Drive Z (0x5A = 'Z') */
      wr_le32(r0, (uint32_t)'Z');
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;

    case MTK_MD_FS_OP_GETCLUSTERSIZE:
      wr_le32(r0, 4096u);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;

    case MTK_MD_FS_OP_GETDISKINFO: {
      uint32_t i;
      for (i = 0u; i < 84u; ++i) disk_info[i] = 0u;
      /* Verified against MT6789/vendor_a/bin/ccci_fsd FS_CCCI_GetDiskInfo (0x15950) */
      wr_le32(disk_info + 0x30u, 512u);      /* BytesPerSector / field +0x30 */
      wr_le32(disk_info + 0x34u, 8u);        /* SectorsPerCluster = 4096 >> 9 */
      wr_le32(disk_info + 0x38u, 0x40000u);  /* TotalClusters (1 GiB @ 4KB/cluster) */
      wr_le32(disk_info + 0x40u, 512u);      /* FreeClusters / field +0x40 */
      TraceFsOp(op_id, "Z:", 0u, MTK_MD_FS_NO_ERROR);
      wr_le32(r0, (uint32_t)MTK_MD_FS_NO_ERROR);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_args[1].data = disk_info; out_args[1].len = 84u;
      out_argc = 2u;
      break;
    }

    case MTK_MD_FS_OP_CLEARDISKFLAG:
    case MTK_MD_FS_OP_SETDISKFLAG:
    case MTK_MD_FS_OP_SHUTDOWN:
    case MTK_MD_FS_OP_LOCKFAT:
    case MTK_MD_FS_OP_UNLOCKALL:
      wr_le32(r0, (uint32_t)MTK_MD_FS_NO_ERROR);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;

    case MTK_MD_FS_OP_OPEN:
    case MTK_MD_FS_OP_OPENHINT: {
      char rel[160], ov_path[MTK_MD_FSD_PATH_CAP], ro_path[MTK_MD_FSD_PATH_CAP];
      uint32_t flags = (argc >= 2u && in_args[1].len >= 4u) ? rd_le32(in_args[1].data) : 0u;
      /* MTK FS_Open flags: FS_READ_ONLY=0x100, FS_CREATE=0x10000, FS_CREATE_ALWAYS=0x20000 */
      int want_write  = ((flags & 0x00000100u) == 0u) ? 1 : 0;
      int want_create = ((flags & 0x00030000u) != 0u) ? 1 : 0;
      DWORD disp = ((flags & 0x00020000u) != 0u) ? CREATE_ALWAYS
                     : (want_create ? OPEN_ALWAYS : OPEN_EXISTING);
      int slot = -1;
      uint32_t s;
      HANDLE fh = INVALID_HANDLE_VALUE;
      int32_t rc_out = MTK_MD_FS_FILE_NOT_FOUND;

      if (argc < 1u || !SanitizeMtkPath(in_args[0].data, in_args[0].len, rel, sizeof(rel))) {
        TraceFsOp(op_id, "(invalid)", flags, MTK_MD_FS_ACCESS_DENIED);
        wr_le32(r0, (uint32_t)MTK_MD_FS_ACCESS_DENIED);
        out_args[0].data = r0; out_args[0].len = 4u; out_argc = 1u;
        break;
      }
      for (s = 0u; s < MTK_MD_FSD_MAX_HANDLES; ++s) {
        if (!gHandles[s].InUse) { slot = (int)s; break; }
      }
      if (slot < 0) {
        TraceFsOp(op_id, rel, flags, MTK_MD_FS_FUNC_FAIL);
        wr_le32(r0, (uint32_t)MTK_MD_FS_FUNC_FAIL);
        out_args[0].data = r0; out_args[0].len = 4u; out_argc = 1u;
        break;
      }
      JoinPath(gOverlay, rel, ov_path, sizeof(ov_path));
      JoinPath(gRoRoot,  rel, ro_path, sizeof(ro_path));

      /* Copy-on-write: overlay first, else fall back to read-only snapshot;
       * NEVER create a 0-byte file unless MD explicitly passed FS_CREATE / FS_CREATE_ALWAYS!
       * Support FS_OPEN_DIR (0x800) via FILE_FLAG_BACKUP_SEMANTICS (matching POSIX open() on dirs). */
      {
        int open_dir = ((flags & 0x00000800u) != 0u) ? 1 : 0;
        DWORD ov_attr = GetFileAttributesA(ov_path);
        DWORD ro_attr = (!IsWhiteout(rel)) ? RoGetAttr(rel, ro_path) : INVALID_FILE_ATTRIBUTES;
        int opened_ext4 = 0;
        MTK_EXT4_RO_FS *ext4_fs = NULL;
        MTK_EXT4_STAT ext4_st;

        if (!open_dir &&
            ((ov_attr != INVALID_FILE_ATTRIBUTES && (ov_attr & FILE_ATTRIBUTE_DIRECTORY) != 0u) ||
             (ov_attr == INVALID_FILE_ATTRIBUTES && ro_attr != INVALID_FILE_ATTRIBUTES &&
              (ro_attr & FILE_ATTRIBUTE_DIRECTORY) != 0u))) {
          open_dir = 1;
        }
        if (open_dir) {
          want_write = 0;
          if (ov_attr != INVALID_FILE_ATTRIBUTES && (ov_attr & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
            fh = CreateFileA(ov_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
          } else if (ro_attr != INVALID_FILE_ATTRIBUTES && (ro_attr & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
            if (gUfsActive) {
              if (RoLookupExt4(rel, &ext4_fs, &ext4_st) && ext4_st.IsDir) opened_ext4 = 1;
            } else {
              fh = CreateFileA(ro_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
            }
          }
        } else if (want_write) {
          int ov_exists = (ov_attr != INVALID_FILE_ATTRIBUTES);
          int ro_exists = (ro_attr != INVALID_FILE_ATTRIBUTES);
          if (ov_exists || ro_exists || want_create) {
            EnsureParentDirs(ov_path);
            if (!ov_exists && ro_exists && (flags & 0x00020000u) == 0u) {
              (void)RoCopyToOverlay(rel, ro_path, ov_path);
            }
            fh = CreateFileA(ov_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                             NULL, disp, FILE_ATTRIBUTE_NORMAL, NULL);
            if (fh != INVALID_HANDLE_VALUE) {
              ClearWhiteout(rel);
            }
          }
        } else {
          fh = CreateFileA(ov_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
          if (fh == INVALID_HANDLE_VALUE && !IsWhiteout(rel)) {
            if (gUfsActive) {
              if (RoLookupExt4(rel, &ext4_fs, &ext4_st) && ext4_st.IsReg) opened_ext4 = 1;
            } else {
              fh = CreateFileA(ro_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            }
          }
        }

        if (opened_ext4) {
          gHandles[slot].Handle    = INVALID_HANDLE_VALUE;
          gHandles[slot].InUse     = 1;
          gHandles[slot].Writable  = 0;
          gHandles[slot].IsExt4    = 1;
          gHandles[slot].Ext4IsDir = ext4_st.IsDir ? 1 : 0;
          gHandles[slot].Ext4Fs    = ext4_fs;
          gHandles[slot].Ext4Ino   = ext4_st.Ino;
          gHandles[slot].Ext4Size  = (uint32_t)ext4_st.Size;
          gHandles[slot].Ext4Pos   = 0u;
          rc_out = slot + 1;
          wr_le32(r0, (uint32_t)rc_out);
        } else if (fh == INVALID_HANDLE_VALUE) {
          rc_out = MTK_MD_FS_FILE_NOT_FOUND;
          wr_le32(r0, (uint32_t)rc_out);
        } else {
          gHandles[slot].Handle    = fh;
          gHandles[slot].InUse     = 1;
          gHandles[slot].Writable  = want_write;
          gHandles[slot].IsExt4    = 0;
          gHandles[slot].Ext4IsDir = 0;
          gHandles[slot].Ext4Fs    = NULL;
          gHandles[slot].Ext4Ino   = 0u;
          gHandles[slot].Ext4Size  = 0u;
          gHandles[slot].Ext4Pos   = 0u;
          rc_out = slot + 1;
          wr_le32(r0, (uint32_t)rc_out);
        }
      }
      TraceFsOp(op_id, rel, flags, rc_out);
      out_args[0].data = r0; out_args[0].len = 4u;
      if (op_id == MTK_MD_FS_OP_OPENHINT) {
        uint32_t i;
        for (i = 0u; i < 8u; ++i) {
          hint_buf[i] = (argc >= 3u && in_args[2].len >= 8u) ? in_args[2].data[i] : 0u;
        }
        out_args[1].data = hint_buf; out_args[1].len = 8u;
        out_argc = 2u;
      } else {
        out_argc = 1u;
      }
      break;
    }

    case MTK_MD_FS_OP_CREATEDIR: {
      char rel[160], ov_path[MTK_MD_FSD_PATH_CAP];
      int32_t rc_out = MTK_MD_FS_NO_ERROR;
      if (argc < 1u || !SanitizeMtkPath(in_args[0].data, in_args[0].len, rel, sizeof(rel))) {
        rc_out = MTK_MD_FS_ACCESS_DENIED;
      } else {
        InvalidateRoCache();
        JoinPath(gOverlay, rel, ov_path, sizeof(ov_path));
        EnsureParentDirs(ov_path);
        if (!CreateDirectoryA(ov_path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
          rc_out = MTK_MD_FS_FUNC_FAIL;
        }
      }
      TraceFsOp(op_id, (rc_out == MTK_MD_FS_ACCESS_DENIED) ? "(invalid)" : rel, 0u, rc_out);
      wr_le32(r0, (uint32_t)rc_out);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
    }

    case MTK_MD_FS_OP_REMOVEDIR: {
      char rel[160], ov_path[MTK_MD_FSD_PATH_CAP];
      int32_t rc_out = MTK_MD_FS_NO_ERROR;
      if (argc < 1u || !SanitizeMtkPath(in_args[0].data, in_args[0].len, rel, sizeof(rel))) {
        rc_out = MTK_MD_FS_ACCESS_DENIED;
      } else {
        InvalidateRoCache();
        JoinPath(gOverlay, rel, ov_path, sizeof(ov_path));
        if (!RemoveDirectoryA(ov_path) && GetLastError() != ERROR_FILE_NOT_FOUND &&
            GetLastError() != ERROR_PATH_NOT_FOUND) {
          rc_out = MTK_MD_FS_FILE_NOT_FOUND;
        }
      }
      TraceFsOp(op_id, (rc_out == MTK_MD_FS_ACCESS_DENIED) ? "(invalid)" : rel, 0u, rc_out);
      wr_le32(r0, (uint32_t)rc_out);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
    }

    case MTK_MD_FS_OP_RENAME:
    case MTK_MD_FS_OP_MOVE: {
      char rel1[160], rel2[160], ov1[MTK_MD_FSD_PATH_CAP], ro1[MTK_MD_FSD_PATH_CAP], ov2[MTK_MD_FSD_PATH_CAP];
      int32_t rc_out = MTK_MD_FS_FILE_NOT_FOUND;
      if (argc < 2u ||
          !SanitizeMtkPath(in_args[0].data, in_args[0].len, rel1, sizeof(rel1)) ||
          !SanitizeMtkPath(in_args[1].data, in_args[1].len, rel2, sizeof(rel2))) {
        rc_out = MTK_MD_FS_ACCESS_DENIED;
      } else {
        JoinPath(gOverlay, rel1, ov1, sizeof(ov1));
        JoinPath(gRoRoot,  rel1, ro1, sizeof(ro1));
        JoinPath(gOverlay, rel2, ov2, sizeof(ov2));
        EnsureParentDirs(ov2);
        if (GetFileAttributesA(ov1) == INVALID_FILE_ATTRIBUTES &&
            !IsWhiteout(rel1) &&
            RoGetAttr(rel1, ro1) != INVALID_FILE_ATTRIBUTES) {
          EnsureParentDirs(ov1);
          (void)RoCopyToOverlay(rel1, ro1, ov1);
        }
        if (MoveFileExA(ov1, ov2, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
          AddWhiteout(rel1);
          ClearWhiteout(rel2);
          rc_out = MTK_MD_FS_NO_ERROR;
        }
      }
      TraceFsOp(op_id, (rc_out == MTK_MD_FS_ACCESS_DENIED) ? "(invalid)" : rel1, 0u, rc_out);
      wr_le32(r0, (uint32_t)rc_out);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
    }

    case MTK_MD_FS_OP_GETFOLDERSIZE:
    case MTK_MD_FS_OP_COUNT: {
      char rel[160], ov_pat[MTK_MD_FSD_PATH_CAP], ro_pat[MTK_MD_FSD_PATH_CAP];
      uint32_t flags = (argc >= 2u && in_args[1].len >= 4u) ? rd_le32(in_args[1].data) : 0u;
      uint32_t files = 0u, bytes = 0u;
      int32_t rc_out = MTK_MD_FS_ACCESS_DENIED;
      if (argc >= 1u && SanitizeMtkPathEx(in_args[0].data, in_args[0].len, rel, sizeof(rel), 1)) {
        JoinPath(gOverlay, rel, ov_pat, sizeof(ov_pat));
        JoinPath(gRoRoot,  rel, ro_pat, sizeof(ro_pat));
        if (op_id == MTK_MD_FS_OP_GETFOLDERSIZE) {
          if (GetFileAttributesA(ov_pat) != INVALID_FILE_ATTRIBUTES &&
              (GetFileAttributesA(ov_pat) & FILE_ATTRIBUTE_DIRECTORY)) {
            lstrcatA(ov_pat, "\\*");
          }
          if (gUfsActive) {
            Ext4CountPath(rel, &files, &bytes, 1);
          } else {
            if (GetFileAttributesA(ro_pat) != INVALID_FILE_ATTRIBUTES &&
                (GetFileAttributesA(ro_pat) & FILE_ATTRIBUTE_DIRECTORY)) {
              lstrcatA(ro_pat, "\\*");
            }
            CountDirTree(ro_pat, &files, &bytes, 1);
          }
          CountDirTree(ov_pat, &files, &bytes, 1);
          rc_out = (int32_t)bytes;
        } else {
          if (gUfsActive) {
            Ext4CountPath(rel, &files, &bytes, (flags & 1u) != 0u ? 1 : 0);
          } else {
            CountDirTree(ro_pat, &files, &bytes, (flags & 1u) != 0u ? 1 : 0);
          }
          CountDirTree(ov_pat, &files, &bytes, (flags & 1u) != 0u ? 1 : 0);
          rc_out = (int32_t)files;
        }
      }
      TraceFsOp(op_id, (rc_out == MTK_MD_FS_ACCESS_DENIED) ? "(invalid)" : rel, flags, rc_out);
      wr_le32(r0, (uint32_t)rc_out);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
    }

    case MTK_MD_FS_OP_XDELETE: {
      char rel[160], ov_path[MTK_MD_FSD_PATH_CAP];
      uint32_t flags = (argc >= 2u && in_args[1].len >= 4u) ? rd_le32(in_args[1].data) : 0u;
      int32_t rc_out = MTK_MD_FS_NO_ERROR;
      if (argc < 1u || !SanitizeMtkPath(in_args[0].data, in_args[0].len, rel, sizeof(rel))) {
        rc_out = MTK_MD_FS_ACCESS_DENIED;
      } else {
        InvalidateRoCache();
        JoinPath(gOverlay, rel, ov_path, sizeof(ov_path));
        XDeleteTree(ov_path);
      }
      TraceFsOp(op_id, (rc_out == MTK_MD_FS_ACCESS_DENIED) ? "(invalid)" : rel, flags, rc_out);
      wr_le32(r0, (uint32_t)rc_out);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
    }

    case MTK_MD_FS_OP_FINDFIRST: {
      char rel[160], ov_pat[MTK_MD_FSD_PATH_CAP], ro_pat[MTK_MD_FSD_PATH_CAP];
      uint32_t max_len = (argc >= 4u && in_args[3].len >= 4u) ? rd_le32(in_args[3].data) : 256u;
      uint32_t i, flen = 2u;
      int slot = -1;
      int32_t rc_out = MTK_MD_FS_PATH_NOT_FOUND;
      WIN32_FIND_DATAA fd;
      for (i = 0u; i < 52u; ++i) dir_entry[i] = 0u;
      fname_buf[0] = 0u; fname_buf[1] = 0u;
      if (argc < 1u || !SanitizeMtkPathEx(in_args[0].data, in_args[0].len, rel, sizeof(rel), 1)) {
        rc_out = MTK_MD_FS_ACCESS_DENIED;
      } else {
        for (i = 0u; i < MTK_MD_FSD_MAX_FINDS; ++i) {
          if (!gFinds[i].InUse) { slot = (int)i; break; }
        }
        if (slot >= 0) {
          MTK_MD_FSD_FIND_SLOT *fs = &gFinds[slot];
          int slash = -1, k;
          JoinPath(gOverlay, rel, ov_pat, sizeof(ov_pat));
          JoinPath(gRoRoot,  rel, ro_pat, sizeof(ro_pat));
          fs->InUse = 1;
          fs->Phase = 0;
          fs->MaxLen = max_len;
          fs->SeenCount = 0u;
          fs->Ext4Count = 0u;
          fs->Ext4Idx = 0u;
          fs->Ext4Loaded = 0;
          lstrcpynA(fs->Pat2, ro_pat, sizeof(fs->Pat2));
          lstrcpynA(fs->RelDir, rel, sizeof(fs->RelDir));
          for (k = 0; fs->RelDir[k]; ++k) if (fs->RelDir[k] == '\\') slash = k;
          if (slash >= 0) {
            lstrcpynA(fs->WildPat, fs->RelDir + slash + 1, sizeof(fs->WildPat));
            fs->RelDir[slash] = 0;
          } else {
            lstrcpynA(fs->WildPat, fs->RelDir, sizeof(fs->WildPat));
            fs->RelDir[0] = 0;
          }
          fs->H1 = FindFirstFileA(ov_pat, &fs->Fd);
          fs->H2 = INVALID_HANDLE_VALUE;
          if (NextCombinedEntry(fs, &fd)) {
            uint32_t name_cap = (max_len > 0u && max_len * 2u < sizeof(fname_buf)) ? (max_len * 2u) : (uint32_t)sizeof(fname_buf);
            if (name_cap < 2u) name_cap = 2u;
            FillDosDirEntry(&fd, max_len, dir_entry);
            flen = AsciiToUtf16(fd.cFileName, fname_buf, name_cap);
            rc_out = slot + 1;
          } else {
            if (fs->H1 != INVALID_HANDLE_VALUE) FindClose(fs->H1);
            if (fs->H2 != INVALID_HANDLE_VALUE) FindClose(fs->H2);
            fs->InUse = 0;
            rc_out = MTK_MD_FS_PATH_NOT_FOUND;
          }
        } else {
          rc_out = MTK_MD_FS_FUNC_FAIL;
        }
      }
      TraceFsOp(op_id, (rc_out == MTK_MD_FS_ACCESS_DENIED) ? "(invalid)" : rel, max_len, rc_out);
      wr_le32(r0, (uint32_t)rc_out);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_args[1].data = dir_entry; out_args[1].len = 52u;
      out_args[2].data = fname_buf; out_args[2].len = flen;
      out_argc = 3u;
      break;
    }

    case MTK_MD_FS_OP_FINDNEXT: {
      uint32_t hidx = (argc >= 1u && in_args[0].len >= 4u) ? rd_le32(in_args[0].data) : 0u;
      uint32_t max_len = (argc >= 2u && in_args[1].len >= 4u) ? rd_le32(in_args[1].data) : 256u;
      uint32_t i, flen = 2u;
      int32_t rc_out = MTK_MD_FS_PATH_NOT_FOUND;
      WIN32_FIND_DATAA fd;
      for (i = 0u; i < 52u; ++i) dir_entry[i] = 0u;
      fname_buf[0] = 0u; fname_buf[1] = 0u;
      if (hidx >= 1u && hidx <= MTK_MD_FSD_MAX_FINDS && gFinds[hidx - 1u].InUse) {
        if (NextCombinedEntry(&gFinds[hidx - 1u], &fd)) {
          uint32_t eff_max = (max_len > 0u) ? max_len : gFinds[hidx - 1u].MaxLen;
          uint32_t name_cap = (eff_max > 0u && eff_max * 2u < sizeof(fname_buf)) ? (eff_max * 2u) : (uint32_t)sizeof(fname_buf);
          if (name_cap < 2u) name_cap = 2u;
          FillDosDirEntry(&fd, eff_max, dir_entry);
          flen = AsciiToUtf16(fd.cFileName, fname_buf, name_cap);
          rc_out = MTK_MD_FS_NO_ERROR;
        }
      } else {
        rc_out = MTK_MD_FS_INVALID_HANDLE;
      }
      wr_le32(r0, (uint32_t)rc_out);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_args[1].data = dir_entry; out_args[1].len = 52u;
      out_args[2].data = fname_buf; out_args[2].len = flen;
      out_argc = 3u;
      break;
    }

    case MTK_MD_FS_OP_FINDCLOSE: {
      uint32_t hidx = (argc >= 1u && in_args[0].len >= 4u) ? rd_le32(in_args[0].data) : 0u;
      if (hidx >= 1u && hidx <= MTK_MD_FSD_MAX_FINDS && gFinds[hidx - 1u].InUse) {
        if (gFinds[hidx - 1u].H1 != INVALID_HANDLE_VALUE) FindClose(gFinds[hidx - 1u].H1);
        if (gFinds[hidx - 1u].H2 != INVALID_HANDLE_VALUE) FindClose(gFinds[hidx - 1u].H2);
        gFinds[hidx - 1u].InUse = 0;
        wr_le32(r0, (uint32_t)MTK_MD_FS_NO_ERROR);
      } else {
        wr_le32(r0, (uint32_t)MTK_MD_FS_INVALID_HANDLE);
      }
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
    }

    case MTK_MD_FS_OP_GETATTRIBUTES: {
      char rel[160], ov_path[MTK_MD_FSD_PATH_CAP], ro_path[MTK_MD_FSD_PATH_CAP];
      DWORD attr = INVALID_FILE_ATTRIBUTES;
      int32_t rc_out = MTK_MD_FS_FILE_NOT_FOUND;
      if (argc < 1u || !SanitizeMtkPath(in_args[0].data, in_args[0].len, rel, sizeof(rel))) {
        rc_out = MTK_MD_FS_ACCESS_DENIED;
      } else {
        InvalidateRoCache();
        JoinPath(gOverlay, rel, ov_path, sizeof(ov_path));
        JoinPath(gRoRoot,  rel, ro_path, sizeof(ro_path));
        attr = GetFileAttributesA(ov_path);
        if (attr == INVALID_FILE_ATTRIBUTES && !IsWhiteout(rel)) {
          attr = RoGetAttr(rel, ro_path);
        }
        if (attr != INVALID_FILE_ATTRIBUTES) {
          rc_out = ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0u) ? 0x10 : 0x20;
        }
      }
      TraceFsOp(op_id, (rc_out == MTK_MD_FS_ACCESS_DENIED) ? "(invalid)" : rel, 0u, rc_out);
      wr_le32(r0, (uint32_t)rc_out);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
    }

    case MTK_MD_FS_OP_DELETE: {
      char rel[160], ov_path[MTK_MD_FSD_PATH_CAP], ro_path[MTK_MD_FSD_PATH_CAP];
      int32_t rc_out = MTK_MD_FS_NO_ERROR;
      if (argc < 1u || !SanitizeMtkPath(in_args[0].data, in_args[0].len, rel, sizeof(rel))) {
        rc_out = MTK_MD_FS_ACCESS_DENIED;
      } else {
        /* Strictly delete inside overlay only; whiteout RO snapshot files without touching RO/UFS */
        int ov_exists, ro_exists;
        JoinPath(gOverlay, rel, ov_path, sizeof(ov_path));
        JoinPath(gRoRoot,  rel, ro_path, sizeof(ro_path));
        ov_exists = (GetFileAttributesA(ov_path) != INVALID_FILE_ATTRIBUTES);
        ro_exists = (!IsWhiteout(rel) && RoGetAttr(rel, ro_path) != INVALID_FILE_ATTRIBUTES);
        if (ov_exists) {
          SetFileAttributesA(ov_path, FILE_ATTRIBUTE_NORMAL);
          if (!DeleteFileA(ov_path)) rc_out = MTK_MD_FS_FUNC_FAIL;
        }
        if (ro_exists) {
          AddWhiteout(rel);
        } else if (!ov_exists) {
          rc_out = MTK_MD_FS_FILE_NOT_FOUND;
        }
      }
      TraceFsOp(op_id, (rc_out == MTK_MD_FS_ACCESS_DENIED) ? "(invalid)" : rel, 0u, rc_out);
      wr_le32(r0, (uint32_t)rc_out);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
    }

    case MTK_MD_FS_OP_RESTORE: {
      char rel[160], ov_path[MTK_MD_FSD_PATH_CAP], ro_path[MTK_MD_FSD_PATH_CAP];
      int32_t rc_out = MTK_MD_FS_FILE_NOT_FOUND;
      if (argc < 1u || !SanitizeMtkPath(in_args[0].data, in_args[0].len, rel, sizeof(rel))) {
        rc_out = MTK_MD_FS_ACCESS_DENIED;
      } else {
        InvalidateRoCache();
        JoinPath(gOverlay, rel, ov_path, sizeof(ov_path));
        JoinPath(gRoRoot,  rel, ro_path, sizeof(ro_path));
        if (RoGetAttr(rel, ro_path) != INVALID_FILE_ATTRIBUTES) {
          SetFileAttributesA(ov_path, FILE_ATTRIBUTE_NORMAL);
          DeleteFileA(ov_path);
          ClearWhiteout(rel);
          rc_out = MTK_MD_FS_NO_ERROR;
        }
      }
      TraceFsOp(op_id, (rc_out == MTK_MD_FS_ACCESS_DENIED) ? "(invalid)" : rel, 0u, rc_out);
      wr_le32(r0, (uint32_t)rc_out);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
    }

    case MTK_MD_FS_OP_READ: {
      uint32_t hidx = (argc >= 1u && in_args[0].len >= 4u) ? rd_le32(in_args[0].data) : 0u;
      uint32_t want = (argc >= 2u && in_args[1].len >= 4u) ? rd_le32(in_args[1].data) : 0u;
      DWORD got = 0;
      if (hidx < 1u || hidx > MTK_MD_FSD_MAX_HANDLES || !gHandles[hidx - 1u].InUse) {
        wr_le32(r0, (uint32_t)MTK_MD_FS_INVALID_HANDLE);
        out_args[0].data = r0; out_args[0].len = 4u; out_argc = 1u;
        break;
      }
      if (want > sizeof(io_buf)) want = (uint32_t)sizeof(io_buf);
      if (gHandles[hidx - 1u].IsExt4) {
        uint32_t egot = 0u;
        MTK_MD_FSD_SLOT *sl = &gHandles[hidx - 1u];
        if (sl->Ext4IsDir || !MtkExt4RoReadFile(sl->Ext4Fs, sl->Ext4Ino, sl->Ext4Pos, io_buf, want, &egot)) {
          wr_le32(r0, (uint32_t)MTK_MD_FS_FUNC_FAIL);
          out_args[0].data = r0; out_args[0].len = 4u; out_argc = 1u;
        } else {
          sl->Ext4Pos += egot;
          wr_le32(r0, (uint32_t)MTK_MD_FS_NO_ERROR);
          wr_le32(r1, egot);
          out_args[0].data = r0; out_args[0].len = 4u;
          out_args[1].data = r1; out_args[1].len = 4u;
          out_args[2].data = io_buf; out_args[2].len = egot;
          out_argc = 3u;
        }
      } else if (!ReadFile(gHandles[hidx - 1u].Handle, io_buf, want, &got, NULL)) {
        wr_le32(r0, (uint32_t)MTK_MD_FS_FUNC_FAIL);
        out_args[0].data = r0; out_args[0].len = 4u; out_argc = 1u;
      } else {
        wr_le32(r0, (uint32_t)MTK_MD_FS_NO_ERROR);
        wr_le32(r1, got);
        out_args[0].data = r0; out_args[0].len = 4u;
        out_args[1].data = r1; out_args[1].len = 4u;
        out_args[2].data = io_buf; out_args[2].len = got;
        out_argc = 3u;
      }
      break;
    }

    case MTK_MD_FS_OP_WRITE: {
      uint32_t hidx = (argc >= 1u && in_args[0].len >= 4u) ? rd_le32(in_args[0].data) : 0u;
      uint32_t wlen = (argc >= 3u && in_args[2].len >= 4u) ? rd_le32(in_args[2].data)
                        : ((argc >= 2u) ? in_args[1].len : 0u);
      DWORD written = 0;
      if (argc >= 2u && wlen > in_args[1].len) wlen = in_args[1].len;
      if (hidx < 1u || hidx > MTK_MD_FSD_MAX_HANDLES || !gHandles[hidx - 1u].InUse || !gHandles[hidx - 1u].Writable) {
        TraceFsOp(op_id, "(write-denied)", hidx, MTK_MD_FS_ACCESS_DENIED);
        wr_le32(r0, (uint32_t)MTK_MD_FS_ACCESS_DENIED);
        out_args[0].data = r0; out_args[0].len = 4u; out_argc = 1u;
        break;
      }
      if (argc >= 2u && WriteFile(gHandles[hidx - 1u].Handle, in_args[1].data, wlen, &written, NULL)) {
        InvalidateRoCache();
        if (wlen > MTK_MD_FSD_CHUNK_BYTES) {
          TraceFsOp(op_id, "(write-multi)", wlen, (int32_t)written);
        }
        wr_le32(r0, (uint32_t)MTK_MD_FS_NO_ERROR);
        wr_le32(r1, written);
        out_args[0].data = r0; out_args[0].len = 4u;
        out_args[1].data = r1; out_args[1].len = 4u;
        out_argc = 2u;
      } else {
        TraceFsOp(op_id, "(write-fail)", wlen, MTK_MD_FS_FUNC_FAIL);
        wr_le32(r0, (uint32_t)MTK_MD_FS_FUNC_FAIL);
        out_args[0].data = r0; out_args[0].len = 4u; out_argc = 1u;
      }
      break;
    }

    case MTK_MD_FS_OP_SEEK: {
      uint32_t hidx   = (argc >= 1u && in_args[0].len >= 4u) ? rd_le32(in_args[0].data) : 0u;
      int32_t  offset = (argc >= 2u && in_args[1].len >= 4u) ? (int32_t)rd_le32(in_args[1].data) : 0;
      uint32_t whence = (argc >= 3u && in_args[2].len >= 4u) ? rd_le32(in_args[2].data) : 0u;
      DWORD method = (whence == 1u) ? FILE_CURRENT : (whence == 2u ? FILE_END : FILE_BEGIN);
      DWORD pos;
      if (hidx < 1u || hidx > MTK_MD_FSD_MAX_HANDLES || !gHandles[hidx - 1u].InUse) {
        wr_le32(r0, (uint32_t)MTK_MD_FS_INVALID_HANDLE);
      } else if (gHandles[hidx - 1u].IsExt4) {
        MTK_MD_FSD_SLOT *sl = &gHandles[hidx - 1u];
        int64_t base = (whence == 1u) ? (int64_t)sl->Ext4Pos : ((whence == 2u) ? (int64_t)sl->Ext4Size : 0LL);
        int64_t np = base + (int64_t)offset;
        if (np < 0LL) {
          wr_le32(r0, (uint32_t)MTK_MD_FS_FUNC_FAIL);
        } else {
          if (np > (int64_t)sl->Ext4Size) np = (int64_t)sl->Ext4Size;
          sl->Ext4Pos = (uint32_t)np;
          wr_le32(r0, sl->Ext4Pos);
        }
      } else {
        pos = SetFilePointer(gHandles[hidx - 1u].Handle, (LONG)offset, NULL, method);
        wr_le32(r0, (pos == INVALID_SET_FILE_POINTER) ? (uint32_t)MTK_MD_FS_FUNC_FAIL : pos);
      }
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
    }

    case MTK_MD_FS_OP_GETFILESIZE: {
      uint32_t hidx = (argc >= 1u && in_args[0].len >= 4u) ? rd_le32(in_args[0].data) : 0u;
      DWORD fsz;
      if (hidx < 1u || hidx > MTK_MD_FSD_MAX_HANDLES || !gHandles[hidx - 1u].InUse) {
        wr_le32(r0, (uint32_t)MTK_MD_FS_INVALID_HANDLE);
        out_args[0].data = r0; out_args[0].len = 4u; out_argc = 1u;
      } else {
        fsz = gHandles[hidx - 1u].IsExt4 ? (DWORD)gHandles[hidx - 1u].Ext4Size
                                         : GetFileSize(gHandles[hidx - 1u].Handle, NULL);
        wr_le32(r0, (uint32_t)MTK_MD_FS_NO_ERROR);
        wr_le32(r1, fsz);
        out_args[0].data = r0; out_args[0].len = 4u;
        out_args[1].data = r1; out_args[1].len = 4u;
        out_argc = 2u;
      }
      break;
    }

    case MTK_MD_FS_OP_CLOSE: {
      uint32_t hidx = (argc >= 1u && in_args[0].len >= 4u) ? rd_le32(in_args[0].data) : 0u;
      if (hidx >= 1u && hidx <= MTK_MD_FSD_MAX_HANDLES && gHandles[hidx - 1u].InUse) {
        if (!gHandles[hidx - 1u].IsExt4 && gHandles[hidx - 1u].Handle != INVALID_HANDLE_VALUE) {
          CloseHandle(gHandles[hidx - 1u].Handle);
        }
        gHandles[hidx - 1u].Handle = INVALID_HANDLE_VALUE;
        gHandles[hidx - 1u].InUse = 0;
        gHandles[hidx - 1u].IsExt4 = 0;
        wr_le32(r0, (uint32_t)MTK_MD_FS_NO_ERROR);
      } else {
        wr_le32(r0, (uint32_t)MTK_MD_FS_INVALID_HANDLE);
      }
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
    }

    case MTK_MD_FS_OP_CLOSEALL: {
      uint32_t s;
      for (s = 0u; s < MTK_MD_FSD_MAX_HANDLES; ++s) {
        if (gHandles[s].InUse) {
          if (!gHandles[s].IsExt4 && gHandles[s].Handle != INVALID_HANDLE_VALUE) {
            CloseHandle(gHandles[s].Handle);
          }
          gHandles[s].Handle = INVALID_HANDLE_VALUE;
          gHandles[s].InUse = 0;
          gHandles[s].IsExt4 = 0;
        }
      }
      wr_le32(r0, (uint32_t)MTK_MD_FS_NO_ERROR);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
    }

    case MTK_MD_FS_OP_CMPT_READ: {
      /* Exact stock ccci_fsd FS_CCCI_CMPT_Read (0xdc24 / 0xc51c / 0xd548):
       * in_args[0]=utf16 path, in_args[1]=40B param {opid_map,ret_map,ret_val,open_flag,
       * file_size,offset,whence,data_ptr,read_len,act_read}
       * out_args: [0]=8B{ret_map,ret_val}, [1]=4B file_size, [2]=4B act_read, [3]=data[act_read] */
      char rel[160], ov_path[MTK_MD_FSD_PATH_CAP], ro_path[MTK_MD_FSD_PATH_CAP];
      uint32_t opid_map = 0u, open_flag = 0u, whence = 0u, read_len = 0u;
      int32_t  offset = 0;
      uint32_t ret_map = 0u, file_size = 0u, act_read = 0u;
      int32_t  ret_val = MTK_MD_FS_PARAM_ERROR;
      HANDLE fh = INVALID_HANDLE_VALUE;

      if (argc >= 2u && in_args[1].len >= 36u &&
          SanitizeMtkPath(in_args[0].data, in_args[0].len, rel, sizeof(rel))) {
        opid_map  = rd_le32(in_args[1].data + 0x00u);
        open_flag = rd_le32(in_args[1].data + 0x0Cu);
        offset    = (int32_t)rd_le32(in_args[1].data + 0x14u);
        whence    = rd_le32(in_args[1].data + 0x18u);
        read_len  = rd_le32(in_args[1].data + 0x20u);

        if ((opid_map & 0x01u) == 0u) {
          ret_val = -18;
        } else {
          int want_write  = ((open_flag & 0x00000100u) == 0u) ? 1 : 0;
          int want_create = ((open_flag & 0x00030000u) != 0u) ? 1 : 0;
          DWORD disp = ((open_flag & 0x00020000u) != 0u) ? CREATE_ALWAYS
                         : (want_create ? OPEN_ALWAYS : OPEN_EXISTING);
          DWORD ov_attr, ro_attr;
          JoinPath(gOverlay, rel, ov_path, sizeof(ov_path));
          JoinPath(gRoRoot,  rel, ro_path, sizeof(ro_path));
          ov_attr = GetFileAttributesA(ov_path);
          ro_attr = (!IsWhiteout(rel)) ? RoGetAttr(rel, ro_path) : INVALID_FILE_ATTRIBUTES;

          if (!want_write && ov_attr == INVALID_FILE_ATTRIBUTES && ro_attr != INVALID_FILE_ATTRIBUTES) {
            const MTK_MD_FSD_RO_CACHE *ce = GetOrLoadRoCache(rel, ro_path);
            if (ce != NULL) {
              uint32_t cur_pos = 0u;
              ret_map |= 0x01u;
              ret_val = MTK_MD_FS_NO_ERROR;
              if ((opid_map & 0x02u) != 0u) {
                file_size = ce->Size;
                ret_map |= 0x02u;
              }
              if ((opid_map & 0x04u) != 0u) {
                int64_t np = (whence == 2u) ? ((int64_t)ce->Size + (int64_t)offset) : (int64_t)offset;
                if (np < 0) {
                  ret_val = MTK_MD_FS_FUNC_FAIL;
                } else {
                  cur_pos = (np > (int64_t)ce->Size) ? ce->Size : (uint32_t)np;
                  ret_map |= 0x04u;
                }
              }
              if (ret_val == MTK_MD_FS_NO_ERROR && (opid_map & 0x08u) != 0u) {
                uint32_t avail = (cur_pos < ce->Size) ? (ce->Size - cur_pos) : 0u;
                uint32_t want  = (read_len > sizeof(io_buf)) ? (uint32_t)sizeof(io_buf) : read_len;
                if (want > avail) want = avail;
                if (want > 0u) CopyBytes(io_buf, ce->Data + cur_pos, want);
                act_read = want;
                ret_map |= 0x08u;
              }
              if (ret_val == MTK_MD_FS_NO_ERROR && (opid_map & 0x10u) != 0u) {
                ret_map |= 0x10u;
              }
              TraceFsOp(op_id, rel, opid_map, ret_val);
              wr_le32(r8 + 0u, ret_map);
              wr_le32(r8 + 4u, (uint32_t)ret_val);
              wr_le32(r1, file_size);
              wr_le32(r2, act_read);
              out_args[0].data = r8;     out_args[0].len = 8u;
              out_args[1].data = r1;     out_args[1].len = 4u;
              out_args[2].data = r2;     out_args[2].len = 4u;
              out_args[3].data = io_buf; out_args[3].len = act_read;
              out_argc = 4u;
              break;
            }
            if (gUfsActive) {
              MTK_EXT4_RO_FS *efs = NULL;
              MTK_EXT4_STAT est;
              if (RoLookupExt4(rel, &efs, &est) && est.IsReg) {
                uint32_t cur_pos = 0u;
                ret_map |= 0x01u;
                ret_val = MTK_MD_FS_NO_ERROR;
                if ((opid_map & 0x02u) != 0u) {
                  file_size = (uint32_t)est.Size;
                  ret_map |= 0x02u;
                }
                if ((opid_map & 0x04u) != 0u) {
                  int64_t np = (whence == 2u) ? ((int64_t)est.Size + (int64_t)offset) : (int64_t)offset;
                  if (np < 0) {
                    ret_val = MTK_MD_FS_FUNC_FAIL;
                  } else {
                    cur_pos = (np > (int64_t)est.Size) ? (uint32_t)est.Size : (uint32_t)np;
                    ret_map |= 0x04u;
                  }
                }
                if (ret_val == MTK_MD_FS_NO_ERROR && (opid_map & 0x08u) != 0u) {
                  uint32_t want = (read_len > sizeof(io_buf)) ? (uint32_t)sizeof(io_buf) : read_len;
                  uint32_t egot = 0u;
                  if (!MtkExt4RoReadFile(efs, est.Ino, cur_pos, io_buf, want, &egot)) {
                    ret_val = MTK_MD_FS_FUNC_FAIL;
                  } else {
                    act_read = egot;
                    ret_map |= 0x08u;
                  }
                }
                if (ret_val == MTK_MD_FS_NO_ERROR && (opid_map & 0x10u) != 0u) {
                  ret_map |= 0x10u;
                }
                TraceFsOp(op_id, rel, opid_map, ret_val);
                wr_le32(r8 + 0u, ret_map);
                wr_le32(r8 + 4u, (uint32_t)ret_val);
                wr_le32(r1, file_size);
                wr_le32(r2, act_read);
                out_args[0].data = r8;     out_args[0].len = 8u;
                out_args[1].data = r1;     out_args[1].len = 4u;
                out_args[2].data = r2;     out_args[2].len = 4u;
                out_args[3].data = io_buf; out_args[3].len = act_read;
                out_argc = 4u;
                break;
              }
            }
          }

          if (want_write) {
            InvalidateRoCache();
            int ov_exists = (ov_attr != INVALID_FILE_ATTRIBUTES);
            int ro_exists = (ro_attr != INVALID_FILE_ATTRIBUTES);
            if (ov_exists || ro_exists || want_create) {
              EnsureParentDirs(ov_path);
              if (!ov_exists && ro_exists && (open_flag & 0x00020000u) == 0u) {
                (void)RoCopyToOverlay(rel, ro_path, ov_path);
              }
              fh = CreateFileA(ov_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                               NULL, disp, FILE_ATTRIBUTE_NORMAL, NULL);
              if (fh != INVALID_HANDLE_VALUE) ClearWhiteout(rel);
            }
          } else {
            fh = CreateFileA(ov_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (fh == INVALID_HANDLE_VALUE && !IsWhiteout(rel) && !gUfsActive) {
              fh = CreateFileA(ro_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            }
          }

          if (fh == INVALID_HANDLE_VALUE) {
            ret_val = MTK_MD_FS_FILE_NOT_FOUND;
          } else {
            ret_map |= 0x01u;
            ret_val = MTK_MD_FS_NO_ERROR;
            if ((opid_map & 0x02u) != 0u) {
              DWORD fsz = GetFileSize(fh, NULL);
              if (fsz == INVALID_FILE_SIZE) {
                ret_val = MTK_MD_FS_FUNC_FAIL;
              } else {
                file_size = fsz;
                ret_map |= 0x02u;
              }
            }
            if (ret_val == MTK_MD_FS_NO_ERROR && (opid_map & 0x04u) != 0u) {
              DWORD method = (whence == 1u) ? FILE_CURRENT : (whence == 2u ? FILE_END : FILE_BEGIN);
              if (SetFilePointer(fh, (LONG)offset, NULL, method) == INVALID_SET_FILE_POINTER) {
                ret_val = MTK_MD_FS_FUNC_FAIL;
              } else {
                ret_map |= 0x04u;
              }
            }
            if (ret_val == MTK_MD_FS_NO_ERROR && (opid_map & 0x08u) != 0u) {
              DWORD got = 0;
              uint32_t want = (read_len > sizeof(io_buf)) ? (uint32_t)sizeof(io_buf) : read_len;
              if (!ReadFile(fh, io_buf, want, &got, NULL)) {
                ret_val = MTK_MD_FS_FUNC_FAIL;
              } else {
                act_read = got;
                ret_map |= 0x08u;
              }
            }
            CloseHandle(fh);
            if (ret_val == MTK_MD_FS_NO_ERROR && (opid_map & 0x10u) != 0u) {
              ret_map |= 0x10u;
            }
          }
        }
        TraceFsOp(op_id, rel, opid_map, ret_val);
      } else {
        TraceFsOp(op_id, "(invalid)", opid_map, ret_val);
      }
      wr_le32(r8 + 0u, ret_map);
      wr_le32(r8 + 4u, (uint32_t)ret_val);
      wr_le32(r1, file_size);
      wr_le32(r2, act_read);
      out_args[0].data = r8;     out_args[0].len = 8u;
      out_args[1].data = r1;     out_args[1].len = 4u;
      out_args[2].data = r2;     out_args[2].len = 4u;
      out_args[3].data = io_buf; out_args[3].len = act_read;
      out_argc = 4u;
      break;
    }

    case MTK_MD_FS_OP_CMPT_WRITE: {
      /* Exact stock ccci_fsd FS_CCCI_CMPT_Write (0xe0fc / 0xc620 / 0xd690):
       * in_args[0]=utf16 path, in_args[1]=44B param {opid_map,ret_map,ret_val,open_flag,
       * offset,whence,data_ptr,write_len,in_handle,out_handle,act_written}, in_args[2]=data
       * out_args: [0]=8B{ret_map,ret_val}, [1]=4B out_handle, [2]=4B act_written */
      char rel[160], ov_path[MTK_MD_FSD_PATH_CAP], ro_path[MTK_MD_FSD_PATH_CAP];
      uint32_t opid_map = 0u, open_flag = 0u, whence = 0u, write_len = 0u;
      int32_t  offset = 0, in_h = -1, out_h = -1;
      uint32_t ret_map = 0u, act_written = 0u;
      int32_t  ret_val = MTK_MD_FS_PARAM_ERROR;
      int      slot = -1;
      uint32_t s;

      InvalidateRoCache();

      if (argc >= 2u && in_args[1].len >= 36u &&
          SanitizeMtkPath(in_args[0].data, in_args[0].len, rel, sizeof(rel))) {
        opid_map  = rd_le32(in_args[1].data + 0x00u);
        open_flag = rd_le32(in_args[1].data + 0x0Cu);
        offset    = (int32_t)rd_le32(in_args[1].data + 0x10u);
        whence    = rd_le32(in_args[1].data + 0x14u);
        write_len = rd_le32(in_args[1].data + 0x1Cu);
        in_h      = (int32_t)rd_le32(in_args[1].data + 0x20u);

        if (in_h >= 1 && (uint32_t)in_h <= MTK_MD_FSD_MAX_HANDLES && gHandles[in_h - 1].InUse) {
          slot = in_h - 1;
          out_h = in_h;
          ret_val = MTK_MD_FS_NO_ERROR;
        } else if ((opid_map & 0x01u) != 0u) {
          int want_create = ((open_flag & 0x00030000u) != 0u) ? 1 : 0;
          DWORD disp = ((open_flag & 0x00020000u) != 0u) ? CREATE_ALWAYS
                         : (want_create ? OPEN_ALWAYS : OPEN_EXISTING);
          DWORD ov_attr, ro_attr;
          HANDLE fh = INVALID_HANDLE_VALUE;
          for (s = 0u; s < MTK_MD_FSD_MAX_HANDLES; ++s) {
            if (!gHandles[s].InUse) { slot = (int)s; break; }
          }
          if (slot >= 0) {
            JoinPath(gOverlay, rel, ov_path, sizeof(ov_path));
            JoinPath(gRoRoot,  rel, ro_path, sizeof(ro_path));
            ov_attr = GetFileAttributesA(ov_path);
            ro_attr = (!IsWhiteout(rel)) ? RoGetAttr(rel, ro_path) : INVALID_FILE_ATTRIBUTES;
            if (ov_attr != INVALID_FILE_ATTRIBUTES || ro_attr != INVALID_FILE_ATTRIBUTES || want_create) {
              EnsureParentDirs(ov_path);
              if (ov_attr == INVALID_FILE_ATTRIBUTES && ro_attr != INVALID_FILE_ATTRIBUTES &&
                  (open_flag & 0x00020000u) == 0u) {
                (void)RoCopyToOverlay(rel, ro_path, ov_path);
              }
              fh = CreateFileA(ov_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                               NULL, disp, FILE_ATTRIBUTE_NORMAL, NULL);
              if (fh != INVALID_HANDLE_VALUE) ClearWhiteout(rel);
            }
            if (fh != INVALID_HANDLE_VALUE) {
              gHandles[slot].Handle = fh;
              gHandles[slot].InUse = 1;
              gHandles[slot].Writable = 1;
              gHandles[slot].IsExt4 = 0;
              out_h = slot + 1;
              ret_map |= 0x01u;
              ret_val = MTK_MD_FS_NO_ERROR;
            } else {
              slot = -1;
              ret_val = MTK_MD_FS_FILE_NOT_FOUND;
            }
          } else {
            ret_val = MTK_MD_FS_FUNC_FAIL;
          }
        } else {
          ret_val = MTK_MD_FS_PARAM_ERROR;
        }

        if (ret_val == MTK_MD_FS_NO_ERROR && slot >= 0) {
          if ((opid_map & 0x04u) != 0u) {
            DWORD method = (whence == 1u) ? FILE_CURRENT : (whence == 2u ? FILE_END : FILE_BEGIN);
            if (SetFilePointer(gHandles[slot].Handle, (LONG)offset, NULL, method) == INVALID_SET_FILE_POINTER) {
              ret_val = MTK_MD_FS_FUNC_FAIL;
            } else {
              ret_map |= 0x04u;
            }
          }
          if (ret_val == MTK_MD_FS_NO_ERROR && (opid_map & 0x20u) != 0u) {
            DWORD wr = 0;
            uint32_t wlen = (argc >= 3u) ? write_len : 0u;
            if (argc >= 3u && wlen > in_args[2].len) wlen = in_args[2].len;
            if (argc >= 3u && WriteFile(gHandles[slot].Handle, in_args[2].data, wlen, &wr, NULL)) {
              act_written = wr;
              ret_map |= 0x20u;
            } else {
              ret_val = MTK_MD_FS_FUNC_FAIL;
            }
          }
          if (ret_val == MTK_MD_FS_NO_ERROR && (opid_map & 0x10u) != 0u) {
            CloseHandle(gHandles[slot].Handle);
            gHandles[slot].Handle = INVALID_HANDLE_VALUE;
            gHandles[slot].InUse = 0;
            ret_map |= 0x10u;
          }
        }
        TraceFsOp(op_id, rel, opid_map, ret_val);
      } else {
        TraceFsOp(op_id, "(invalid)", opid_map, ret_val);
      }
      wr_le32(r8 + 0u, ret_map);
      wr_le32(r8 + 4u, (uint32_t)ret_val);
      wr_le32(r1, (uint32_t)out_h);
      wr_le32(r2, act_written);
      out_args[0].data = r8; out_args[0].len = 8u;
      out_args[1].data = r1; out_args[1].len = 4u;
      out_args[2].data = r2; out_args[2].len = 4u;
      out_argc = 3u;
      break;
    }

    case MTK_MD_FS_OP_GETFILEDETAIL: {
      char rel[160], ov_path[MTK_MD_FSD_PATH_CAP], ro_path[MTK_MD_FSD_PATH_CAP];
      int32_t rc_out = MTK_MD_FS_FILE_NOT_FOUND;
      uint32_t i;
      for (i = 0u; i < 24u; ++i) file_detail[i] = 0u;
      if (argc >= 1u && SanitizeMtkPath(in_args[0].data, in_args[0].len, rel, sizeof(rel))) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        JoinPath(gOverlay, rel, ov_path, sizeof(ov_path));
        JoinPath(gRoRoot,  rel, ro_path, sizeof(ro_path));
        if (GetFileAttributesExA(ov_path, GetFileExInfoStandard, &fad) ||
            (!IsWhiteout(rel) && RoGetAttr(rel, ro_path) != INVALID_FILE_ATTRIBUTES)) {
          rc_out = MTK_MD_FS_NO_ERROR;
        }
        TraceFsOp(op_id, rel, 0u, rc_out);
      } else {
        rc_out = MTK_MD_FS_ACCESS_DENIED;
        TraceFsOp(op_id, "(invalid)", 0u, rc_out);
      }
      wr_le32(r0, (uint32_t)rc_out);
      out_args[0].data = r0;          out_args[0].len = 4u;
      out_args[1].data = file_detail; out_args[1].len = 24u;
      out_argc = 2u;
      break;
    }

    default:
      /* Safe honest refusal for OTP write/lock or unimplemented ops */
      TraceFsOp(op_id, "(unimpl)", 0u, MTK_MD_FS_NO_OP);
      wr_le32(r0, (uint32_t)MTK_MD_FS_NO_OP);
      out_args[0].data = r0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
  }

  hdr.channel = MTK_CCCI_CH_FS_TX;
  return MtkCcciLvBuild(&hdr, op_id | MTK_MD_FS_OP_RESP_BIT, out_args, out_argc,
                        resp, resp_cap, out_len);
}

static __declspec(noinline) void RunSelftest(void) {
  MTK_CCCI_HEADER h = { 0u, 0u, MTK_CCCI_CH_FS_RX, 0u };
  uint8_t req[256], resp[256];
  uint32_t req_len = 0u, resp_len = 0u;
  uint32_t op = 0u, argc = 0u;
  MTK_CCCI_LV_ARG args[4];
  /* 1. Verify GETDRIVE -> 'Z' */
  if (!MtkCcciLvBuild(&h, MTK_MD_FS_OP_GETDRIVE, NULL, 0u, req, sizeof(req), &req_len) ||
      !HandleFsPacket(req, req_len, resp, sizeof(resp), &resp_len) ||
      !MtkCcciLvParse(resp, resp_len, &h, &op, args, 4u, &argc) ||
      op != (MTK_MD_FS_OP_GETDRIVE | MTK_MD_FS_OP_RESP_BIT) || argc != 1u || rd_le32(args[0].data) != (uint32_t)'Z') {
    WriteStr("MTK_MD_FSD_SELFTEST_FAIL drive\r\n");
    ExitProcess(1);
  }
  /* 2. Verify path traversal "Z:\..\secret" is strictly denied */
  {
    const uint8_t bad_path[] = { 'Z',0, ':',0, '\\',0, '.',0, '.',0, '\\',0, 'x',0, 0,0 };
    MTK_CCCI_LV_ARG bad_arg = { bad_path, sizeof(bad_path) };
    if (!MtkCcciLvBuild(&h, MTK_MD_FS_OP_OPEN, &bad_arg, 1u, req, sizeof(req), &req_len) ||
        !HandleFsPacket(req, req_len, resp, sizeof(resp), &resp_len) ||
        !MtkCcciLvParse(resp, resp_len, &h, &op, args, 4u, &argc) ||
        (int32_t)rd_le32(args[0].data) != MTK_MD_FS_ACCESS_DENIED) {
      WriteStr("MTK_MD_FSD_SELFTEST_FAIL traversal\r\n");
      ExitProcess(2);
    }
  }
  /* 3. Verify OPEN without FS_CREATE on a missing file returns FILE_NOT_FOUND (never creates 0B file!) */
  {
    const uint8_t miss_path[] = { 'Z',0, ':',0, '\\',0, 'N',0, 'O',0, 'N',0, 'E',0, '_',0, '9',0, '9',0, 0,0 };
    uint8_t fl0[4] = { 0, 0, 0, 0 }; /* FS_READ_WRITE without FS_CREATE */
    MTK_CCCI_LV_ARG oargs[2] = { { miss_path, sizeof(miss_path) }, { fl0, 4u } };
    if (!MtkCcciLvBuild(&h, MTK_MD_FS_OP_OPEN, oargs, 2u, req, sizeof(req), &req_len) ||
        !HandleFsPacket(req, req_len, resp, sizeof(resp), &resp_len) ||
        !MtkCcciLvParse(resp, resp_len, &h, &op, args, 4u, &argc) ||
        (int32_t)rd_le32(args[0].data) != MTK_MD_FS_FILE_NOT_FOUND) {
      WriteStr("MTK_MD_FSD_SELFTEST_FAIL missing_open\r\n");
      ExitProcess(3);
    }
  }
  /* 4. Verify GETDISKINFO returns rc=0 and 84B FS_DiskInfo_T matching ccci_fsd */
  if (!MtkCcciLvBuild(&h, MTK_MD_FS_OP_GETDISKINFO, NULL, 0u, req, sizeof(req), &req_len) ||
      !HandleFsPacket(req, req_len, resp, sizeof(resp), &resp_len) ||
      !MtkCcciLvParse(resp, resp_len, &h, &op, args, 4u, &argc) ||
      op != (MTK_MD_FS_OP_GETDISKINFO | MTK_MD_FS_OP_RESP_BIT) || argc != 2u ||
      (int32_t)rd_le32(args[0].data) != MTK_MD_FS_NO_ERROR ||
      args[1].len != 84u ||
      rd_le32(args[1].data + 0x30u) != 512u ||
      rd_le32(args[1].data + 0x34u) != 8u ||
      rd_le32(args[1].data + 0x38u) != 0x40000u ||
      rd_le32(args[1].data + 0x40u) != 512u) {
    WriteStr("MTK_MD_FSD_SELFTEST_FAIL getdiskinfo\r\n");
    ExitProcess(4);
  }
  /* 5. Verify multi-packet (>3456B) RX reassembly matching stock ccci_fsd (bit 31 of hdr.data0) */
  {
    static uint8_t big_pkt[8192], frag1[4096], frag2[4096], big_payload[6012];
    uint32_t big_len = 0u, out_big_len = 0u, pay_len, p1_len, p2_len, i;
    uint8_t h_le[4] = { 1, 0, 0, 0 }, l_le[4];
    const uint8_t *reasm = NULL;
    MTK_CCCI_LV_ARG wargs[3];
    for (i = 0u; i < sizeof(big_payload); ++i) big_payload[i] = (uint8_t)(i & 0xFFu);
    wr_le32(l_le, (uint32_t)sizeof(big_payload));
    wargs[0].data = h_le;        wargs[0].len = 4u;
    wargs[1].data = big_payload; wargs[1].len = (uint32_t)sizeof(big_payload);
    wargs[2].data = l_le;        wargs[2].len = 4u;
    h.data0 = 0u; h.channel = MTK_CCCI_CH_FS_RX; h.reserved = 2u;
    if (!MtkCcciLvBuild(&h, MTK_MD_FS_OP_WRITE, wargs, 3u, big_pkt, sizeof(big_pkt), &big_len) ||
        big_len <= 20u + MTK_MD_FSD_CHUNK_BYTES) {
      WriteStr("MTK_MD_FSD_SELFTEST_FAIL multi_build\r\n");
      ExitProcess(5);
    }
    pay_len = big_len - 20u;
    p1_len = MTK_MD_FSD_CHUNK_BYTES;
    p2_len = pay_len - p1_len;
    CopyBytes(frag1, big_pkt, 20u + p1_len);
    wr_le32(frag1 + 0u, MTK_MD_FSD_CONT_BIT);
    wr_le32(frag1 + 4u, 20u + p1_len);
    CopyBytes(frag2, big_pkt, 20u);
    CopyBytes(frag2 + 20u, big_pkt + 20u + p1_len, p2_len);
    wr_le32(frag2 + 0u, 0u);
    wr_le32(frag2 + 4u, 20u + p2_len);
    if (ReassembleFsRx(frag1, 20u + p1_len, &reasm, &out_big_len) != 0 ||
        ReassembleFsRx(frag2, 20u + p2_len, &reasm, &out_big_len) != 1 ||
        out_big_len != big_len ||
        !MtkCcciLvParse(reasm, out_big_len, &h, &op, args, 4u, &argc) ||
        op != MTK_MD_FS_OP_WRITE || argc != 3u ||
        rd_le32(args[0].data) != 1u || args[1].len != 6012u || rd_le32(args[2].data) != 6012u ||
        args[1].data[6011] != (uint8_t)(6011u & 0xFFu)) {
      WriteStr("MTK_MD_FSD_SELFTEST_FAIL multi_reasm\r\n");
      ExitProcess(6);
    }
  }
  WriteStr("MTK_MD_FSD_SELFTEST_PASS\r\n");
  ExitProcess(0);
}

static void SendFsResponseFragmented(HANDLE hDev, const uint8_t *full_resp, uint32_t full_len) {
  static MTK_GEN97MD_FS_PKT frag;
  uint32_t payload_len, base_data0, off = 0u;
  DWORD ret = 0;
  if (!full_resp || full_len < 20u) return;
  payload_len = full_len - 20u;
  base_data0  = rd_le32(full_resp + 0u) & ~MTK_MD_FSD_CONT_BIT;
  do {
    uint32_t rem   = payload_len - off;
    uint32_t chunk = (rem > MTK_MD_FSD_CHUNK_BYTES) ? MTK_MD_FSD_CHUNK_BYTES : rem;
    int      more  = (rem > MTK_MD_FSD_CHUNK_BYTES) ? 1 : 0;
    CopyBytes(frag.Data, full_resp, 20u);
    wr_le32(frag.Data + 0u, more ? (base_data0 | MTK_MD_FSD_CONT_BIT) : base_data0);
    wr_le32(frag.Data + 4u, 20u + chunk);
    if (chunk > 0u) {
      CopyBytes(frag.Data + 20u, full_resp + 20u + off, chunk);
    }
    frag.Len = 20u + chunk;
    (void)DeviceIoControl(hDev, IOCTL_MTK_GEN97MD_SEND_FS_RESP, &frag, sizeof(frag), NULL, 0, &ret, NULL);
    off += chunk;
  } while (off < payload_len);
}

typedef struct _UFS_RAW_PART {
  HANDLE   Dev;
  uint32_t PartId;
} UFS_RAW_PART;

static int UfsRawReadBlocks(void *vctx, uint64_t lba, uint32_t count, void *buf) {
  UFS_RAW_PART *v = (UFS_RAW_PART *)vctx;
  MTK_UFS_RO_READ_REQ req;
  DWORD got = 0;
  if (!v || v->Dev == INVALID_HANDLE_VALUE || !buf || count == 0u || count > MTK_UFS_RO_MAX_READ_BLOCKS) {
    return 0;
  }
  req.PartId     = v->PartId;
  req.BlockCount = count;
  req.RelLba     = lba;
  if (!DeviceIoControl(v->Dev, IOCTL_MTK_UFS_RO_READ_BLOCKS,
                       &req, sizeof(req), buf, count * MTK_UFS_RO_BLOCK_BYTES, &got, NULL)) {
    return 0;
  }
  return (got == count * MTK_UFS_RO_BLOCK_BYTES) ? 1 : 0;
}

static __declspec(noinline) void RunProbeUfs(void) {
  HANDLE h;
  uint32_t pid;
  int ok = 1;

  h = CreateFileA(MTK_UFS_RO_USER_DEVICE_PATH, GENERIC_READ,
                  FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
  if (h == INVALID_HANDLE_VALUE) {
    WriteStr("MTK_FSD_UFS_PROBE_FAIL open_device err=");
    WriteHex32(GetLastError());
    WriteStr("\r\n");
    ExitProcess(1);
  }
  WriteStr("=== MT6789 Strictly Read-Only UFS Partition Probe ===\r\n");
  for (pid = 1u; pid <= MTK_UFS_RO_PART_COUNT; ++pid) {
    MTK_UFS_RO_QUERY_REQ qreq;
    MTK_UFS_RO_PART_INFO qinfo;
    DWORD got = 0;
    uint32_t z;
    qreq.PartId = pid;
    for (z = 0u; z < (uint32_t)sizeof(qinfo); ++z) ((uint8_t *)&qinfo)[z] = 0u;
    if (DeviceIoControl(h, IOCTL_MTK_UFS_RO_QUERY_PART,
                        &qreq, sizeof(qreq), &qinfo, sizeof(qinfo), &got, NULL) &&
        qinfo.Present) {
      WriteStr("  Part "); WriteI32((int32_t)pid);
      WriteStr(" ("); WriteStr(qinfo.Name);
      WriteStr("): FirstLba="); WriteI32((int32_t)qinfo.FirstLba);
      WriteStr(" Blocks="); WriteI32((int32_t)qinfo.BlockCount);
      WriteStr("\r\n");
    }
  }
  CloseHandle(h);

  if (!InitUfsRoVolumes()) {
    WriteStr("MTK_FSD_UFS_PROBE_FAIL mount_ext4\r\n");
    ExitProcess(2);
  }

  {
    uint32_t f_nv = 0u, b_nv = 0u, f_p1 = 0u, b_p1 = 0u, f_p2 = 0u, b_p2 = 0u;
    MTK_EXT4_RO_FS *efs = NULL;
    MTK_EXT4_STAT st;
    Ext4CountPath(".", &f_nv, &b_nv, 1);
    Ext4CountPath("Protect_f\\md", &f_p1, &b_p1, 1);
    Ext4CountPath("Protect_s\\md", &f_p2, &b_p2, 1);
    WriteStr("  EXT4 nvdata:/md    files="); WriteI32((int32_t)f_nv); WriteStr(" bytes="); WriteI32((int32_t)b_nv); WriteStr("\r\n");
    WriteStr("  EXT4 protect1:/md  files="); WriteI32((int32_t)f_p1); WriteStr(" bytes="); WriteI32((int32_t)b_p1); WriteStr("\r\n");
    WriteStr("  EXT4 protect2:/md  files="); WriteI32((int32_t)f_p2); WriteStr(" bytes="); WriteI32((int32_t)b_p2); WriteStr("\r\n");

    if (RoLookupExt4("NVRAM\\NVD_IMEI\\LD0B_001", &efs, &st) && st.IsReg) {
      WriteStr("  IMEI LID (Z:\\NVRAM\\NVD_IMEI\\LD0B_001): PRESENT size=");
      WriteI32((int32_t)st.Size); WriteStr("\r\n");
    } else {
      WriteStr("  IMEI LID (Z:\\NVRAM\\NVD_IMEI\\LD0B_001): MISSING\r\n");
      ok = 0;
    }
    if (RoLookupExt4("Protect_f\\md\\MT00A001", &efs, &st) && st.IsReg) {
      WriteStr("  Protect_f (X:\\MT00A001): PRESENT size=");
      WriteI32((int32_t)st.Size); WriteStr("\r\n");
    } else {
      WriteStr("  Protect_f (X:\\MT00A001): MISSING\r\n");
      ok = 0;
    }
  }

  /* Verify md1drdi directly inside physical UFS md1img_a/b */
  {
    static const uint32_t kSlots[2] = { MTK_UFS_RO_PART_MD1IMG_A, MTK_UFS_RO_PART_MD1IMG_B };
    int found_drdi = 0;
    uint32_t si;
    for (si = 0u; si < 2u && !found_drdi; ++si) {
      MTK_UFS_RO_QUERY_REQ qreq;
      MTK_UFS_RO_PART_INFO qinfo;
      DWORD got = 0;
      uint32_t z;
      UFS_RAW_PART mv;
      MTK_MKIMG_ENTRY_INFO me;
      qreq.PartId = kSlots[si];
      for (z = 0u; z < (uint32_t)sizeof(qinfo); ++z) ((uint8_t *)&qinfo)[z] = 0u;
      if (!DeviceIoControl(gUfsRoHandle, IOCTL_MTK_UFS_RO_QUERY_PART,
                           &qreq, sizeof(qreq), &qinfo, sizeof(qinfo), &got, NULL) || !qinfo.Present) {
        continue;
      }
      mv.Dev    = gUfsRoHandle;
      mv.PartId = kSlots[si];
      if (MtkMkimgRoFind(UfsRawReadBlocks, &mv, qinfo.PartitionBytes, "md1drdi", gMkimgScratch, &me)) {
        WriteStr("  MKIMG "); WriteStr(qinfo.Name);
        WriteStr(":md1drdi PRESENT off="); WriteHex32((uint32_t)me.DataOffset);
        WriteStr(" size="); WriteI32((int32_t)me.DataSize); WriteStr("\r\n");
        found_drdi = 1;
      }
    }
    if (!found_drdi) {
      WriteStr("  MKIMG md1drdi: MISSING\r\n");
      ok = 0;
    }
  }

  if (ok) {
    WriteStr("MTK_FSD_UFS_PROBE_PASS\r\n");
    ExitProcess(0);
  }
  WriteStr("MTK_FSD_UFS_PROBE_FAIL\r\n");
  ExitProcess(3);
}

static void ZeroMemLocal(void *p, uint32_t n) {
  uint8_t *b = (uint8_t *)p;
  while (n--) *b++ = 0u;
}

static int MaybeAutoReleaseModem(HANDLE h) {
  DWORD ret = 0;
  uint32_t waitTry;
  int haveTel = 0;
  if (gNoRelease) return 1;
  if (!gForceNoUfs && !gUfsActive) {
    /* NEVER release MD1 before physical UFS RO ext4 (nvdata/protect1/protect2) is ready,
     * otherwise MD1 boots with empty NVRAM (IMEI=(none), SIM=SimNotInserted). */
    if (!InitUfsRoVolumes()) {
      WriteStr("mtkfsd: waiting for physical UFS RO volumes before releasing MD1...\r\n");
      return 0;
    }
  }

  /* Wait patiently on cold boot/restart for MtkGen97Modem PrepareHardware + MbbCx
   * adapter creation (Running=1, Adapter=1). On fast Windows reboots, the control
   * device \\.\MtkGen97Modem exists before EvtDevicePrepareHardware sets gActiveModemCtx,
   * so GET_TELEMETRY transiently returns ERROR_NOT_READY — keep retrying cleanly! */
  for (waitTry = 0u; waitTry < 160u; ++waitTry) {
    ZeroMemLocal(&gTel, (uint32_t)sizeof(gTel));
    if (!DeviceIoControl(h, IOCTL_MTK_GEN97MD_GET_TELEMETRY, NULL, 0, &gTel, sizeof(gTel), &ret, NULL) ||
        ret < sizeof(gTel)) {
      DWORD err = GetLastError();
      if (err == ERROR_DEVICE_NOT_CONNECTED || err == ERROR_INVALID_HANDLE ||
          err == ERROR_NO_SUCH_DEVICE || err == ERROR_FILE_NOT_FOUND) {
        return 0;
      }
      Sleep(250);
      continue;
    }
    haveTel = 1;
    if (gTel.MdReleased) {
      if (gTel.Hs2Received && gTel.LastError == 0u) {
        WriteStr("mtkfsd: MD1 already released & healthy; attaching to live CCCI_FS.\r\n");
        return 1;
      }
      /* MD1 was released before mtkfsd attached and stalled pre-HS2 or hit an exception -> re-release cleanly! */
      WriteStr("mtkfsd: MD1 already released but pre-HS2/faulted; re-releasing cleanly...\r\n");
      if (DeviceIoControl(h, IOCTL_MTK_GEN97MD_RELEASE_MODEM, NULL, 0, NULL, 0, &ret, NULL)) {
        WriteStr("mtkfsd: MD1 re-released cleanly; entering CCCI_FS server loop.\r\n");
        return 1;
      }
      return 0;
    }
    if (gTel.Running && gTel.AdapterCreated) {
      break;
    }
    Sleep(250);
  }

  if (haveTel && gTel.Running && !gTel.MdReleased) {
    WriteStr("mtkfsd: MD1 not yet released; sending IOCTL_MTK_GEN97MD_RELEASE_MODEM...\r\n");
    if (DeviceIoControl(h, IOCTL_MTK_GEN97MD_RELEASE_MODEM, NULL, 0, NULL, 0, &ret, NULL)) {
      WriteStr("mtkfsd: MD1 released cleanly; entering CCCI_FS server loop.\r\n");
      return 1;
    }
    WriteStr("mtkfsd: WARN IOCTL_MTK_GEN97MD_RELEASE_MODEM failed; will retry if needed.\r\n");
    return 0;
  }
  return (haveTel && gTel.MdReleased) ? 1 : 0;
}

void mainCRTStartup(void) {
  static MTK_GEN97MD_FS_PKT gReq;
  static uint8_t gFullResp[MTK_MD_FSD_STREAM_CAP];
  const char *cmd = GetCommandLineA();
  HANDLE h, hMutex = NULL;
  DWORD ret = 0;

  if (HasFlag(cmd, "--selftest")) {
    gForceNoUfs = 1;
    RunSelftest();
  }
  if (HasFlag(cmd, "--probe-ufs")) {
    RunProbeUfs();
  }
  if (HasFlag(cmd, "--trace")) {
    gTrace = 1;
  }
  if (HasFlag(cmd, "--no-ufs")) {
    gForceNoUfs = 1;
  }
  if (HasFlag(cmd, "--no-release")) {
    gNoRelease = 1;
  }
  ParsePathFlag(cmd, "--ro-root", gRoRoot, sizeof(gRoRoot));
  ParsePathFlag(cmd, "--overlay", gOverlay, sizeof(gOverlay));

  /* Guarantee single live daemon instance across AtStartup + AtLogOn + SetupComplete triggers */
  hMutex = CreateMutexA(NULL, FALSE, "Global\\SanMtkFsdSingleton");
  if (hMutex != NULL && GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(hMutex);
    WriteStr("mtkfsd: another instance is already running; exiting cleanly.\r\n");
    ExitProcess(0);
  }

  EnsureParentDirs(gOverlay);
  CreateDirectoryA(gOverlay, NULL);

  /* Wait up to 90s on first boot / cold boot for MtkUfshciBus read-only UFS interface to initialize. */
  if (!gForceNoUfs) {
    uint32_t ufsTry;
    for (ufsTry = 0u; ufsTry < 360u && !InitUfsRoVolumes(); ++ufsTry) {
      Sleep(250);
    }
  }

  /* Wait patiently on cold boot (and across PnP modem restarts) for \\.\MtkGen97Modem. */
  h = INVALID_HANDLE_VALUE;
  for (;;) {
    if (h == INVALID_HANDLE_VALUE) {
      if (!gForceNoUfs && !gUfsActive) {
        if (!InitUfsRoVolumes()) {
          Sleep(500);
          continue;
        }
      }
      h = CreateFileA(MTK_GEN97MD_USER_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE,
                      FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
      if (h == INVALID_HANDLE_VALUE) {
        Sleep(250);
        continue;
      }
      if (gUfsActive) {
        WriteStr("mtkfsd: serving CCCI_FS live from physical UFS RO ext4 (nvdata/protect1/protect2) + local overlay (zero UFS writes)...\r\n");
      } else {
        WriteStr("mtkfsd: serving CCCI_FS from fallback --ro-root + local overlay (zero UFS writes)...\r\n");
      }
      (void)MaybeAutoReleaseModem(h);
    }

    {
      uint32_t idleSpins = 0u;
      uint32_t releaseCheckTicks = 0u;
      uint32_t stuckNoHs2Checks = 0u;
      uint32_t stuckErrChecks = 0u;
      uint32_t stuckNoImeiChecks = 0u;
      uint32_t autoRecoverCount = 0u;
      for (;;) {
        gReq.Len = 0u;
        if (DeviceIoControl(h, IOCTL_MTK_GEN97MD_POLL_FS_REQ, NULL, 0, &gReq, sizeof(gReq), &ret, NULL)) {
          if (gReq.Len >= 20u) {
            const uint8_t *full_req = NULL;
            uint32_t full_req_len = 0u, full_resp_len = 0u;
            idleSpins = 0u;
            releaseCheckTicks = 0u;
            stuckNoHs2Checks = 0u;
            if (ReassembleFsRx(gReq.Data, gReq.Len, &full_req, &full_req_len)) {
              if (HandleFsPacket(full_req, full_req_len, gFullResp, sizeof(gFullResp), &full_resp_len) &&
                  full_resp_len >= 20u) {
                SendFsResponseFragmented(h, gFullResp, full_resp_len);
              }
            }
            continue;
          }
        } else {
          DWORD err = GetLastError();
          if (err == ERROR_DEVICE_NOT_CONNECTED || err == ERROR_INVALID_HANDLE ||
              err == ERROR_FILE_NOT_FOUND || err == ERROR_GEN_FAILURE ||
              err == ERROR_OPERATION_ABORTED || err == ERROR_NO_SUCH_DEVICE) {
            CloseHandle(h);
            h = INVALID_HANDLE_VALUE;
            Sleep(250);
            break;
          }
        }
        /* Gentle burst polling during MD1 boot/EL1 calib bursts without starving
         * Windows audio (audiodg.exe), then back off cleanly to Sleep(15) (~0% CPU). */
        if (idleSpins < 120u) {
          ++idleSpins;
          SwitchToThread();
        } else if (idleSpins < 400u) {
          ++idleSpins;
          Sleep(1);
        } else {
          Sleep(15);
          /* Periodically verify MD1 health (~3s cadence): release late-starting PnP adapter
           * and auto-recover boundedly if MD1 stalls pre-HS2, faults, or lacks IMEI on first boot. */
          if (!gNoRelease && ++releaseCheckTicks >= 200u) {
            releaseCheckTicks = 0u;
            if (!gForceNoUfs && !gUfsActive) {
              (void)InitUfsRoVolumes();
              if (!gUfsActive) continue;
            }
            ZeroMemLocal(&gTel, (uint32_t)sizeof(gTel));
            if (DeviceIoControl(h, IOCTL_MTK_GEN97MD_GET_TELEMETRY, NULL, 0, &gTel, sizeof(gTel), &ret, NULL) &&
                ret >= sizeof(gTel) && gTel.Running && gTel.AdapterCreated) {
              if (!gTel.MdReleased) {
                stuckNoHs2Checks = 0u;
                stuckErrChecks = 0u;
                stuckNoImeiChecks = 0u;
                (void)MaybeAutoReleaseModem(h);
                idleSpins = 0u;
              } else if (gTel.Hs2Received && gTel.LastError == 0u && gTel.Imei[0] != 0) {
                stuckNoHs2Checks = 0u;
                stuckErrChecks = 0u;
                stuckNoImeiChecks = 0u;
                autoRecoverCount = 0u;
              } else if (!gTel.Hs2Received) {
                stuckErrChecks = 0u;
                stuckNoImeiChecks = 0u;
                if (++stuckNoHs2Checks >= 5u && autoRecoverCount < 3u) {
                  stuckNoHs2Checks = 0u;
                  autoRecoverCount++;
                  WriteStr("mtkfsd: MD1 stalled pre-HS2 for 15s; triggering automatic RELEASE_MODEM...\r\n");
                  (void)DeviceIoControl(h, IOCTL_MTK_GEN97MD_RELEASE_MODEM, NULL, 0, NULL, 0, &ret, NULL);
                  idleSpins = 0u;
                }
              } else if (gTel.LastError != 0u) {
                stuckNoHs2Checks = 0u;
                stuckNoImeiChecks = 0u;
                if (++stuckErrChecks >= 3u && autoRecoverCount < 3u) {
                  stuckErrChecks = 0u;
                  autoRecoverCount++;
                  WriteStr("mtkfsd: MD1 fault detected; triggering automatic RELEASE_MODEM...\r\n");
                  (void)DeviceIoControl(h, IOCTL_MTK_GEN97MD_RELEASE_MODEM, NULL, 0, NULL, 0, &ret, NULL);
                  idleSpins = 0u;
                }
              } else if (gTel.Imei[0] == 0) {
                stuckNoHs2Checks = 0u;
                stuckErrChecks = 0u;
                if (++stuckNoImeiChecks >= 20u && autoRecoverCount < 3u) {
                  stuckNoImeiChecks = 0u;
                  autoRecoverCount++;
                  WriteStr("mtkfsd: MD1 missing IMEI after 60s; triggering automatic RELEASE_MODEM...\r\n");
                  (void)DeviceIoControl(h, IOCTL_MTK_GEN97MD_RELEASE_MODEM, NULL, 0, NULL, 0, &ret, NULL);
                  idleSpins = 0u;
                }
              }
            }
          }
        }
      }
    }
  }
}
