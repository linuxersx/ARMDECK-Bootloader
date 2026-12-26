/*
 * FatFs glue for LK.
 *
 * FatFs (ff.c) is a small FAT12/FAT16/FAT32 + exFAT implementation; this file
 * is the only part of it that knows about LK: it maps FatFs's disk_read()/
 * disk_write() onto LK's mmc_block_read()/mmc_block_write().
 *
 * A "drive" here is a partition on one of the MMC devices, so the caller
 * first tells us where the partition starts (in 512-byte sectors) with
 * lk_fat_set_vol() and then mounts it with f_mount(). FatFs only ever passes
 * volume-relative sector numbers, so the offset is added here.
 */
/* ff.h must come first: it defines the BYTE/WORD/FFDWORD/UINT/LBA_t types
 * that diskio.h declares its prototypes with. */
#include "ff.h"
#include "diskio.h"
#include "mmc_core.h"
#include <printf.h>

/* 临时诊断：由 sd_loader.c 把阶段文字画到屏幕上 */
extern void bm_sd_debug_stage(const char *text);

#define LK_FAT_VOLS	2
#define LK_MMC_SSIZE	512	/* mmc_block_read() block unit */

struct lk_fat_vol {
	int mmc;	/* LK mmc device id, or -1 when not configured */
	FFDWORD base;	/* first sector of the partition, in 512-byte sectors */
	DWORD ssize;	/* FAT/exFAT logical sector size (512..4096) */
};

static struct lk_fat_vol lk_fat_vol[LK_FAT_VOLS] = {
	{ -1, 0, 512 },
	{ -1, 0, 512 },
};

/* Little-endian helpers: the MBR/partition tables are read as bytes. */
static FFDWORD rd32le(const BYTE *p)
{
	return (FFDWORD)p[0] | ((FFDWORD)p[1] << 8) |
	       ((FFDWORD)p[2] << 16) | ((FFDWORD)p[3] << 24);
}

/* 探测分区引导扇区里的卷逻辑扇区大小：FAT BPB_BytsPerSec / exFAT 0x6C。 */
static DWORD lk_fat_probe_ssize(int mmc, FFDWORD base)
{
	static BYTE s[LK_MMC_SSIZE] __attribute__((aligned(8)));
	unsigned bps, shift;

	if (mmc_block_read(mmc, base, 1, (unsigned long *)s) != 0)
		return 512;
	if (!memcmp(&s[3], "EXFAT   ", 8)) {
		shift = s[0x6C];
		if (shift >= 9 && shift <= 12)
			return 1U << shift;
		return 512;
	}
	bps = s[11] | ((unsigned)s[12] << 8);
	if (bps >= 512 && bps <= 4096 && !(bps & (bps - 1)))
		return bps;
	return 512;
}

void lk_fat_set_vol(BYTE pdrv, int mmc, FFDWORD base_lba)
{
	if (pdrv >= LK_FAT_VOLS)
		return;
	lk_fat_vol[pdrv].mmc = mmc;
	lk_fat_vol[pdrv].base = base_lba;
	lk_fat_vol[pdrv].ssize = lk_fat_probe_ssize(mmc, base_lba);
}

/*
 * GPT：LBA0 是保护性 MBR（type 0xEE），真正的分区表在 LBA1 的 GPT 头里。
 * 读 GPT 头拿到分区项数组的起始 LBA，再返回第一个非空分区的 first LBA。
 * 只用到前 32 个分区项（4 KiB），对 SD 卡足够。
 */
/*
 * GPT 表读取：Konkr 的 MSDC1 在 PIO 模式下多块读会挂死，
 * 这里强制逐扇区读。只用于分区表这种小数据。
 */
static int lk_fat_read_small(int mmc, FFDWORD lba, DWORD cnt, BYTE *buf)
{
	DWORD i;

	for (i = 0; i < cnt; i++) {
		if (mmc_block_read(mmc, lba + i, 1,
				   (unsigned long *)(buf + i * 512)) != 0)
			return -1;
	}
	return 0;
}

