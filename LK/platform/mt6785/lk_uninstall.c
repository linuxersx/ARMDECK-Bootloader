/*
 * GPT 解析与卸载写入（卸载内部储存 Linux）。
 *
 * 直接读 pgpt 分区：offset blksz（512/4096）是主 GPT header，
 * partition_entry_lba * blksz 是分区项数组。只读不写。
 */
#include <string.h>
#include <stdio.h>

#include <debug.h>
#include <platform/mt_typedefs.h>
#include <part_interface.h>
#include <storage_api.h>
#include <lib/crc.h>
#include <efi.h>

#include <lk_uninstall.h>

#define LK_GPT_BUF_SIZE	0x8000
#define LK_GPT_BLKSZ	512

static u8 g_lk_pgpt[LK_GPT_BUF_SIZE] __attribute__((aligned(8)));

static u32 lk_gpt_crc32(const void *buf, u32 len)
{
	return (u32)crc32_no_comp(0xffffffffu, (const Bytef *)buf, (uInt)len)
		^ 0xffffffffu;
}

static int lk_gpt_read(void)
{
	if (partition_exists("pgpt") != 0)
		return -1;
	if (partition_get_size_by_name("pgpt") < LK_GPT_BUF_SIZE)
		return -1;
	if (partition_read("pgpt", 0, g_lk_pgpt, LK_GPT_BUF_SIZE) !=
	    (ssize_t)LK_GPT_BUF_SIZE)
		return -1;
	return 0;
}

static int lk_gpt_entry_in_use(const gpt_entry *e)
{
	int i;

	for (i = 0; i < 16; i++) {
		if (e->partition_type_guid.b[i])
			return 1;
	}
	return 0;
}

static void lk_gpt_entry_name(const gpt_entry *e, char *out, int n)
{
	int i;

	if (!out || n <= 0)
		return;
	for (i = 0; i < GPT_ENTRY_NAME_LEN && i < n - 1; i++) {
		u16 c = e->partition_name[i];

		if (!c)
			break;
		out[i] = (c < 0x80) ? (char)c : '?';
	}
	out[i] = '\0';
}

static int lk_gpt_is_reserved(const char *name)
{
	return !strcmp(name, "flashinfo") || !strcmp(name, "sgpt");
}

int lk_uninstall_scan(struct lk_gpt_part *out, int max, int *installed) __attribute__((section(".uninstall_text")));
int lk_uninstall_scan(struct lk_gpt_part *out, int max, int *installed)
{
	gpt_header *hdr;
	u8 *entries;
	u32 blksz;
	u32 entry_off;
	u32 entries_bytes;
	u32 orig_crc;
	u32 calc_crc;
	u32 i;
	int count = 0;
	int saw_userdata = 0;
	int has_cfw = 0;

	if (installed)
		*installed = 0;
	if (lk_gpt_read() != 0)
		return -1;

	blksz = (u32)storage_get_blksz();
	if (blksz < 512 || blksz > 4096 || (blksz & (blksz - 1)) ||
	    blksz + 512 > LK_GPT_BUF_SIZE)
		return -1;

	hdr = (gpt_header *)(g_lk_pgpt + blksz);
	if (hdr->signature != GPT_HEADER_SIGNATURE)
		return -1;
	if (hdr->header_size < 92 || hdr->header_size > 512)
		return -1;
	if (hdr->sizeof_partition_entry < sizeof(gpt_entry) ||
	    hdr->num_partition_entries == 0)
		return -1;

	orig_crc = hdr->header_crc32;
	hdr->header_crc32 = 0;
	calc_crc = lk_gpt_crc32(hdr, hdr->header_size);
	hdr->header_crc32 = orig_crc;
	if (calc_crc != orig_crc)
		return -1;

	entry_off = (u32)hdr->partition_entry_lba * blksz;
	entries_bytes = hdr->num_partition_entries *
			hdr->sizeof_partition_entry;
	if (entry_off + entries_bytes > LK_GPT_BUF_SIZE)
		return -1;
	entries = g_lk_pgpt + entry_off;
	if (lk_gpt_crc32(entries, entries_bytes) !=
	    hdr->partition_entry_array_crc32)
		return -1;

	for (i = 0; i < hdr->num_partition_entries; i++) {
		gpt_entry *e = (gpt_entry *)(entries + i *
					     hdr->sizeof_partition_entry);
		char name[LK_UNINSTALL_NAME_LEN];
		int is_userdata;
		int is_reserved;
		int del = 0;
		u64 bytes;

		if (!lk_gpt_entry_in_use(e))
			continue;
		lk_gpt_entry_name(e, name, sizeof(name));
		if (!name[0])
			continue;

		is_userdata = !strcmp(name, "userdata");
		is_reserved = lk_gpt_is_reserved(name);

		if (saw_userdata && !is_userdata && !is_reserved) {
			del = 1;
			has_cfw = 1;
		}

		bytes = 0;
		if (e->ending_lba >= e->starting_lba)
			bytes = (e->ending_lba - e->starting_lba + 1) * blksz;

		if (out && count < max) {
			snprintf(out[count].name, sizeof(out[count].name),
				 "%s", name);
			out[count].bytes = bytes;
			out[count].will_delete = del;
			out[count].reserved = is_reserved;
		}
		count++;

		if (is_userdata)
			saw_userdata = 1;
	}

	if (installed)
		*installed = has_cfw;
	return count;
}