static FFDWORD lk_fat_gpt_first(int mmc)
{
	static BYTE hdr[512] __attribute__((aligned(8)));
	static BYTE ents[4096] __attribute__((aligned(8)));
	FFDWORD ent_lba;
	DWORD nent, esz, i, cnt;

	bm_sd_debug_stage("fat: 读 GPT 头 …");
	if (mmc_block_read(mmc, 1, 1, (unsigned long *)hdr) != 0)
		return 0;
	if (memcmp(hdr, "EFI PART", 8) != 0)
		return 0;
	bm_sd_debug_stage("fat: GPT 头有效");

	ent_lba = rd32le(&hdr[72]);
	nent = rd32le(&hdr[80]);
	esz = rd32le(&hdr[84]);
	if (esz < 128 || esz > 512)
		esz = 128;

	cnt = (nent * esz + 511) / 512;
	if (cnt > 8)
		cnt = 8;
	bm_sd_debug_stage("fat: 读 GPT 分区表 …");
	if (cnt == 0 || lk_fat_read_small(mmc, ent_lba, cnt, ents) != 0)
		return 0;
	bm_sd_debug_stage("fat: GPT 分区表读完");

	for (i = 0; i < nent && i * esz + 48 <= cnt * 512; i++) {
		const BYTE *e = ents + i * esz;
		int k, nonzero = 0;

		for (k = 0; k < 16; k++)
			if (e[k]) { nonzero = 1; break; }
		if (!nonzero)
			continue;
		return rd32le(&e[32]);		/* First LBA */
	}
	return 0;
}

/*
 * Parse sector 0 of an MMC device and return the start sector of partition
 * 'part', or 0 when there is no such partition. Handles the classic MBR and
 * GPT (protective MBR type 0xEE -> read the GPT header at LBA1).
 */
FFDWORD lk_fat_find_partition(int mmc, int part, BYTE *type)
{
	static BYTE mbr[512] __attribute__((aligned(8)));
	const BYTE *pe;

	if (part < 0 || part > 3)
		return 0;
	if (mmc_block_read(mmc, 0, 1, (unsigned long *)mbr) != 0)
		return 0;
	if (mbr[510] != 0x55 || mbr[511] != 0xaa)
		return 0;

	pe = &mbr[446 + part * 16];
	if (type)
		*type = pe[4];
	if (pe[4] == 0)
		return 0;

	/* 保护性 MBR：真正的分区表是 GPT */
	if (pe[4] == 0xEE)
		return lk_fat_gpt_first(mmc);

	return rd32le(&pe[8]);
}

DSTATUS disk_status(BYTE pdrv)
{
	if (pdrv >= LK_FAT_VOLS || lk_fat_vol[pdrv].mmc < 0)
		return STA_NOINIT | STA_NODISK;
	return 0;
}

DSTATUS disk_initialize(BYTE pdrv)
{
	return disk_status(pdrv);
}

static DWORD lk_fat_vol_ssize(BYTE pdrv)
{
	DWORD ss = lk_fat_vol[pdrv].ssize;

	if (ss < 512 || ss > 4096 || (ss & (ss - 1)))
		ss = 512;
	return ss;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
	static BYTE bounce[LK_MMC_SSIZE] __attribute__((aligned(8)));
	DWORD ssize, ratio;
	FFDWORD lba;
	UINT blocks, chunk;

	if (pdrv >= LK_FAT_VOLS || lk_fat_vol[pdrv].mmc < 0)
		return RES_NOTRDY;
	if (!count)
		return RES_PARERR;

	ssize = lk_fat_vol_ssize(pdrv);
	ratio = ssize / LK_MMC_SSIZE;
	lba = lk_fat_vol[pdrv].base + (FFDWORD)sector * ratio;
	blocks = count * ratio;

	if (((unsigned long)buff & 3) == 0) {
		/* lk's block transfer writes 32-bit words: aligned buffers go
		 * straight through, in modest chunks (the driver splits them
		 * further by max_phys_segs on its own). */
		while (blocks) {
			chunk = blocks > 64 ? 64 : blocks;
			if (mmc_block_read(lk_fat_vol[pdrv].mmc, lba, chunk,
					   (unsigned long *)buff) != 0)
				return RES_ERROR;
			lba += chunk;
			blocks -= chunk;
			buff += chunk * LK_MMC_SSIZE;
		}
		return RES_OK;
	}

	/* unaligned: bounce one 512-byte block at a time */
	while (blocks) {
		if (mmc_block_read(lk_fat_vol[pdrv].mmc, lba, 1,
				   (unsigned long *)bounce) != 0)
			return RES_ERROR;
		memcpy(buff, bounce, LK_MMC_SSIZE);
		lba++;
		blocks--;
		buff += LK_MMC_SSIZE;
	}
	return RES_OK;
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
	static BYTE bounce[LK_MMC_SSIZE] __attribute__((aligned(8)));
	DWORD ssize, ratio;
	FFDWORD lba;
	UINT blocks, chunk;

	if (pdrv >= LK_FAT_VOLS || lk_fat_vol[pdrv].mmc < 0)
		return RES_NOTRDY;
	if (!count)
		return RES_PARERR;

	ssize = lk_fat_vol_ssize(pdrv);
	ratio = ssize / LK_MMC_SSIZE;
	lba = lk_fat_vol[pdrv].base + (FFDWORD)sector * ratio;
	blocks = count * ratio;

	if (((unsigned long)buff & 3) == 0) {
		while (blocks) {
			chunk = blocks > 64 ? 64 : blocks;
			if (mmc_block_write(lk_fat_vol[pdrv].mmc, lba, chunk,
					    (unsigned long *)buff) != 0)
				return RES_ERROR;
			lba += chunk;
			blocks -= chunk;
			buff += chunk * LK_MMC_SSIZE;
		}
		return RES_OK;
	}

	while (blocks) {
		memcpy(bounce, buff, LK_MMC_SSIZE);
		if (mmc_block_write(lk_fat_vol[pdrv].mmc, lba, 1,
				    (unsigned long *)bounce) != 0)
			return RES_ERROR;
		lba++;
		blocks--;
		buff += LK_MMC_SSIZE;
	}
	return RES_OK;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
	if (pdrv >= LK_FAT_VOLS || lk_fat_vol[pdrv].mmc < 0)
		return RES_NOTRDY;

	switch (cmd) {
	case CTRL_SYNC:
		return RES_OK;
	case GET_SECTOR_SIZE:
		*(WORD *)buff = (WORD)lk_fat_vol_ssize(pdrv);
		return RES_OK;
	case GET_BLOCK_SIZE:
		*(FFDWORD *)buff = 1;
		return RES_OK;
	case GET_SECTOR_COUNT:
		/*
		 * Not needed to read a file, and lk's card struct carries the
		 * real figure only after a full init; report the 32-bit maximum
		 * so f_getfree() is the only thing that would notice.
		 */
		*(LBA_t *)buff = (LBA_t)0xFFFFFFFF;
		return RES_OK;
	default:
		return RES_PARERR;
	}
}

/* ---------------------------------------------------------------------------
 * FAT 分区枚举（TF 卡 + 内部 eMMC）
 *
 * 只做只读探测：读分区首扇区验证 BPB，判断是 FAT12/16/32 还是 exFAT。
 * 不写任何扇区，避免碰内部 Android 分区。
 * ------------------------------------------------------------------------- */
struct lk_fat_part {
	int mmc;
	FFDWORD base;
	FFDWORD nsec;
	BYTE type;	/* MBR 分区类型；GPT 用 0xFF */
	BYTE fat;	/* 12 / 16 / 32 / 40(exFAT)；0 = 不是 FAT */
};

/* 返回 12/16/32/40，0 表示不是 FAT */
static BYTE lk_fat_probe(int mmc, FFDWORD base)
{
	static BYTE s[512] __attribute__((aligned(8)));
	unsigned bps, spc, rsvd, nfats, fatsz16, rootents, fatsz32;
	unsigned tot, data, clusters;

	if (mmc_block_read(mmc, base, 1, (unsigned long *)s) != 0)
		return 0;
	if (s[510] != 0x55 || s[511] != 0xaa)
		return 0;
	if (!memcmp(&s[3], "EXFAT   ", 8))
		return 40;

	bps = s[11] | (s[12] << 8);
	if (bps != 512 && bps != 1024 && bps != 2048 && bps != 4096)
		return 0;
	spc = s[13];
	if (!spc || (spc & (spc - 1)))
		return 0;
	rsvd = s[14] | (s[15] << 8);
	nfats = s[16];
	rootents = s[17] | (s[18] << 8);
	fatsz16 = s[22] | (s[23] << 8);
	fatsz32 = rd32le(&s[36]);
	tot = s[19] | (s[20] << 8);
	if (!tot)
		tot = rd32le(&s[32]);
	if (!nfats || nfats > 2 || !rsvd || !tot)
		return 0;

	if (fatsz16) {
		data = rsvd + nfats * fatsz16 + (rootents * 32 + bps - 1) / bps;
		if (tot <= data)
			return 0;
		clusters = (tot - data) / spc;
		if (clusters < 4085)
			return 12;
		if (clusters < 65525)
			return 16;
		return 0;
	}
	if (fatsz32 && rootents == 0) {
		data = rsvd + nfats * fatsz32;
		if (tot <= data)
			return 0;
		clusters = (tot - data) / spc;
		if (clusters >= 65525)
			return 32;
	}
	return 0;
}