int lk_uninstall_installed(void) __attribute__((section(".uninstall_text")));
int lk_uninstall_installed(void)
{
	int installed = 0;

	(void)lk_uninstall_scan(NULL, 0, &installed);
	return installed;
}

int lk_uninstall_list(struct lk_gpt_part *out, int max) __attribute__((section(".uninstall_text")));
int lk_uninstall_list(struct lk_gpt_part *out, int max)
{
	return lk_uninstall_scan(out, max, NULL);
}

/*
 * 写回 GPT。主 GPT 在 pgpt，备 GPT 在 sgpt（磁盘最后一段）。
 * 只改 GPT，不动分区数据；失败时把主/备 GPT 原样写回。
 */
#define LK_SGPT_BUF_SIZE	(LK_GPT_BLKSZ + LK_GPT_BUF_SIZE)
static u8 g_lk_pgpt_orig[LK_GPT_BUF_SIZE] __attribute__((aligned(8)));
static u8 g_lk_sgpt[LK_SGPT_BUF_SIZE] __attribute__((aligned(8)));
static u8 g_lk_sgpt_orig[LK_SGPT_BUF_SIZE] __attribute__((aligned(8)));

int lk_uninstall_apply(void) __attribute__((section(".uninstall_text")));
int lk_uninstall_apply(void)
{
	gpt_header *hdr;
	gpt_header bh;
	u8 *entries;
	gpt_entry *userdata = NULL;
	u64 sgpt_size, sgpt_off, alt_lba, reserved_start = 0;
	u32 blksz, entry_off, entries_bytes, need, entry_blocks;
	int i, userdata_idx = -1;
	int rc = -4;

	if (lk_gpt_read() != 0)
		return -1;

	blksz = (u32)storage_get_blksz();
	if (!blksz || blksz < 512 || blksz > 4096 ||
	    (blksz & (blksz - 1)) || blksz + 512 > LK_GPT_BUF_SIZE)
		return -1;

	hdr = (gpt_header *)(g_lk_pgpt + blksz);
	if (hdr->signature != GPT_HEADER_SIGNATURE)
		return -1;
	if (hdr->header_size < 92 || hdr->header_size > 512)
		return -1;
	if (hdr->sizeof_partition_entry < sizeof(gpt_entry) ||
	    hdr->num_partition_entries == 0)
		return -1;

	/* 校验主 GPT 的 header / entries CRC（和只读扫描一致）。 */
	{
		u32 orig = hdr->header_crc32;

		hdr->header_crc32 = 0;
		if (lk_gpt_crc32(hdr, hdr->header_size) != orig) {
			hdr->header_crc32 = orig;
			return -1;
		}
		hdr->header_crc32 = orig;
	}

	entry_off = (u32)hdr->partition_entry_lba * blksz;
	entries_bytes = hdr->num_partition_entries *
			hdr->sizeof_partition_entry;
	if (entry_off + entries_bytes > LK_GPT_BUF_SIZE)
		return -1;
	entries = g_lk_pgpt + entry_off;
	if (lk_gpt_crc32(entries, entries_bytes) !=
	    hdr->partition_entry_array_crc32)
		return -1;

	for (i = 0; i < (int)hdr->num_partition_entries; i++) {
		gpt_entry *e = (gpt_entry *)(entries + i *
					     hdr->sizeof_partition_entry);
		char name[LK_UNINSTALL_NAME_LEN];

		if (!lk_gpt_entry_in_use(e))
			continue;
		lk_gpt_entry_name(e, name, sizeof(name));
		if (!strcmp(name, "userdata")) {
			userdata = e;
			userdata_idx = i;
			break;
		}
	}
	if (!userdata || userdata_idx < 0)
		return -2;

	/* userdata 之后：保留 flashinfo/sgpt，其余清空。 */
	for (i = userdata_idx + 1; i < (int)hdr->num_partition_entries; i++) {
		gpt_entry *e = (gpt_entry *)(entries + i *
					     hdr->sizeof_partition_entry);
		char name[LK_UNINSTALL_NAME_LEN];

		if (!lk_gpt_entry_in_use(e))
			continue;
		lk_gpt_entry_name(e, name, sizeof(name));
		if (lk_gpt_is_reserved(name)) {
			if (!reserved_start || e->starting_lba < reserved_start)
				reserved_start = e->starting_lba;
			continue;
		}
		memset(e, 0, hdr->sizeof_partition_entry);
	}

	if (reserved_start) {
		if (reserved_start == 0 ||
		    reserved_start - 1 < userdata->starting_lba)
			return -3;
		userdata->ending_lba = reserved_start - 1;
	} else {
		if (hdr->last_usable_lba < userdata->starting_lba)
			return -3;
		userdata->ending_lba = hdr->last_usable_lba;
	}

	/* 备份原 GPT，供失败回滚。 */
	memcpy(g_lk_pgpt_orig, g_lk_pgpt, LK_GPT_BUF_SIZE);

	need = blksz + entries_bytes;
	if (need > sizeof(g_lk_sgpt))
		return -3;
	if (partition_exists("sgpt") != 0)
		return -3;
	sgpt_size = partition_get_size_by_name("sgpt");
	if (sgpt_size < need)
		return -3;
	sgpt_off = sgpt_size - need;
	if (partition_read("sgpt", (off_t)sgpt_off, g_lk_sgpt, need) !=
	    (ssize_t)need)
		return -3;
	memcpy(g_lk_sgpt_orig, g_lk_sgpt, need);

	/* 主 GPT CRC。 */
	hdr->partition_entry_array_crc32 = lk_gpt_crc32(entries, entries_bytes);
	hdr->header_crc32 = 0;
	hdr->header_crc32 = lk_gpt_crc32(hdr, hdr->header_size);

	/* 备 GPT header：放在 sgpt 最后一个块，entries 紧挨其前。 */
	alt_lba = hdr->alternate_lba;
	entry_blocks = (entries_bytes + blksz - 1) / blksz;
	if (alt_lba <= entry_blocks)
		return -3;
	bh = *hdr;
	bh.my_lba = alt_lba;
	bh.alternate_lba = hdr->my_lba;
	bh.partition_entry_lba = alt_lba - entry_blocks;
	bh.header_crc32 = 0;
	bh.header_crc32 = lk_gpt_crc32(&bh, bh.header_size);

	/* 先写备 GPT，再写主 GPT；任何一步失败都回滚。 */
	if (partition_write("sgpt", (off_t)sgpt_off, entries,
			    entries_bytes) != (ssize_t)entries_bytes)
		goto rollback;
	if (partition_write("sgpt", (off_t)(sgpt_size - blksz),
			    (u8 *)&bh, blksz) != (ssize_t)blksz)
		goto rollback;
	if (partition_write("pgpt", (off_t)entry_off, entries,
			    entries_bytes) != (ssize_t)entries_bytes)
		goto rollback;
	if (partition_write("pgpt", (off_t)blksz, (u8 *)hdr, blksz) != (ssize_t)blksz)
		goto rollback;

	return 0;

rollback:
	(void)partition_write("sgpt", (off_t)sgpt_off, g_lk_sgpt_orig, need);
	(void)partition_write("pgpt", 0, g_lk_pgpt_orig, LK_GPT_BUF_SIZE);
	return rc;
}