/*
 * 扫描一个 MMC 设备的分区表（MBR 或 GPT），把 FAT 分区填进 out。
 * 返回找到的 FAT 分区数量。
 */
int lk_fat_scan(int mmc, struct lk_fat_part *out, int max)
{
	static BYTE mbr[512] __attribute__((aligned(8)));
	static BYTE ents[16384] __attribute__((aligned(8)));
	int n = 0;
	int i;

	if (!out || max <= 0)
		return 0;
	bm_sd_debug_stage("fat: 读 MBR …");
	if (mmc_block_read(mmc, 0, 1, (unsigned long *)mbr) != 0)
		return 0;
	if (mbr[510] != 0x55 || mbr[511] != 0xaa)
		return 0;
	bm_sd_debug_stage("fat: MBR 有效");

	if (mbr[446 + 4] == 0xEE) {
		/* GPT */
		static BYTE hdr[512] __attribute__((aligned(8)));
		FFDWORD ent_lba, first, last;
		DWORD nent, esz, cnt, k;

		bm_sd_debug_stage("fat: 读 GPT 头 …");
		if (mmc_block_read(mmc, 1, 1, (unsigned long *)hdr) != 0)
			return 0;
		if (memcmp(hdr, "EFI PART", 8) != 0)
			return 0;
		bm_sd_debug_stage("fat: GPT 头有效");
		ent_lba = rd32le(&hdr[72]);
		nent = rd32le(&hdr[80]);
		esz = rd32le(&hdr[84]);
		if (esz < 128 || esz > 512)
			esz = 128;
		cnt = (nent * esz + 511) / 512;
		if (cnt > 32)
			cnt = 32;
		bm_sd_debug_stage("fat: 读 GPT 表 …");
		if (!cnt || lk_fat_read_small(mmc, ent_lba, cnt, ents) != 0)
			return 0;
		bm_sd_debug_stage("fat: GPT 表完成");
		for (k = 0; k < nent && (k + 1) * esz <= cnt * 512; k++) {
			const BYTE *e = ents + k * esz;
			BYTE fat;
			int z, nonzero = 0;
			char st[64];

			for (z = 0; z < 16; z++)
				if (e[z]) { nonzero = 1; break; }
			if (!nonzero)
				continue;
			first = rd32le(&e[32]);
			last = rd32le(&e[40]);
			if (!first || last < first)
				continue;
			snprintf(st, sizeof(st), "fat: 探测 #%d @0x%x",
				 (int)(k + 1), (unsigned)first);
			bm_sd_debug_stage(st);
			fat = lk_fat_probe(mmc, first);
			if (!fat)
				continue;
			if (n < max) {
				out[n].mmc = mmc;
				out[n].base = first;
				out[n].nsec = last - first + 1;
				out[n].type = 0xFF;
				out[n].fat = fat;
				n++;
			}
		}
		return n;
	}

	/* MBR：4 个主分区 */
	for (i = 0; i < 4; i++) {
		const BYTE *pe = &mbr[446 + i * 16];
		BYTE t = pe[4], fat;
		FFDWORD base, nsec;

		if (!t || t == 0x05 || t == 0x0F || t == 0x85)
			continue;		/* 空 / 扩展分区 */
		base = rd32le(&pe[8]);
		nsec = rd32le(&pe[12]);
		if (!base || !nsec)
			continue;
		fat = lk_fat_probe(mmc, base);
		if (!fat)
			continue;
		if (n < max) {
			out[n].mmc = mmc;
			out[n].base = base;
			out[n].nsec = nsec;
			out[n].type = t;
			out[n].fat = fat;
			n++;
		}
	}
	return n;
}
