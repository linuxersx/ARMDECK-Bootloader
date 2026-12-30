/*
 * 启动选项 (TF/内部)：扫描 TF 卡与内部 eMMC 的 FAT 分区，
 * 选一个后用 lk 的原生 boot.img 路径启动。
 *
 * 逻辑移植自图形版（boards/mt6785/boot_menu.c），UI 换成共享渲染层：
 * 扫描/失败用消息页，选择用通用选择页。
 */
#include <string.h>
#include <debug.h>
#include <platform/mt_typedefs.h>
#include <platform/mtk_key.h>
#include <platform/mt_pmic.h>
#include <target/cust_key.h>
#include <msdc.h>
#include <platform/msdc_io.h>
#include <ff.h>

extern void *mt_get_fb_addr(void);
extern void mt_disp_show_boot_logo(void);
#include <bootimg.h>
#include <platform/memory_layout.h>
#include <platform/mt_gpio.h>

#include <armdeck_menu_port.h>
#include <libfdt.h>
#include <lk_board.h>
#include <lk_bootlog.h>

extern void mtk_arch_reset(char mode);
#include <arch/arm/mmu.h>

extern char *cmdline_get(void);
extern bool cmdline_append(const char *append_string);

#define SD_MODULE "[SD_LOADER]"

extern void lk_fat_set_vol(BYTE pdrv, int mmc, DWORD base_lba);
extern DWORD lk_fat_find_partition(int mmc, int part, BYTE *type);

/* FAT 分区枚举（lib/fatfs/diskio_lk.c） */
struct lk_fat_part {
	int mmc;
	FFDWORD base;
	FFDWORD nsec;
	BYTE type;
	BYTE fat;	/* 12 / 16 / 32 / 40(exFAT) */
};
extern int lk_fat_scan(int mmc, struct lk_fat_part *out, int max);

extern int mt6360_ldo_i2c_probe(void);
extern int mt6360_ldo_read_interface(unsigned char addr, unsigned char *data, unsigned char mask, unsigned char shift);
extern int mt6360_ldo_config_interface(unsigned char cmd, unsigned char val,
				       unsigned char mask, unsigned char shift);
extern int mmc_init(int id, u32 trans_mode);
extern struct mmc_card *mmc_get_card(int id);
extern int mmc_block_read(int dev_num, unsigned long blknr, u32 blkcnt, unsigned long *dst);

extern int board_machtype(void);
extern void udc_stop(void);
extern void bootargs_init(void *tags);
extern int cmdline_append(const char *s);
extern int load_bootinfo_bootimg(void *base);
extern void set_bootimg_loaded(uint32_t addr);
extern void *get_kernel_target_addr(void);
extern void *get_ramdisk_target_addr(void);
extern void *get_ramdisk_addr(void);
extern uint32_t get_ramdisk_real_sz(void);
extern void *get_tags_addr(void);
extern uint32_t get_main_dtb_load_addr(void);
extern uint32_t get_main_dtb_size(void);

/* ---- 按键（与主菜单同一套：矩阵音量键 / 面板 GPIO / A-B 确认） ---- */
#define SD_VOLUP_IDX	17
#define SD_VOLDOWN_IDX	0
#define SD_SCAN_MAX	72
#define SD_GPIO_UP	89
#define SD_GPIO_DOWN	79
#define SD_GPIO_A	82
#define SD_GPIO_B	83

extern const char *mt_disp_get_lcm_id(void);
extern int fastboot_usb_online(void);

static const char *sd_fb_status(void)
{
	return fastboot_usb_online() ? "USB FASTBOOT 已连接"
				     : "USB FASTBOOT 等待连线";
}

static int sd_gpio_pressed(int pin)
{
	return mt_get_gpio_in(pin) == 0;
}

static void sd_gpio_init(void)
{
	static const int pins[] = { SD_GPIO_UP, SD_GPIO_DOWN, SD_GPIO_A, SD_GPIO_B };
	unsigned int i;

	for (i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
		mt_set_gpio_mode(pins[i], GPIO_MODE_00);
		mt_set_gpio_dir(pins[i], GPIO_DIR_IN);
		mt_set_gpio_pull_enable(pins[i], GPIO_PULL_ENABLE);
		mt_set_gpio_pull_select(pins[i], GPIO_PULL_UP);
	}
}

static int sd_scan_key(void)
{
	int i;

	for (i = 0; i < SD_SCAN_MAX; i++)
		if (mtk_detect_key((unsigned short)i))
			return i;
	return -1;
}

static int sd_is_konkr(void)
{
	const char *id = mt_disp_get_lcm_id();

	return (id && strstr(id, "st7123p")) ? 1 : 0;
}

static int sd_confirm_pin(void)
{
	return sd_is_konkr() ? SD_GPIO_A : SD_GPIO_B;
}

/* A/B 相反：确认之外的那个就是返回键 */
static int sd_back_pin(void)
{
	return sd_is_konkr() ? SD_GPIO_B : SD_GPIO_A;
}

static int sd_confirm_pressed(void)
{
	return sd_gpio_pressed(sd_confirm_pin()) ||
	       mtk_detect_key(MTK_PMIC_PWR_KEY);
}

static void sd_wait_release(void)
{
	ulong t = get_timer(0);

	while ((sd_scan_key() >= 0 || sd_gpio_pressed(SD_GPIO_UP) ||
		sd_gpio_pressed(SD_GPIO_DOWN)) && get_timer(t) < 800)
		mdelay(20);
}

/* 提示页返回：POWER 或 A/B（按面板）都可以 */
static void sd_wait_power(void)
{
	for (;;) {
		if (mtk_detect_key(MTK_PMIC_PWR_KEY) || sd_confirm_pressed() ||
		    sd_gpio_pressed(sd_back_pin()))
			break;
		mdelay(20);
	}
	while (mtk_detect_key(MTK_PMIC_PWR_KEY) || sd_confirm_pressed() ||
	       sd_gpio_pressed(sd_back_pin()))
		mdelay(20);
}

/* ---- 卡 / 文件 ---- */

static FATFS sd_fs;
static u8 sd_sect[512] __attribute__((aligned(8)));

#define SD_ENTRY_MAX 12

static struct {
	char label[48];
	char dir[64];
	char file[72];
	char note[24];
	char desc[1024];	/* 说明卡：目录里各文件大小 + cmdline 内容 */
	char kname[24];		/* 实际内核文件名：Image.gz / Image / vmlinuz */
	char rname[24];		/* 实际 initramfs 文件名 */
	int kind;		/* 0 = 目录内核，1 = 根目录 boot.img/KERNEL */
	int mmc;		/* 所在 MMC：0=eMMC，1=TF 卡 */
	FFDWORD base;		/* 所在 FAT 分区起始扇区 */
} sd_entries[SD_ENTRY_MAX];
static int sd_entry_count;
static int sd_boot_quiet;
static int sd_scan_dirs;
static int sd_entry_simple;	/* 子目录条目：别做 f_stat/f_open */
struct sd_dir_sizes {
	u32 image, initramfs, dtbs, board, cmdline;
};
static struct sd_dir_sizes sd_dir_sz;
static char sd_dir_kname[24] = "Image.gz";
static char sd_dir_rname[24] = "initramfs.gz";
static char sd_root_boot_name[24] = "KERNEL";

static const char *const sd_kernel_names[] = {
	"Image.gz", "Image", "vmlinuz"
};
static const char *const sd_initramfs_names[] = {
	"initramfs.gz", "initrd.gz", "initrd.img", "initramfs.img"
};
static const char *const sd_root_boot_names[] = {
	"KERNEL", "boot.img"
};
static int sd_cur_mmc = 1;
static int sd_no_card;   /* SD 初始化/挂载失败，本次只扫描内部 eMMC */
static FFDWORD sd_cur_base;
static char sd_cur_tag[24];

static int sd_sd_power(void)
{
	if (!lk_board()->sd_init)
		return -1;

	mt6360_ldo_i2c_probe();

	return mt6360_ldo_config_interface(0x0b, 0xc4, 0xff, 0) |
	       mt6360_ldo_config_interface(0x0f, 0x70, 0xff, 0) |
	       mt6360_ldo_config_interface(0x05, 0xc4, 0xff, 0) |
	       mt6360_ldo_config_interface(0x09, 0xf0, 0xff, 0);
}

/*
 * 真正关掉 SD 的两路电。
 *
 * 注意不能写成 (0x0b, 0x00, 0x40, 6)：mt6360_ldo_config_interface() 内部是
 *   org &= ~(mask << shift); org |= (data << shift);
 * mask=0x40、shift=6 实际清的是 bit12，enable 的 bit6 根本没动。
 * 旧可工作版本用的是 mask=0x40、shift=0。
 */
static void sd_sd_power_off(void)
{
	if (!lk_board()->sd_init)
		return;

	mt6360_ldo_i2c_probe();
	(void)mt6360_ldo_config_interface(0x0b, 0x00, 0x40, 0);	/* LDO5 off */
	(void)mt6360_ldo_config_interface(0x05, 0x00, 0x40, 0);	/* LDO3 off */
}

/* 给菜单用：探测/退出启动选项后把 SD 电轨留在关闭状态。 */
void bm_sd_power_off(void)
{
	sd_sd_power_off();
}

/* 临时诊断：把当前步骤画到屏幕上，卡死时能看出停在哪一步。 */
#define SD_STAGE_DEBUG 0

static void sd_stage(const char *text)
{
#if SD_STAGE_DEBUG
	bm_menu_gui_message("SD 调试", text, sd_fb_status(), "", NULL);
#endif
}

/* 给 diskio_lk.c 的分区表读取加阶段提示 */
void bm_sd_debug_stage(const char *text)
{
	sd_stage(text);
}

static int sd_read_file(const char *path, u8 *dst, u32 *sz)
{
	FIL f;
	UINT br = 0;
	int rc;

	rc = f_open(&f, path, FA_READ);
	if (rc != FR_OK)
		return rc;
	*sz = (u32)f_size(&f);
	rc = f_read(&f, dst, *sz, &br);
	f_close(&f);
	return (rc == FR_OK && br == *sz) ? 0 : -1;
}

/* ---------------- 读取校验与重试 ----------------
 * SD 卡偶发误码会让内核镜像损坏，表现为“黑屏有背光”。
 * 这里做三件事：读失败重试、魔数校验、关键镜像双读比对。
 */

#define SD_READ_TRIES	3

/* FNV-1a：只用于“两次读到的内容是否一致”，不是安全校验 */
static u32 sd_blob_sum(const u8 *p, u32 n)
{
	u32 h = 2166136261u;

	while (n--) {
		h ^= *p++;
		h *= 16777619u;
	}
	return h;
}

static int sd_blob_is_gzip(const u8 *p, u32 n)
{
	return n > 2 && p[0] == 0x1f && p[1] == 0x8b;
}

/* 未压缩的 arm64 Image 在 0x38 处有 "ARMd" 魔数 */
static int sd_blob_is_arm64_image(const u8 *p, u32 n)
{
	return n > 0x3b && p[0x38] == 'A' && p[0x39] == 'R' &&
	       p[0x3a] == 'M' && p[0x3b] == 0x64;
}

/* 未压缩 initramfs（newc cpio） */
static int sd_blob_is_cpio(const u8 *p, u32 n)
{
	return n >= 6 && (!memcmp(p, "070701", 6) ||
			  !memcmp(p, "070702", 6));
}

static int sd_blob_is_dtb(const u8 *p, u32 n)
{
	if (n < 8)
		return 0;
	/* 单个 FDT */
	if (p[0] == 0xd0 && p[1] == 0x0d && p[2] == 0xfe && p[3] == 0xed)
		return 1;
	/* DTBO 容器（dtbs.img，多机型 DTB） */
	if (p[0] == 0xd7 && p[1] == 0xb7 && p[2] == 0xab && p[3] == 0x1e)
		return 1;
	return 0;
}

/* 最近一次读取失败的原因，给错误页显示 */
static char sd_err_detail[96];

/*
 * kind: 0 = gzip（Image.gz / initramfs.gz），1 = dtb
 * verify_twice: 再读一遍比对内容总和，用来抓 SD 卡随机误码
 */
static int sd_read_checked(const char *path, u8 *dst, u32 *sz, int kind,
			   int verify_twice)
{
	int try, rc = -1;

	sd_err_detail[0] = '\0';

	for (try = 1; try <= SD_READ_TRIES; try++) {
		u32 sum1, sum2;

		rc = sd_read_file(path, dst, sz);
		if (rc != 0) {
			if (rc == 4)	/* FR_NO_FILE */
				snprintf(sd_err_detail,
					 sizeof(sd_err_detail), "%s",
					 lk_t("文件不存在", "File not found"));
			else
				snprintf(sd_err_detail,
					 sizeof(sd_err_detail), "%s",
					 lk_t("读不出来，卡可能不稳",
					      "Read failed; card may be unstable"));
			goto retry;
		}
		if (*sz < 16) {
			snprintf(sd_err_detail, sizeof(sd_err_detail),
				 lk_t("文件太小（%u 字节）",
				      "File too small (%u bytes)"), *sz);
			rc = -1;
			goto retry;
		}
		if (kind == 0 && !sd_blob_is_gzip(dst, *sz) &&
		    !sd_blob_is_arm64_image(dst, *sz) &&
		    !sd_blob_is_cpio(dst, *sz)) {
			snprintf(sd_err_detail, sizeof(sd_err_detail),
				 lk_t("不是内核镜像（开头 %02x %02x）",
				      "Not a kernel image (starts %02x %02x)"),
				 dst[0], dst[1]);
			rc = -1;
			goto retry;
		}
		if (kind == 1 && !sd_blob_is_dtb(dst, *sz)) {
			snprintf(sd_err_detail, sizeof(sd_err_detail),
				 lk_t("不是 DTB 或 dtbs.img（开头 %02x %02x %02x %02x）",
				      "Not a DTB or dtbs.img (starts %02x %02x %02x %02x)"),
				 dst[0], dst[1], dst[2], dst[3]);
			rc = -1;
			goto retry;
		}

		rc = 0;
		if (!verify_twice)
			return 0;

		/* 双读比对：抓“第一次读对、后面随机出错”的情况 */
		sum1 = sd_blob_sum(dst, *sz);
		if (sd_read_file(path, dst, sz) != 0) {
			snprintf(sd_err_detail, sizeof(sd_err_detail), "%s",
				 lk_t("重复读取失败，卡可能不稳",
				      "Repeated read failed; card may be unstable"));
			rc = -1;
			goto retry;
		}
		sum2 = sd_blob_sum(dst, *sz);
		if (sum1 == sum2)
			return 0;

		snprintf(sd_err_detail, sizeof(sd_err_detail),
			 "两次读到的内容不一致，卡可能不稳");
		rc = -1;

retry:
		/* 重新挂载 FAT，丢掉可能脏掉的缓存，再试 */
		f_mount(&sd_fs, "0:", 1);
	}

	return rc;
}

static int sd_kernel_size(const char *dir, u32 *ksz)
{
	char path[96];
	FILINFO fi;
	unsigned int i;

	for (i = 0; i < sizeof(sd_kernel_names) / sizeof(sd_kernel_names[0]);
	     i++) {
		snprintf(path, sizeof(path), "%s/%s", dir, sd_kernel_names[i]);
		if (f_stat(path, &fi) != FR_OK || (fi.fattrib & AM_DIR))
			continue;
		snprintf(sd_dir_kname, sizeof(sd_dir_kname), "%s",
			 sd_kernel_names[i]);
		if (ksz)
			*ksz = (u32)fi.fsize;
		return 0;
	}
	return -1;
}

static void sd_entry_title(const char *dir, const char *fallback, char *out,
			   int len){
	char path[96];
	FIL f;
	UINT br = 0;

	snprintf(out, len, "%s", fallback);
	snprintf(path, sizeof(path), "%s/title.txt", dir);
	if (f_open(&f, path, FA_READ) != FR_OK)
		return;
	if (f_read(&f, out, len - 1, &br) == FR_OK && br) {
		out[br] = '\0';
		while (br && (out[br - 1] == '\n' || out[br - 1] == '\r' ||
			      out[br - 1] == ' '))
			out[--br] = '\0';
	}
	f_close(&f);
}

/* ---------------- 外部 cmdline ----------------
 * 内核命令行不再写死在 LK 或 DTB 里，统一从 TF 卡上的
 * <启动目录>/cmdline.txt 读取（通常是 0:/ARMDECK/cmdline.txt）。
 * 文件内容就是普通的一行文本，空格分隔；换行/回车会被替换成空格。
 * 读不到时回退到一组保守参数，避免漏放文件导致完全起不来。
 */
#define SD_CMDLINE_MAX	1024
static char sd_cmdline_buf[SD_CMDLINE_MAX];

static const char *sd_cmdline_default(void)
{
	return "console=tty0 loglevel=8 ignore_loglevel "
	       "clk_ignore_unused pd_ignore_unused fw_devlink=off panic=10";
}

static const char *sd_cmdline_text(const char *dir)
{
	char path[96];
	FIL f;
	UINT br = 0;
	u32 n, i;

	if (dir && dir[0])
		snprintf(path, sizeof(path), "%s/cmdline.txt", dir);
	else
		snprintf(path, sizeof(path), "0:/ARMDECK/cmdline.txt");

	if (f_open(&f, path, FA_READ) != FR_OK)
		return sd_cmdline_default();

	n = (u32)f_size(&f);
	if (n >= SD_CMDLINE_MAX)
		n = SD_CMDLINE_MAX - 1;
	if (f_read(&f, sd_cmdline_buf, n, &br) != FR_OK || !br) {
		f_close(&f);
		return sd_cmdline_default();
	}
	f_close(&f);

	sd_cmdline_buf[br] = '\0';
	for (i = 0; i < br; i++) {
		if (sd_cmdline_buf[i] == '\n' || sd_cmdline_buf[i] == '\r')
			sd_cmdline_buf[i] = ' ';
	}
	return sd_cmdline_buf;
}

/* 说明卡内容：列出该启动项的文件 + 该启动项的 cmdline 内容。 */
static int sd_fmt_size(char *out, int len, u32 sz)
{
	if (sz >= (1u << 20))
		return snprintf(out, len, "%u.%u MB", (unsigned)(sz >> 20),
				(unsigned)(((sz >> 10) & 0x3ff) * 10 / 1024));
	if (sz >= 1024)
		return snprintf(out, len, "%u KB", (unsigned)((sz + 1023) >> 10));
	return snprintf(out, len, "%u B", (unsigned)sz);
}

/* 按固定顺序列出引导目录里的文件；缺哪个就跳过哪个。 */
static void sd_desc_files(char *out, int len, const char *dir)
{
	static const char *const names[] = {
		"Image.gz", "initramfs.gz", "dtbs.img", "board.dtb", "cmdline.txt"
	};
	char path[96];
	char szbuf[24];
	FILINFO fi;
	int n = 0;
	unsigned int i;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
		if (f_stat(path, &fi) != FR_OK || (fi.fattrib & AM_DIR))
			continue;
		sd_fmt_size(szbuf, sizeof(szbuf), (u32)fi.fsize);
		if (n >= len - 1)
			break;
		n += snprintf(out + n, len - n, "%s  %s\n", names[i], szbuf);
		if (n >= len - 1) {
			n = len - 1;
			break;
		}
	}
	out[n] = '\0';
}


/* DTB 说明（定义在 DTBO 解析之后） */
static u8 sd_dtbs_buf[200 * 1024] __attribute__((aligned(8)));
static void sd_dtb_info(const char *dir, char *line, int line_len,
			char *ba, int ba_len);

static void sd_entry_fill_desc(int i, const char *dir, u32 ksz)
{
	char *d = sd_entries[i].desc;
	char line[96], ba[128];
	const char *cl;
	int n;

	(void)ksz;
	sd_desc_files(d, sizeof(sd_entries[i].desc), dir);

	/* DTB 来源 + 命中的机型 */
	sd_dtb_info(dir, line, sizeof(line), ba, sizeof(ba));
	n = (int)strlen(d);
	snprintf(d + n, sizeof(sd_entries[i].desc) - (size_t)n, "%s\n", line);

	/* 拼好的 cmdline：DTB 里的 bootargs + cmdline.txt */
	cl = sd_cmdline_text(dir);
	n = (int)strlen(d);
	snprintf(d + n, sizeof(sd_entries[i].desc) - (size_t)n,
		 "cmdline: %s%s%s",
		 ba[0] ? ba : "", ba[0] ? " " : "", cl);
}

static void sd_entry_add(const char *dir, const char *fallback, u32 ksz)
{
	struct { char *label; char *dir; char *note; } *unused = 0;
	int i = sd_entry_count;

	(void)unused;
	if (i >= SD_ENTRY_MAX)
		return;
	sd_entries[i].kind = 0;
	sd_entries[i].mmc = sd_cur_mmc;
	sd_entries[i].base = sd_cur_base;
	sd_entries[i].file[0] = '\0';
	snprintf(sd_entries[i].dir, sizeof(sd_entries[i].dir), "%s", dir);
	snprintf(sd_entries[i].kname, sizeof(sd_entries[i].kname), "%s",
		 sd_dir_kname[0] ? sd_dir_kname : "Image.gz");
	snprintf(sd_entries[i].rname, sizeof(sd_entries[i].rname), "%s",
		 sd_dir_rname[0] ? sd_dir_rname : "initramfs.gz");
	if (sd_entry_simple) {
		/* 子目录条目：文件大小全部来自 readdir，避免 Konkr 上会挂的
		 * 子目录 f_stat；title/dtbs/cmdline 用 f_open 读文件。 */
		char tmp[640], dtb_line[96], dtb_ba[128];
		int n = 0;

		sd_stage("entry: 子目录标题 …");
		sd_entry_title(dir, fallback, sd_entries[i].label,
			       sizeof(sd_entries[i].label));

		if (sd_dir_sz.image)
			n += snprintf(tmp + n, sizeof(tmp) - n,
				      "%s  %u.%u MB\n", sd_entries[i].kname,
				      (unsigned)(sd_dir_sz.image >> 20),
				      (unsigned)(((sd_dir_sz.image >> 10) & 0x3ff) *
						 10 / 1024));
		if (sd_dir_sz.initramfs)
			n += snprintf(tmp + n, sizeof(tmp) - n,
				      "%s  %u.%u MB\n", sd_entries[i].rname,
				      (unsigned)(sd_dir_sz.initramfs >> 20),
				      (unsigned)(((sd_dir_sz.initramfs >> 10) &
						  0x3ff) * 10 / 1024));
		if (sd_dir_sz.dtbs)
			n += snprintf(tmp + n, sizeof(tmp) - n,
				      "dtbs.img  %u KB\n",
				      (unsigned)(sd_dir_sz.dtbs >> 10));
		if (sd_dir_sz.board)
			n += snprintf(tmp + n, sizeof(tmp) - n,
				      "board.dtb  %u KB\n",
				      (unsigned)(sd_dir_sz.board >> 10));
		if (sd_dir_sz.cmdline)
			n += snprintf(tmp + n, sizeof(tmp) - n,
				      "cmdline.txt  %u B\n",
				      (unsigned)sd_dir_sz.cmdline);
		if (n > (int)sizeof(tmp) - 1)
			n = (int)sizeof(tmp) - 1;

		sd_stage("entry: 子目录 dtbs …");
		sd_dtb_info(dir, dtb_line, sizeof(dtb_line),
			    dtb_ba, sizeof(dtb_ba));
		if (dtb_line[0])
			n += snprintf(tmp + n, sizeof(tmp) - n, "%s\n",
				      dtb_line);
		else if (sd_dir_sz.dtbs)
			n += snprintf(tmp + n, sizeof(tmp) - n, "%s\n",
				      lk_t("DTB: dtbs.img（没有匹配到机型）",
					   "DTB: dtbs.img (no matching model)"));
		else if (sd_dir_sz.board)
			n += snprintf(tmp + n, sizeof(tmp) - n, "%s\n",
				      lk_t("DTB: board.dtb（单机型）",
					   "DTB: board.dtb (single model)"));
		else
			n += snprintf(tmp + n, sizeof(tmp) - n, "%s\n",
				      lk_t("DTB: 缺少 dtbs.img / board.dtb",
					   "DTB: missing dtbs.img / board.dtb"));
		if (n > (int)sizeof(tmp) - 1)
			n = (int)sizeof(tmp) - 1;

		sd_stage("entry: 子目录 cmdline …");
		snprintf(tmp + n, sizeof(tmp) - n, "cmdline: %s%s%s",
			 dtb_ba[0] ? dtb_ba : "",
			 dtb_ba[0] ? " " : "",
			 sd_cmdline_text(dir));
		snprintf(sd_entries[i].desc, sizeof(sd_entries[i].desc),
			 "%s", tmp);
	} else {
		sd_stage("entry: title …");
		sd_entry_title(dir, fallback, sd_entries[i].label,
			       sizeof(sd_entries[i].label));
	}
	if (sd_cur_tag[0]) {
		char tmp[48];
		snprintf(tmp, sizeof(tmp), "%s%s", sd_cur_tag,
			 sd_entries[i].label);
		snprintf(sd_entries[i].label, sizeof(sd_entries[i].label),
			 "%s", tmp);
	}
	snprintf(sd_entries[i].note, sizeof(sd_entries[i].note), "%u.%u MB",
		 (unsigned)(ksz >> 20),
		 (unsigned)(((ksz >> 10) & 0x3ff) * 10 / 1024));
	if (!sd_entry_simple) {
		sd_stage("entry: desc …");
		sd_entry_fill_desc(i, dir, ksz);
	}
	sd_entry_count++;
}

/* 根目录 KERNEL 是 Android boot image，它的 cmdline 记在镜像头里。 */
static void sd_entry_kernel_desc(int i, u32 ksz)
{
	static struct bootimg_hdr hdr;
	char szbuf[24];
	FIL f;
	UINT br = 0;

	if (f_open(&f, sd_entries[i].file, FA_READ) == FR_OK) {
		if (f_read(&f, &hdr, sizeof(hdr), &br) == FR_OK &&
		    br == sizeof(hdr) &&
		    memcmp(hdr.magic, BOOTIMG_MAGIC, BOOTIMG_MAGIC_SZ) == 0) {
			f_close(&f);
			hdr.cmdline[BOOTIMG_ARGS_SZ - 1] = 0;
			sd_fmt_size(szbuf, sizeof(szbuf), ksz);
			snprintf(sd_entries[i].desc, sizeof(sd_entries[i].desc),
				 "%s  %s\ncmdline: %s",
				 sd_root_boot_name, szbuf,
				 (char *)hdr.cmdline);
			return;
		}
		f_close(&f);
	}

	sd_fmt_size(szbuf, sizeof(szbuf), ksz);
	snprintf(sd_entries[i].desc, sizeof(sd_entries[i].desc),
		 "%s  %s\n%s", sd_root_boot_name, szbuf,
		 lk_t("Android boot image（cmdline 在镜像头里）",
		      "Android boot image (cmdline in header)"));
}

/* 卡根目录的 ROCKNIX KERNEL / boot.img：Android boot image 头 + 尾部 DTB */
static int sd_root_kernel_size(u32 *ksz)
{
	FILINFO fi;
	unsigned int i;

	for (i = 0; i < sizeof(sd_root_boot_names) /
	     sizeof(sd_root_boot_names[0]); i++) {
		char path[32];

		snprintf(path, sizeof(path), "0:/%s",
			 sd_root_boot_names[i]);
		if (f_stat(path, &fi) != FR_OK || (fi.fattrib & AM_DIR))
			continue;
		if (fi.fsize < 2048 || fi.fsize > LK_DL_MAX_SIZE)
			continue;
		snprintf(sd_root_boot_name, sizeof(sd_root_boot_name), "%s",
			 sd_root_boot_names[i]);
		if (ksz)
			*ksz = (u32)fi.fsize;
		return 0;
	}
	return -1;
}

static void sd_entry_add_kernel(u32 ksz)
{
	int i = sd_entry_count;

	if (i >= SD_ENTRY_MAX)
		return;
	sd_entries[i].kind = 1;
	sd_entries[i].mmc = sd_cur_mmc;
	sd_entries[i].base = sd_cur_base;
	snprintf(sd_entries[i].file, sizeof(sd_entries[i].file), "0:/%s",
		 sd_root_boot_name);
	snprintf(sd_entries[i].dir, sizeof(sd_entries[i].dir), "0:");
	snprintf(sd_entries[i].label, sizeof(sd_entries[i].label), "%s",
		 !strcmp(sd_root_boot_name, "boot.img") ? "boot.img" :
		 "ROCKNIX KERNEL");
	snprintf(sd_entries[i].note, sizeof(sd_entries[i].note), "%u.%u MB",
		 (unsigned)(ksz >> 20),
		 (unsigned)(((ksz >> 10) & 0x3ff) * 10 / 1024));
	sd_entry_kernel_desc(i, ksz);
	sd_entry_count++;
}

static int sd_mount_vol(int mmc, FFDWORD base)
{
	f_mount(NULL, "0:", 0);
	lk_fat_set_vol(0, mmc, base);
	return f_mount(&sd_fs, "0:", 1) == FR_OK ? 0 : -1;
}

/* 扫描已挂载卷（drive 0）根目录里的引导项 */
static int sd_name_in_list(const char *name, const char *const *list,
			   unsigned int n)
{
	unsigned int i;

	for (i = 0; i < n; i++)
		if (!strcmp(name, list[i]))
			return 1;
	return 0;
}

static int sd_subdir_image_size(const char *dir, u32 *ksz)
{
	DIR d;
	FILINFO fi;
	int rc, found = 0;

	memset(&sd_dir_sz, 0, sizeof(sd_dir_sz));
	sd_dir_kname[0] = '\0';
	sd_dir_rname[0] = '\0';
	sd_stage("scan: 子目录 opendir …");
	if (f_opendir(&d, dir) != FR_OK)
		return -1;

	sd_stage("scan: 子目录 readdir …");
	for (;;) {
		rc = f_readdir(&d, &fi);
		if (rc != FR_OK || !fi.fname[0])
			break;
		if (fi.fattrib & AM_DIR)
			continue;
		if (sd_name_in_list(fi.fname, sd_kernel_names,
				    sizeof(sd_kernel_names) /
				    sizeof(sd_kernel_names[0]))) {
			/* 同名优先级：Image.gz > Image > vmlinuz */
			if (!sd_dir_kname[0] || !strcmp(fi.fname, "Image.gz")) {
				snprintf(sd_dir_kname, sizeof(sd_dir_kname),
					 "%s", fi.fname);
				sd_dir_sz.image = (u32)fi.fsize;
				if (ksz)
					*ksz = (u32)fi.fsize;
				found = 1;
			}
			sd_stage("scan: 子目录找到内核文件");
		} else if (sd_name_in_list(fi.fname, sd_initramfs_names,
					   sizeof(sd_initramfs_names) /
					   sizeof(sd_initramfs_names[0]))) {
			if (!sd_dir_rname[0] ||
			    !strcmp(fi.fname, "initramfs.gz")) {
				snprintf(sd_dir_rname, sizeof(sd_dir_rname),
					 "%s", fi.fname);
				sd_dir_sz.initramfs = (u32)fi.fsize;
			}
		} else if (!strcmp(fi.fname, "dtbs.img")) {
			sd_dir_sz.dtbs = (u32)fi.fsize;
		} else if (!strcmp(fi.fname, "board.dtb")) {
			sd_dir_sz.board = (u32)fi.fsize;
		} else if (!strcmp(fi.fname, "cmdline.txt")) {
			sd_dir_sz.cmdline = (u32)fi.fsize;
		}
	}
	sd_stage("scan: 子目录 closedir");
	f_closedir(&d);
	return found ? 0 : -1;
}

static void sd_scan_volume(const struct lk_fat_part *p, const char *tag)
{
	DIR dir;
	FILINFO fi;
	char path[96];
	u32 ksz;

	sd_cur_mmc = p->mmc;
	sd_cur_base = p->base;
	snprintf(sd_cur_tag, sizeof(sd_cur_tag), "%s", tag);

	sd_stage("scan: 根 KERNEL");
	if (sd_root_kernel_size(&ksz) == 0)
		sd_entry_add_kernel(ksz);

	sd_stage("scan: 根 Image.gz");
	snprintf(sd_dir_rname, sizeof(sd_dir_rname), "initramfs.gz");
	if (sd_kernel_size("0:", &ksz) == 0)
		sd_entry_add("0:", *tag ? tag : "卡根目录", ksz);

	sd_stage("scan: f_opendir");
	if (f_opendir(&dir, "0:/") != FR_OK)
		return;

	sd_stage("scan: f_readdir …");
	while (f_readdir(&dir, &fi) == FR_OK && fi.fname[0]) {
		char st[96];

		snprintf(st, sizeof(st), "scan: 条目 %s", fi.fname);
		sd_stage(st);
		if (!(fi.fattrib & AM_DIR))
			continue;
		if (!strcmp(fi.fname, ".") || !strcmp(fi.fname, ".."))
			continue;
		/* Update staging/rollback copies are not separate boot entries. */
		if (!strcmp(fi.fname, "ARMDECK.prev") ||
		    !strcmp(fi.fname, "ARMDECK.new"))
			continue;
		snprintf(path, sizeof(path), "0:/%s", fi.fname);
		sd_scan_dirs++;
		snprintf(st, sizeof(st), "scan: 检查 %s", path);
		sd_stage(st);
		sd_entry_simple = 1;
		if (sd_subdir_image_size(path, &ksz) == 0) {
			sd_stage("scan: 加入子目录条目");
			sd_entry_add(path, fi.fname, ksz);
		}
		sd_entry_simple = 0;
	}
	sd_stage("scan: f_closedir");
	f_closedir(&dir);
}

/* 扫描引导项：先 TF 卡，再内部 eMMC，都只认 FAT 分区（FAT12/16/32/exFAT）。
 * 每个条目都会记住所在卷，启动前再按需重新挂载。 */
static void sd_scan_entries(void)
{
	struct lk_fat_part parts[16];
	char tag[24];
	int n, i, mmc;

	sd_entry_count = 0;
	sd_scan_dirs = 0;
	sd_cur_tag[0] = '\0';

	for (mmc = 1; mmc >= 0; mmc--) {
		char st[64];

		snprintf(st, sizeof(st), "扫描 mmc%d …", mmc);
		sd_stage(st);
		n = lk_fat_scan(mmc, parts, 16);
		snprintf(st, sizeof(st), "mmc%d 分区表完成 n=%d", mmc, n);
		sd_stage(st);
		for (i = 0; i < n; i++) {
			snprintf(st, sizeof(st), "mmc%d p%d 挂载 …",
				 mmc, i + 1);
			sd_stage(st);
			if (sd_mount_vol(parts[i].mmc, parts[i].base) != 0)
				continue;
			/* 每个条目只带来源提示：SD / 内置。 */
			snprintf(tag, sizeof(tag), "%s ",
				 mmc == 1 ? "SD" : "内置");
			snprintf(st, sizeof(st), "mmc%d p%d 扫描 …",
				 mmc, i + 1);
			sd_stage(st);
			sd_scan_volume(&parts[i], tag);
		}
	}
	sd_cur_tag[0] = '\0';
}

/* 选择页：返回下标，-1 = 返回主菜单 */
/* 主菜单「启动选项 (SD)」右侧值框：上次选中的引导项 */
const char *bm_sd_selected_label(void)
{
	static char label[LK_SD_LABEL];

	/* Generic MT6785: do not advertise a boot entry before the model is
	 * chosen; the menu itself will refuse to open. */
	if (lk_board_index == 0)
		return "未选机型";

	if (lk_sd_last_read(label, sizeof(label)) != 0 || !label[0])
		return "未配置";
	return label;
}


/* ---------------- 分区文件浏览 ----------------
 * 浏览 TF 卡上的 FAT 文件系统，选中 boot image（ANDROID! 头）直接引导。
 * 支持：Android boot.img、ROCKNIX 的 KERNEL（也是 boot.img + 追加 dtb）。
 */
#define SD_BROWSE_MAX 16

static int sd_browse_list(const char *dir, char names[][64], int isdir[], int max)
{
	DIR d;
	FILINFO fi;
	int n = 0;

	if (f_opendir(&d, dir) != FR_OK)
		return 0;
	while (f_readdir(&d, &fi) == FR_OK && fi.fname[0] && n < max) {
		if (!strcmp(fi.fname, ".") || !strcmp(fi.fname, ".."))
			continue;
		if (!strncmp(fi.fname, "System Volume", 13))
			continue;
		snprintf(names[n], 64, "%s", fi.fname);
		isdir[n] = (fi.fattrib & AM_DIR) ? 1 : 0;
		n++;
	}
	f_closedir(&d);
	return n;
}

static void sd_dir_up(char *dir)
{
	char *p = strrchr(dir, '/');

	/* "0:/xxx" -> 上到 "0:/" */
	if (!p || p == dir + 2) {
		snprintf(dir, 96, "0:/");
		return;
	}
	*p = '\0';
	if (!strcmp(dir, "0:"))
		snprintf(dir, 96, "0:/");
}


/* 选择要浏览的 FAT 分区（TF 卡 + 内部 eMMC）。返回 1 = 选中 */
static int sd_pick_volume(struct lk_fat_part *out)
{
	static struct lk_fat_part parts[16];
	static char labels[17][64];
	const char *labelp[17];
	const char *bodyp[17];
	int n = 0, sel = 0;
	int m, i, idx_back;

	for (m = 1; m >= 0; m--) {
		struct lk_fat_part tmp[16];
		int k = lk_fat_scan(m, tmp, 16);

		for (i = 0; i < k && n < 16; i++) {
			const char *fat = tmp[i].fat == 40 ? "exFAT" :
					  tmp[i].fat == 32 ? "FAT32" :
					  tmp[i].fat == 16 ? "FAT16" : "FAT12";
			unsigned mb = (unsigned)(tmp[i].nsec / 2048);

			snprintf(labels[n], sizeof(labels[n]),
				 lk_t("%s 分区%d  %s  %u MB",
				      "%s partition %d  %s  %u MB"),
				 m == 1 ? lk_t("TF 卡", "TF card")
					: lk_t("内部", "Internal"),
				 i + 1, fat, mb);
			labelp[n] = labels[n];
			bodyp[n] = "A 选择此分区并浏览文件";
			parts[n] = tmp[i];
			n++;
		}
	}

	if (n == 0) {
		bm_menu_gui_message("分区文件浏览", "没有 FAT 分区",
				    sd_fb_status(),
				    "TF 卡和内部存储都没有检测到 FAT/FAT32/exFAT 分区",
				    "A/B 返回");
		sd_wait_power();
		return 0;
	}

	snprintf(labels[n], sizeof(labels[n]), "返回上一页");
	labelp[n] = labels[n];
	bodyp[n] = "返回启动选项";
	idx_back = n++;

	bm_menu_gui_pick_invalidate();
	for (;;) {
		int k, up, down;

		bm_menu_gui_pick2("分区文件浏览", "选择 FAT 分区",
				  sd_fb_status(),
				  "方向键 移动   A 选择   B 返回",
				  NULL, labelp, bodyp, n, sel);

		if (sd_confirm_pressed()) {
			while (sd_confirm_pressed())
				mdelay(20);
			if (sel == idx_back)
				return 0;
			*out = parts[sel];
			return 1;
		}
		if (sd_gpio_pressed(sd_back_pin())) {
			while (sd_gpio_pressed(sd_back_pin()))
				mdelay(20);
			return 0;
		}

		k = sd_scan_key();
		up = sd_gpio_pressed(SD_GPIO_UP) ||
		     (!sd_is_konkr() && k == SD_VOLUP_IDX);
		down = sd_gpio_pressed(SD_GPIO_DOWN) ||
		       (!sd_is_konkr() && k == SD_VOLDOWN_IDX);
		if (up && !down) {
			sel = (sel + n - 1) % n;
			sd_wait_release();
		} else if (down && !up) {
			sel = (sel + 1) % n;
			sd_wait_release();
		} else if (k >= 0) {
			sd_wait_release();
		}
		mdelay(20);
	}
}

/* 返回 1 = 选中文件（写到 out），0 = 用户退出到启动选项 */
static int sd_browse_esp(char *out, int out_len)
{
	static char dir[96];
	static char names[SD_BROWSE_MAX][64];
	static int isdir[SD_BROWSE_MAX];
	static char labels[SD_BROWSE_MAX + 3][72];
	const char *labelp[SD_BROWSE_MAX + 3];
	const char *bodyp[SD_BROWSE_MAX + 3];
	int sel = 0;
	struct lk_fat_part part;

	for (;;) {
		if (!sd_pick_volume(&part))
			return 0;
		if (sd_mount_vol(part.mmc, part.base) != 0) {
			bm_menu_gui_message("分区文件浏览", "挂载失败",
					    sd_fb_status(), "无法挂载所选分区",
					    "A/B 返回");
			sd_wait_power();
			continue;
		}

		snprintf(dir, sizeof(dir), "0:/");
		bm_menu_gui_pick_invalidate();

		for (;;) {
			int n = sd_browse_list(dir, names, isdir, SD_BROWSE_MAX);
			int root = !strcmp(dir, "0:/");
			int cnt = 0;
			int off = 0;		/* 列表里文件项相对 names[] 的偏移 */
			int idx_reselect;
			int idx_back;
			int i;

			/* ".." 置顶 */
			if (!root) {
				snprintf(labels[0], sizeof(labels[0]), "..");
				labelp[0] = labels[0];
				bodyp[0] = "返回上一级目录";
				cnt = 1;
				off = 1;
			}

			for (i = 0; i < n; i++) {
				int k = i + off;
				if (isdir[i])
					snprintf(labels[k], sizeof(labels[k]),
						 "%s/", names[i]);
				else
					snprintf(labels[k], sizeof(labels[k]),
						 "%s", names[i]);
				labelp[k] = labels[k];
				bodyp[k] = isdir[i] ?
					"目录：A 进入" :
					"文件：A 直接引导（boot.img / ROCKNIX KERNEL）";
				cnt++;
			}

			snprintf(labels[cnt], sizeof(labels[cnt]), "重新选择分区");
			labelp[cnt] = labels[cnt];
			bodyp[cnt] = "返回分区列表";
			idx_reselect = cnt++;

			snprintf(labels[cnt], sizeof(labels[cnt]), "退出浏览");
			labelp[cnt] = labels[cnt];
			bodyp[cnt] = "返回启动选项";
			idx_back = cnt++;

			if (sel >= cnt)
				sel = cnt - 1;

			bm_menu_gui_pick2("分区文件浏览", dir, sd_fb_status(),
					  "方向键 移动   A 进入/引导   B 返回",
					  NULL,
					  labelp, bodyp, cnt, sel);

			if (sd_confirm_pressed()) {
				while (sd_confirm_pressed())
					mdelay(20);
				if (sel == idx_back)
					return 0;
				if (sel == idx_reselect)
					break;	/* 回分区列表 */
				if (!root && sel == 0) {
					sd_dir_up(dir);
					sel = 0;
					continue;
				}
				i = sel - off;
				if (i >= 0 && i < n && isdir[i]) {
					char nd[96];
					if (dir[strlen(dir) - 1] == '/')
						snprintf(nd, sizeof(nd), "%s%s",
							 dir, names[i]);
					else
						snprintf(nd, sizeof(nd), "%s/%s",
							 dir, names[i]);
					snprintf(dir, sizeof(dir), "%s", nd);
					sel = 0;
					continue;
				}
				if (i >= 0 && i < n) {
					if (dir[strlen(dir) - 1] == '/')
						snprintf(out, out_len, "%s%s",
							 dir, names[i]);
					else
						snprintf(out, out_len, "%s/%s",
							 dir, names[i]);
					return 1;
				}
				continue;
			}

			if (sd_gpio_pressed(sd_back_pin())) {
				while (sd_gpio_pressed(sd_back_pin()))
					mdelay(20);
				return 0;
			}

			{
				int k = sd_scan_key();
				int up = sd_gpio_pressed(SD_GPIO_UP) ||
					 (!sd_is_konkr() && k == SD_VOLUP_IDX);
				int down = sd_gpio_pressed(SD_GPIO_DOWN) ||
					   (!sd_is_konkr() && k == SD_VOLDOWN_IDX);

				if (up && !down) {
					sel = (sel + cnt - 1) % cnt;
					sd_wait_release();
				} else if (down && !up) {
					sel = (sel + 1) % cnt;
					sd_wait_release();
				} else if (k >= 0) {
					sd_wait_release();
				}
			}
			mdelay(20);
		}

		/* 选择了「重新选择分区」：回外层重新选分区 */
		sel = 0;
	}
}

static int sd_pick_entry(void)
{
	const char *labels[SD_ENTRY_MAX + 3];
	const char *bodies[SD_ENTRY_MAX + 3];
	int n = sd_entry_count;
	int sel = 0;
	int expanded = 1;
	int i;
	int idx_browse;
	int idx_back;
	const char *note;

	/* 置顶：Android 走 LK 的正常启动流程（当前活动槽）。 */
	labels[0] = "Android（正常启动）";
	bodies[0] = "使用正常启动流程，引导当前活动槽的 Android 系统";
	for (i = 0; i < n; i++) {
		labels[i + 1] = sd_entries[i].label;
		bodies[i + 1] = sd_entries[i].desc;
	}
	labels[n + 1] = "浏览分区文件";
	bodies[n + 1] = "先选 FAT 分区（TF 卡或内部），再浏览并直接引导 boot.img / KERNEL";
	idx_browse = n + 1;
	labels[n + 2] = "关闭";
	bodies[n + 2] = "关闭下拉菜单";
	idx_back = n + 2;
	n += 3;

	if (sd_no_card)
		note = "未检测到 TF 卡：仅显示内部 eMMC 与 Android 启动项";
	else if (sd_entry_count)
		note = "选中后按确认启动";
	else
		note = "没有自动识别到引导目录；可用「浏览分区文件」手动选 boot.img";
	(void)note;
	(void)idx_browse;

	bm_menu_gui_pick_invalidate();
	bm_menu_gui_dropdown_invalidate();
	for (;;) {
		int k;
		int up;
		int down;

		/* UI 预览阶段：启动选项整页改为下拉选择，确认只更新/收起，不接入启动流程。 */
		bm_menu_gui_dropdown("启动选项 (TF/内部)", "选择要启动的引导项",
				     sd_fb_status(),
				     "方向键/音量键 移动   A 选择/收起   B 返回",
				     "启动选项", labels[sel], bodies[sel], labels,
				     n, sel, expanded);

		if (sd_confirm_pressed()) {
			while (sd_confirm_pressed())
				mdelay(20);
			if (!expanded) {
				expanded = 1;
				continue;
			}
			if (sel == idx_back)
				return -1;	/* 关闭 */
			/* TODO: 接入启动流程后，在这里处理 Android / 浏览 / 条目启动。
			 * 当前先只做 UI：选中后收起下拉，不触发启动。 */
			expanded = 0;
			continue;
		}
		if (sd_gpio_pressed(sd_back_pin())) {
			while (sd_gpio_pressed(sd_back_pin()))
				mdelay(20);
			return -1;	/* B：返回 */
		}

		k = sd_scan_key();
		up = sd_gpio_pressed(SD_GPIO_UP) ||
		     (!sd_is_konkr() && k == SD_VOLUP_IDX);
		down = sd_gpio_pressed(SD_GPIO_DOWN) ||
		       (!sd_is_konkr() && k == SD_VOLDOWN_IDX);

		if (up && !down) {
			if (expanded)
				sel = (sel + n - 1) % n;
			sd_wait_release();
		} else if (down && !up) {
			if (expanded)
				sel = (sel + 1) % n;
			sd_wait_release();
		} else if (k >= 0) {
			sd_wait_release();
		}
		mdelay(20);
	}
}


/* ---------------- DTBO 容器（多 DTB 选一） ----------------
 * dtbs.img 是 Android DTBO 表格式：字段 big-endian，custom[0..3] 存机型短码。
 * LK 按"板型索引 -> id"再按短码匹配，选中后折叠成单条目，boot_info 会读
 * 第一条作为 main dtb（它按 header(32)+count*entry(32) 算偏移）。
 */
#define SD_DTBO_MAGIC	0xd7b7ab1eu

static int sd_board_is_generic(void)
{
	return (!lk_board_name[0] || strstr(lk_board_name, "通用") != NULL);
}

static u32 sd_be32(const u8 *p)
{
	return ((u32)p[0] << 24) | ((u32)p[1] << 16) |
	       ((u32)p[2] << 8) | (u32)p[3];
}

static void sd_put_be32(u8 *p, u32 v)
{
	p[0] = (u8)(v >> 24);
	p[1] = (u8)(v >> 16);
	p[2] = (u8)(v >> 8);
	p[3] = (u8)v;
}

/* LK 板型索引 -> dtbs.img 里的短码 */
static const char *sd_dtb_tag_for_board(int idx)
{
	switch (idx) {
	case 1:  return "apamini";	/* AYANEO Pocket Air Mini */
	case 2:  return "kpa";		/* Konkr Pocket Advance */
	default: return NULL;
	}
}

/* 在 blob 里找一段 ASCII（DTB 的 model 值就是明文存着的） */
static int sd_blob_has(const u8 *p, u32 n, const char *needle)
{
	u32 nl = (u32)strlen(needle);
	u32 i;

	if (!nl || n < nl)
		return 0;
	for (i = 0; i + nl <= n; i++)
		if (!memcmp(p + i, needle, nl))
			return 1;
	return 0;
}


#define SD_DTBO_MAX_ENTRIES	32

/*
 * 只读取选中的那份 FDT，避免把整个 dtbs.img 塞进 200KB 缓冲区。
 * out 输出一个折叠后的单条目 DTBO 表（header 32 + entry 32 + FDT）。
 * 返回：0 成功，-1 文件/格式错误（可回退 board.dtb），-2 容器有效但没有
 * 匹配到当前机型。
 */
static int sd_dtbo_select_file(const char *path, u8 *out, u32 outcap,
			       u32 *outlen)
{
	FIL f;
	UINT br = 0;
	u8 hdr[32];
	u8 ents[SD_DTBO_MAX_ENTRIES * 32];
	u32 fsz, esz, cnt, eoff, i;
	char full[LK_BOARD_NAME];
	char *tok[8];
	int nt = 0, k, rc;
	char *sp;

	*outlen = 0;

	rc = f_open(&f, path, FA_READ);
	if (rc != FR_OK)
		return -1;
	fsz = (u32)f_size(&f);
	if (fsz < 32) {
		f_close(&f);
		return -1;
	}
	rc = f_read(&f, hdr, sizeof(hdr), &br);
	if (rc != FR_OK || br != sizeof(hdr)) {
		f_close(&f);
		return -1;
	}

	/* 单 FDT：直接读，保持旧行为 */
	if (sd_be32(hdr) != SD_DTBO_MAGIC) {
		if (fsz > outcap) {
			f_close(&f);
			return -1;
		}
		f_lseek(&f, 0);
		rc = f_read(&f, out, fsz, &br);
		f_close(&f);
		if (rc != FR_OK || br != fsz)
			return -1;
		*outlen = fsz;
		return 0;
	}

	esz = sd_be32(hdr + 12);
	cnt = sd_be32(hdr + 16);
	eoff = sd_be32(hdr + 20);
	if (!cnt || esz != 32 || cnt > SD_DTBO_MAX_ENTRIES ||
	    eoff + cnt * esz > fsz) {
		f_close(&f);
		return -1;
	}
	f_lseek(&f, eoff);
	rc = f_read(&f, ents, cnt * esz, &br);
	if (rc != FR_OK || br != cnt * esz) {
		f_close(&f);
		return -1;
	}

	snprintf(full, sizeof(full), "%s", lk_board_name);
	sp = full;
	while (*sp && nt < 8) {
		while (*sp == ' ')
			sp++;
		if (!*sp)
			break;
		tok[nt++] = sp;
		while (*sp && *sp != ' ')
			sp++;
		if (*sp)
			*sp++ = '\0';
	}
	if (!nt) {
		f_close(&f);
		return -1;
	}
	for (i = 0; i < (u32)nt; i++)
		if (strstr(tok[i], "通用")) {
			f_close(&f);
			return -1;
		}

	for (k = 0; k < nt; k++) {
		char needle[LK_BOARD_NAME];
		int n = 0;

		for (i = (u32)k; i < (u32)nt; i++)
			n += snprintf(needle + n, sizeof(needle) - (size_t)n,
				      "%s%s", i > (u32)k ? " " : "", tok[i]);
		if (n <= 0)
			continue;

		for (i = 0; i < cnt; i++) {
			const u8 *e = ents + i * esz;
			u32 dsz = sd_be32(e);
			u32 doff = sd_be32(e + 4);

			if (!dsz || doff + dsz > fsz || 64 + dsz > outcap)
				continue;
			f_lseek(&f, doff);
			rc = f_read(&f, out + 64, dsz, &br);
			if (rc != FR_OK || br != dsz)
				continue;
			if (!sd_blob_has(out + 64, dsz, needle))
				continue;

			memcpy(out, hdr, 32);
			sd_put_be32(out + 4, 64 + dsz);
			sd_put_be32(out + 12, 32);
			sd_put_be32(out + 16, 1);
			sd_put_be32(out + 20, 32);
			sd_put_be32(out + 32, dsz);
			sd_put_be32(out + 36, 64);
			memcpy(out + 40, e + 8, 8);
			memcpy(out + 48, e + 16, 16);
			f_close(&f);
			*outlen = 64 + dsz;
			return 0;
		}
	}

	f_close(&f);
	return -2;
}

/* 按机型名逐级匹配：
 *   先试全名（如 "Konkr Pocket Advance"）；
 *   不中就删掉最左边一个词再试（"Pocket Advance"），
 *   直到只剩最后一个词（"Advance"）。
 * 这样机型名和 DTB /model 有细微差异时也能命中。 */
static int sd_dtb_pick_by_name(const u8 *p, u32 size, u32 esz, u32 cnt, u32 eoff)
{
	char full[LK_BOARD_NAME];
	char *tok[8];
	int nt = 0, k, i;
	char *s;

	snprintf(full, sizeof(full), "%s", lk_board_name);
	s = full;
	while (*s && nt < 8) {
		while (*s == ' ')
			s++;
		if (!*s)
			break;
		tok[nt++] = s;
		while (*s && *s != ' ')
			s++;
		if (*s)
			*s++ = '\0';
	}
	if (!nt)
		return -1;

	/* 记录是「通用」时不要按名字猜，交给面板判断 */
	for (i = 0; i < nt; i++)
		if (strstr(tok[i], "通用"))
			return -1;

	for (k = 0; k < nt; k++) {
		char needle[LK_BOARD_NAME];
		int n = 0;

		for (i = k; i < nt; i++)
			n += snprintf(needle + n, sizeof(needle) - (size_t)n,
				      "%s%s", i > k ? " " : "", tok[i]);
		if (n <= 0)
			continue;
		for (i = 0; i < (int)cnt; i++) {
			const u8 *e = p + eoff + (u32)i * esz;
			u32 dsz = sd_be32(e), doff = sd_be32(e + 4);

			if (dsz && doff + dsz <= size &&
			    sd_blob_has(p + doff, dsz, needle))
				return i;
		}
	}
	return -1;
}

/* 返回选中条目下标：
 *   -1 = 不是 DTBO 容器（单个 FDT，直接用）
 *   -2 = 是 DTBO 容器，但按机型名一个都没匹配到（上层弹窗回主菜单）
 * 匹配方式：机型名逐级匹配（全名 -> 去掉最左一个词 -> ...）。
 * 没有兜底：匹配不到就是匹配不到。
 */
static int sd_dtbo_pick(const u8 *p, u32 size)
{
	u32 esz, cnt, eoff;
	int hit;

	if (size < 32 || sd_be32(p) != SD_DTBO_MAGIC)
		return -1;
	esz = sd_be32(p + 12);
	cnt = sd_be32(p + 16);
	eoff = sd_be32(p + 20);
	if (!cnt || esz < 32 || eoff + cnt * esz > size)
		return -1;

	hit = sd_dtb_pick_by_name(p, size, esz, cnt, eoff);
	return (hit >= 0) ? hit : -2;
}

/* 折叠成单条目容器，返回新的有效长度 */
static u32 sd_dtbo_collapse(u8 *p, u32 size)
{
	int idx = sd_dtbo_pick(p, size);
	u32 esz, eoff, target, dsz, doff, id, rev;
	u8 cust[16];
	const u8 *e;

	if (idx == -1)
		return size;		/* 单个 FDT */
	if (idx < 0)
		return 0;		/* DTBO 但没有匹配到机型 */

	esz = sd_be32(p + 12);
	eoff = sd_be32(p + 20);
	e = p + eoff + (u32)idx * esz;
	dsz = sd_be32(e);
	doff = sd_be32(e + 4);
	id = sd_be32(e + 8);
	rev = sd_be32(e + 12);
	memcpy(cust, e + 16, sizeof(cust));

	target = 32 + 32;	/* boot_info: 头部 32 + 1 个条目 32 */
	if (doff != target)
		memmove(p + target, p + doff, dsz);

	sd_put_be32(p + 4, target + dsz);	/* total_size */
	sd_put_be32(p + 12, 32);		/* entry_size */
	sd_put_be32(p + 16, 1);			/* entry_count */
	sd_put_be32(p + 20, 32);		/* entries_offset */
	sd_put_be32(p + 32, dsz);		/* entry[0].dt_size */
	sd_put_be32(p + 36, target);		/* entry[0].dt_offset */
	sd_put_be32(p + 40, id);
	sd_put_be32(p + 44, rev);
	memcpy(p + 48, cust, sizeof(cust));

	return target + dsz;
}

/* 返回 dtbs.img/board.dtb 里实际 FDT 的地址：
 * 单 FDT 直接就是 p；dtbs.img 折叠后是 boot_info 表 + 条目 + FDT。 */
static u8 *sd_dtb_fdt(u8 *p)
{
	if (sd_be32(p) == 0xD7B7AB1E) {
		u32 eoff = sd_be32(p + 20);
		u32 doff = sd_be32(p + eoff + 4);
		return p + doff;
	}
	return p;
}

/* 设备特化参数：在 DTB 还完好的时候先把 /chosen/bootargs 取出来，
 * 等 bootargs_init() 之后再追加，避免 tags 里的 DTB 尚未就位的问题。 */
static char sd_dtb_bootargs[512];

static void sd_dtb_take_bootargs(u8 *blob)
{
	u8 *f = sd_dtb_fdt(blob);
	int cho, blen = 0;
	const char *ba;

	sd_dtb_bootargs[0] = '\0';
	cho = fdt_path_offset((void *)f, "/chosen");
	if (cho < 0)
		return;
	ba = fdt_getprop((void *)f, cho, "bootargs", &blen);
	if (!ba || blen <= 0)
		return;
	if ((u32)blen >= sizeof(sd_dtb_bootargs))
		blen = sizeof(sd_dtb_bootargs) - 1;
	memcpy(sd_dtb_bootargs, ba, blen);
	sd_dtb_bootargs[blen] = '\0';
}

/* 把选中的 DTB 安装到内核真正使用的 tags_addr。
 *
 * LK 启动时 bldr_load_dtb() 已经把 boot_a 里的 DTB 放在 LK_DT_BASE，
 * 而 bootargs_init()/boot_linux_fdt() 都直接用这个地址。SD 路径如果只把
 * dtbs.img 读进自己的缓冲区、不覆盖 tags_addr，内核拿到的会是 boot_a 的
 * DTB（boot_a 是 Android 时就是原厂 DTB），表现为背光亮、全黑。
 *
 * get_main_dtb_load_addr()/size 由 load_bootinfo_bootimg() 给出：
 * dtbs.img 折叠后是一个单条目 DTBO 表，它会指向表里的真正 FDT。 */
static void sd_dtb_install(void)
{
	u32 src = get_main_dtb_load_addr();
	u32 dsz = get_main_dtb_size();

	if (!src || !dsz || dsz >= 512 * 1024)
		return;

	memcpy((void *)get_tags_addr(), (void *)src, dsz);
	/* 和 prepare_kernel_dtb() 一样扩大 totalsize，给后面写
	 * /chosen/bootargs 留空间。 */
	fdt_set_totalsize((void *)get_tags_addr(), 512 * 1024);
}

/* 读目录里的 DTB：优先 dtbs.img（按机型选一条），否则 board.dtb。
 * line 输出说明行；ba 输出选中 DTB 的 /chosen/bootargs（用于展示拼好的 cmdline）。 */
static void sd_dtb_info(const char *dir, char *line, int line_len,
			char *ba, int ba_len)
{
	char path[96], st[64];
	u32 sz = 0;
	int rc;

	line[0] = '\0';
	if (ba && ba_len)
		ba[0] = '\0';

	snprintf(path, sizeof(path), "%s/dtbs.img", dir);
	sd_stage("dtbs: 选择机型 …");
	rc = sd_dtbo_select_file(path, sd_dtbs_buf, sizeof(sd_dtbs_buf), &sz);
	snprintf(st, sizeof(st), "dtbs: select rc=%d sz=%u KB",
		 rc, (unsigned)(sz >> 10));
	sd_stage(st);

	if (rc == 0) {
		u8 *f = sd_dtb_fdt(sd_dtbs_buf);
		char tag[17];
		const char *m;
		int mlen = 0, off;

		if (sd_be32(sd_dtbs_buf) == SD_DTBO_MAGIC) {
			memcpy(tag, sd_dtbs_buf + 48, 16);
			tag[16] = '\0';
		} else {
			snprintf(tag, sizeof(tag), "%s", "single");
		}

		m = fdt_getprop((void *)f, 0, "model", &mlen);
		snprintf(line, line_len,
			 lk_t("DTB: dtbs.img -> %s (%s)",
			      "DTB: dtbs.img -> %s (%s)"),
			 (m && mlen > 0) ? m : "未知", tag);
		off = fdt_path_offset((void *)f, "/chosen");
		if (off >= 0 && ba && ba_len) {
			const char *b;
			int blen = 0;

			b = fdt_getprop((void *)f, off, "bootargs", &blen);
			if (b && blen > 0) {
				int n = blen < ba_len - 1 ? blen : ba_len - 1;

				memcpy(ba, b, (size_t)n);
				ba[n] = '\0';
			}
		}
		sd_stage("dtbs: 解析完成");
		return;
	}

	if (rc == -2) {
		snprintf(line, line_len, "%s",
			 lk_t("DTB: dtbs.img（没有匹配到机型）",
			      "DTB: dtbs.img (no matching model)"));
		return;
	}

	snprintf(path, sizeof(path), "%s/board.dtb", dir);
	sd_stage("dtbs: 读 board.dtb …");
	if (sd_read_file(path, sd_dtbs_buf, &sz) == 0 && sz > 32) {
		snprintf(line, line_len, "%s",
			 lk_t("DTB: board.dtb（单机型）",
			      "DTB: board.dtb (single model)"));
		return;
	}
	snprintf(line, line_len, "%s",
		 lk_t("DTB: 缺少 dtbs.img / board.dtb",
		      "DTB: missing dtbs.img / board.dtb"));
}

/* 直接启动指定路径的 Android boot image（ROCKNIX KERNEL / boot.img 都适用）。
 * cmdline_dir 用来找同目录下的 cmdline.txt；传 NULL 则用默认参数。 */
static void sd_progress(const char *label, const char *loading, int percent)
{
	if (!sd_boot_quiet && !lk_bootlog_active())
		bm_menu_gui_progress("正在启动", label, sd_fb_status(),
				     "正在启动，请稍候...", loading, percent);
}

static void sd_boot_file(const char *file, const char *label,
			 const char *cmdline_dir)
{
	u8 *base = (u8 *)LK_DL_BASE;
	struct bootimg_hdr *bh = (struct bootimg_hdr *)base;
	u32 sz = 0;
	u32 rsz;
	u32 dtboff = 0;

	sd_progress(label, "正在读取 KERNEL…", 10);

	if (sd_read_file(file, base, &sz) != 0 ||
	    sz < sizeof(struct bootimg_hdr)) {
		bm_menu_gui_message("启动选项 (TF/内部)", "读不出这个文件",
				    sd_fb_status(),
				    "文件不存在、读坏了，或者太大了", "A/B 返回");
		sd_wait_power();
		return;
	}

	sd_progress(label, "正在准备启动...", 30);

	if (memcmp(bh->magic, BOOTIMG_MAGIC, BOOTIMG_MAGIC_SZ) != 0) {
		bm_menu_gui_message("启动选项 (TF/内部)", "这个文件不能启动",
				    sd_fb_status(),
				    "它不是 boot.img / ROCKNIX KERNEL（缺少 ANDROID! 头）",
				    "A/B 返回");
		sd_wait_power();
		return;
	}

	/* 不沿用别的平台的加载地址，统一到 LK 的固定窗口。 */
	bh->kernel_addr = LK_KERNEL_64_BASE;
	bh->ramdisk_addr = LK_RAMDISK_BASE;
	bh->tags_addr = LK_DT_BASE;
	if (bh->header_version >= 2)
		bh->dtb_addr = LK_DT_BASE;
	if (bh->page_sz != 2048 && bh->page_sz != 4096)
		bh->page_sz = 2048;

	/* boot image 的 dtb 段如果是 DTBO 容器（多 DTB），先按机型选一份 */
	if (bh->header_version >= 2 && bh->dtb_size) {
		u32 pg = bh->page_sz;

		dtboff = pg +
			ROUNDUP(bh->kernel_sz, pg) +
			ROUNDUP(bh->ramdisk_sz, pg) +
			ROUNDUP(bh->second_sz, pg) +
			ROUNDUP(bh->recovery_dtbo_size, pg);

		if (dtboff + 32 <= sz) {
			u32 nd = sd_dtbo_collapse(base + dtboff, bh->dtb_size);

			if (nd == 0) {
				if (sd_board_is_generic())
					bm_menu_gui_message("启动选项 (TF/内部)",
							    "未设定机型", sd_fb_status(),
							    "当前是 MT6785（通用）配置，这个镜像里有多份 DTB，无法确定用哪一份。",
							    "请返回主菜单选『设定机型』");
				else
					bm_menu_gui_message("启动选项 (TF/内部)",
							    "没有匹配到 DTB", sd_fb_status(),
							    "镜像里的 DTB 和当前机型名都不匹配",
							    "A/B 返回主菜单");
				sd_wait_power();
				return;
			}
			if (nd != bh->dtb_size)
				bh->dtb_size = nd;
			sd_dtb_take_bootargs(base + dtboff);
		}
	}

	if (load_bootinfo_bootimg(base) != 0) {
		bm_menu_gui_message("启动选项 (TF/内部)", "启动失败",
				    sd_fb_status(), "解析 KERNEL 失败",
				    "A/B 返回");
		sd_wait_power();
		return;
	}

	sd_progress(label, "正在准备启动 Linux...", 65);
	set_bootimg_loaded((uint32_t)base);
	rsz = get_ramdisk_real_sz();
#ifdef MTK_3LEVEL_PAGETABLE
	/* 和 boot_linux_from_storage() 一样：ramdisk 目标区必须先建 MMU 映射，
	 * 否则 memcpy 到未映射地址会直接挂住（SD 启动黑屏的根因）。 */
	arch_mmu_map((uint64_t)get_ramdisk_target_addr(),
		     (uint32_t)get_ramdisk_target_addr(),
		     MMU_MEMORY_TYPE_NORMAL_WRITE_BACK | MMU_MEMORY_AP_P_RW_U_NA,
		     ROUNDUP(LK_RAMDISK_MAX_SIZE, PAGE_SIZE));
#endif

	if (rsz)
		memcpy((void *)get_ramdisk_target_addr(),
		       (void *)get_ramdisk_addr(), rsz);
	/* 用镜像自带的 DTB 覆盖 tags_addr，否则内核会拿到 boot_a 的 DTB。 */
	sd_dtb_install();
	bootargs_init((void *)get_tags_addr());
	/* 通用参数来自 cmdline.txt（在后，可覆盖 DTB 里的同名项） */
	cmdline_append(cmdline_dir ? sd_cmdline_text(cmdline_dir)
					 : sd_cmdline_default());

	sd_progress(label, "正在启动 Linux…", 90);

	/* 调试日志打开时，真正启动前切到黑底滚动日志。 */
	lk_bootlog_enable();
	udc_stop();
	boot_linux((void *)get_kernel_target_addr(), (unsigned *)get_tags_addr(),
		   board_machtype(),
		   rsz ? (void *)get_ramdisk_target_addr() : NULL, rsz);

	bm_menu_gui_message("启动选项 (TF/内部)", "启动失败", sd_fb_status(),
			    "boot_linux 返回了", "A/B 返回");
	sd_wait_power();
}

/* 菜单里的 ROCKNIX KERNEL 项 */
static void sd_boot_kernel(int sel)
{
	if (sd_mount_vol(sd_entries[sel].mmc, sd_entries[sel].base) != 0) {
		bm_menu_gui_message("启动选项 (TF/内部)", "挂载失败",
				    sd_fb_status(), "无法重新挂载该分区", "A/B 返回");
		sd_wait_power();
		return;
	}
	sd_boot_file(sd_entries[sel].file, sd_entries[sel].label,
		     sd_entries[sel].dir);
}

static void sd_boot(int sel)
{
	u8 *base = (u8 *)LK_DL_BASE;
	struct bootimg_hdr *bh = (struct bootimg_hdr *)base;
	u32 ksz = 0, rsz = 0, dsz = 0, off;
	char kpath[96], rpath[96], dpath[96], tpath[96];
	const char *dtb_label = "dtbs.img";
	int e1, e2, e3;

	if (sd_entries[sel].kind == 1) {
		sd_boot_kernel(sel);
		return;
	}

	sd_stage("boot: 重新挂载分区 …");
	if (sd_mount_vol(sd_entries[sel].mmc, sd_entries[sel].base) != 0) {
		bm_menu_gui_message("启动选项 (TF/内部)", "挂载失败",
				    sd_fb_status(), "无法重新挂载该分区", "A/B 返回");
		sd_wait_power();
		return;
	}

	snprintf(kpath, sizeof(kpath), "%s/%s", sd_entries[sel].dir,
		 sd_entries[sel].kname[0] ? sd_entries[sel].kname :
		 "Image.gz");
	snprintf(rpath, sizeof(rpath), "%s/%s", sd_entries[sel].dir,
		 sd_entries[sel].rname[0] ? sd_entries[sel].rname :
		 "initramfs.gz");
	snprintf(dpath, sizeof(dpath), "%s/board.dtb", sd_entries[sel].dir);


	/* Boot log disabled here: its video-console mode leaves the panel
	 * black when the kernel takes over. */
	sd_progress(sd_entries[sel].label, "正在读取引导文件…", 10);

	e1 = sd_read_checked(kpath, base + 2048, &ksz, 0, 1);
	sd_stage("boot: 内核读完");
	sd_progress(sd_entries[sel].label, "正在读取 initramfs…", 35);
	off = 2048 + ((ksz + 2047) & ~2047u);
	e2 = sd_read_checked(rpath, base + off, &rsz, 0, 1);
	sd_stage("boot: initramfs 读完");
	sd_progress(sd_entries[sel].label, "正在准备 DTB…", 55);
	off += ((rsz + 2047) & ~2047u);

	/* DTB：优先用目录里的 dtbs.img（多机型容器，按机型选一份）；
	 * 没有才退回旧的单个 board.dtb —— 两条路径都保留。 */
	snprintf(tpath, sizeof(tpath), "%s/dtbs.img", sd_entries[sel].dir);
	sd_stage("boot: 读 dtbs.img …");
	{
		int drc = sd_dtbo_select_file(tpath, base + off, 512 * 1024, &dsz);

		if (drc == 0) {
			sd_stage("boot: DTB 选择完成");
			e3 = 0;
		} else if (drc == -2) {
			if (sd_board_is_generic())
				bm_menu_gui_message("启动选项 (TF/内部)",
						    "未设定机型", sd_fb_status(),
						    "当前是 MT6785（通用）配置，dtbs.img 里有多份 DTB，无法确定用哪一份。",
						    "请返回主菜单选『设定机型』");
			else
				bm_menu_gui_message("启动选项 (TF/内部)",
						    "没有匹配到 DTB", sd_fb_status(),
						    "dtbs.img 里没有与当前机型名匹配的 DTB",
						    "A/B 返回主菜单");
			sd_wait_power();
			return;
		} else {
			dtb_label = "board.dtb";
			e3 = sd_read_checked(dpath, base + off, &dsz, 1, 0);
		}
	}
	if (!e3)
		sd_dtb_take_bootargs(base + off);

	sd_progress(sd_entries[sel].label, "正在组装 boot.img…", 75);

	if (e1 || e2 || e3) {
		char why[80];

		snprintf(why, sizeof(why), "%s：%s",
			 e1 ? (sd_entries[sel].kname[0] ?
			       sd_entries[sel].kname : "Image.gz") :
			 e2 ? (sd_entries[sel].rname[0] ?
			       sd_entries[sel].rname : "initramfs.gz") :
			 dtb_label,
			 sd_err_detail[0] ? sd_err_detail : "文件不可用");
		bm_menu_gui_message("启动选项 (TF/内部)", "引导文件无效", sd_fb_status(),
				    why, "A/B 返回");
		sd_wait_power();
		return;
	}

	sd_stage("boot: 组装 boot.img 头 …");
	memset(bh, 0, 2048);
	memcpy(bh->magic, BOOTIMG_MAGIC, BOOTIMG_MAGIC_SZ);
	strcpy((char *)bh->name, "linux");
	/* 这里只保留 LK 自己解析用的 bootopt（决定 64 位内核），
	 * 真正的内核命令行由 TF 卡上的 cmdline.txt 提供。 */
	strcpy((char *)bh->cmdline, "bootopt=64S3,32N2,64N2 buildvariant=user");
	bh->kernel_sz = ksz;
	bh->kernel_addr = LK_KERNEL_64_BASE;
	bh->ramdisk_sz = rsz;
	bh->ramdisk_addr = LK_RAMDISK_BASE;
	bh->tags_addr = LK_DT_BASE;
	bh->page_sz = 2048;
	bh->header_version = 2;
	bh->header_size = sizeof(struct bootimg_hdr);
	bh->dtb_size = dsz;
	bh->dtb_addr = LK_DT_BASE;

	if (load_bootinfo_bootimg(base) != 0) {
		bm_menu_gui_message("启动选项 (TF/内部)", "启动失败",
				    sd_fb_status(), "解析 boot.img 失败",
				    "A/B 返回");
		sd_wait_power();
		return;
	}
	sd_stage("boot: boot.img 解析完成");
	sd_progress(sd_entries[sel].label, "正在准备启动 Linux...", 65);

	set_bootimg_loaded((uint32_t)base);
#ifdef MTK_3LEVEL_PAGETABLE
	/* 和 boot_linux_from_storage() 一样：ramdisk 目标区必须先建 MMU 映射，
	 * 否则 memcpy 到未映射地址会直接挂住（SD 启动黑屏的根因）。 */
	arch_mmu_map((uint64_t)get_ramdisk_target_addr(),
		     (uint32_t)get_ramdisk_target_addr(),
		     MMU_MEMORY_TYPE_NORMAL_WRITE_BACK | MMU_MEMORY_AP_P_RW_U_NA,
		     ROUNDUP(LK_RAMDISK_MAX_SIZE, PAGE_SIZE));
#endif

	memcpy((void *)get_ramdisk_target_addr(), (void *)get_ramdisk_addr(),
	       get_ramdisk_real_sz());
	sd_stage("boot: ramdisk 拷贝完成");
	/* 用卡上的 DTB 覆盖 tags_addr，否则内核会拿到 boot_a 的 DTB。 */
	sd_dtb_install();
	sd_stage("boot: DTB 安装完成");
	bootargs_init((void *)get_tags_addr());
	sd_stage("boot: bootargs 完成");
	/* 设备特化参数由 bootargs_init() 从卡上 DTB 的 /chosen/bootargs 读取；
	 * 通用参数来自 TF 卡的 cmdline.txt（在后可覆盖）。 */
	cmdline_append(sd_cmdline_text(sd_entries[sel].dir));

	sd_progress(sd_entries[sel].label, "正在启动 Linux…", 95);
	/* 调试日志打开时，真正启动前切到黑底滚动日志。 */
	lk_bootlog_enable();
	udc_stop();
	sd_stage("boot: boot_linux …");
	boot_linux((void *)get_kernel_target_addr(), (unsigned *)get_tags_addr(),
		   board_machtype(), (void *)get_ramdisk_target_addr(),
		   get_ramdisk_real_sz());
	sd_stage("boot: boot_linux 返回");

	bm_menu_gui_message("启动选项 (TF/内部)", "启动失败", sd_fb_status(),
			    "boot_linux 返回了", "A/B 返回");
	sd_wait_power();
}

/* 菜单显示后做一次探测（旧图形版行为）：只影响信息卡，不阻塞开机。 */
static void sd_pad_init(void);

int bm_sd_probed;
int bm_sd_present;
u64 bm_sd_bytes;

void bm_sd_forget(void)
{
	bm_sd_probed = 0;
	bm_sd_present = 0;
	bm_sd_bytes = 0;
}

void bm_sd_probe(void)
{
	struct mmc_card *card;
	int i, rc = -1;

	if (bm_sd_probed)
		return;
	bm_sd_probed = 1;

	if (!lk_board()->sd_init)
		return;

	/* loader/preloader 可能已经初始化过卡：直接沿用，别重复 init。 */
	card = mmc_get_card(1);
	if (card && card->blklen && card->nblks)
		goto found;

	sd_pad_init ();
	for (i = 0; i < 3; i++) {
		(void)sd_sd_power();
		mdelay(200 + i * 300);
		rc = mmc_init(1, MSDC_MODE_PIO);
		if (rc == 0) {
			card = mmc_get_card(1);
			if (card && card->blklen && card->nblks)
				break;
		}
		dprintf(CRITICAL, "sd: probe try %d failed rc=%d\n", i, rc);
	}

	if (!card || !card->blklen || !card->nblks) {
		dprintf(CRITICAL, "sd: probe unusable (last rc=%d)\n", rc);
		return;
	}

found:
	bm_sd_present = 1;
	bm_sd_bytes = (u64)card->blklen * card->nblks;
}

#define ARMDECK_SD_DEBUG 0

static void sd_pad_init(void)
{
	MSDC_SET_FIELD(MSDC1_GPIO_MODE16, 0xFF000000, 0x11);
	MSDC_SET_FIELD(MSDC1_GPIO_MODE17, 0x0000FFFF, 0x1111);
}

/*
 * 正常「启动选项」共用的 SD 初始化/挂载/扫描。
 * quiet=0：失败时显示提示并等按键；quiet=1：静默返回。
 */
static int sd_prepare(int quiet)
{
	struct mmc_card *card = NULL;
	BYTE ptype = 0;
	DWORD base;
	int rc, try;

	if (lk_board_index == 0) {
		if (!quiet) {
			bm_menu_gui_message("启动选项 (TF/内部)", "未选择机型",
					    sd_fb_status(),
					    "请先在主菜单「设定机型」里选择 Air Mini 或 Konkr，\n"
					    "再进入启动选项。",
					    "A 返回");
			sd_wait_power();
		}
		return -1;
	}

	/* 机型 profile 的总开关：sd_init=0 时 LDO、MSDC1 都不许碰。 */
	if (!lk_board()->sd_init) {
		if (!quiet) {
			bm_menu_gui_message("启动选项 (TF/内部)", "未配置",
					    sd_fb_status(),
					    "该机型未配置 SD 初始化。",
					    "A 返回");
			sd_wait_power();
		}
		return -1;
	}

	if (!quiet)
		bm_menu_gui_message("启动选项 (TF/内部)", "扫描中",
				    sd_fb_status(), "正在扫描 TF 卡…", NULL);

	sd_no_card = 0;
	sd_stage("1 gpio/pad 初始化");
	sd_gpio_init();
	sd_pad_init();
	/* 菜单探测后电轨应已关闭；这里再关一次，保证是冷启动状态。 */
	sd_stage("2 关闭 SD 电轨");
	sd_sd_power_off();
	sd_stage("3 电轨已关，等待 50ms");
	mdelay(50);
	for (try = 0; try < 3; try++) {
		char st[64];

		snprintf(st, sizeof(st), "4 上电 try %d", try + 1);
		sd_stage(st);
		rc = sd_sd_power();
		snprintf(st, sizeof(st), "5 上电完成 rc=%d", rc);
		sd_stage(st);
		mdelay(200 + try * 200);
		snprintf(st, sizeof(st), "6 mmc_init try %d …", try + 1);
		sd_stage(st);
		rc = mmc_init(1, MSDC_MODE_PIO);
		snprintf(st, sizeof(st), "7 mmc_init rc=%d", rc);
		sd_stage(st);
		if (rc == 0) {
			card = mmc_get_card(1);
			if (card && card->blklen && card->nblks) {
				sd_stage("8 读扇区 0 …");
				rc = mmc_block_read(1, 0, 1,
						    (unsigned long *)sd_sect);
				snprintf(st, sizeof(st), "9 读扇区 0 rc=%d", rc);
				sd_stage(st);
				if (rc == 0)
					break;
			}
		}
		card = NULL;
		dprintf(CRITICAL, "sd: init retry %d rc=%d\n", try, rc);
		sd_sd_power_off();
		mdelay(100);
	}
	if (!card) {
		/* No SD is not fatal: still list Android and the internal ESP. */
		sd_no_card = 1;
		sd_sd_power_off();
		sd_stage("10 无卡，只扫描内部");
		dprintf(CRITICAL, "sd: no card, scan internal only\n");
	} else {
		char st[64];

		sd_stage("10 查找 FAT 分区 …");
		base = lk_fat_find_partition(1, 0, &ptype);
		snprintf(st, sizeof(st), "11 分区 base=0x%x",
			 (unsigned)base);
		sd_stage(st);
		lk_fat_set_vol(0, 1, base);
		sd_stage("12 挂载 FAT …");
		for (try = 0; try < 3; try++) {
			rc = f_mount(&sd_fs, "0:", 1);
			if (rc == FR_OK)
				break;
			mdelay(50);
		}
		snprintf(st, sizeof(st), "13 挂载 rc=%d", rc);
		sd_stage(st);
		if (rc != FR_OK) {
			sd_no_card = 1;
			dprintf(CRITICAL, "sd: mount failed, scan internal only\n");
		}
	}

	/* Scan mmc1 and mmc0.  Even with no SD this finds the internal ESP,
	 * and sd_pick_entry() always prepends the Android normal-boot item. */
	sd_stage("14 开始扫描引导项");
	sd_scan_entries();
	sd_stage("15 扫描完成");
	return 0;
}

/* 主菜单行内下拉（UI 预览）：返回扫到的引导项标签列表，不触发启动。 */
int bm_sd_inline_labels(const char **labels, int max)
{
	int n = 0;
	int i;

	if (!labels || max < 3)
		return 0;
	labels[n++] = "Android（正常启动）";
	if (sd_prepare(1) == 0) {
		for (i = 0; i < sd_entry_count && n < max - 2; i++)
			labels[n++] = sd_entries[i].label;
	}
	labels[n++] = "浏览分区文件";
	labels[n++] = "关闭";
	return n;
}

/*
 * 自动启动「上次启动」：复用 sd_prepare() 的正常扫描结果。
 * 优先启动 lk_sd_last_write() 记录的条目；没有记录/记录失效时，
 * 回退到第一个扫描到的 SD/内部引导项。成功时不会返回；返回 0 表示
 * 没有可用项，调用方进 LK 菜单。
 */
int bm_sd_boot_last(void)
{
	char label[LK_SD_LABEL];
	int i;

	if (lk_board_index == 0) {
		bm_menu_gui_message(
			lk_t("自动启动", "Auto boot"),
			lk_t("未选择机型", "No model selected"),
			sd_fb_status(),
			lk_t("请先在主菜单「设定机型」里选择 Air Mini 或 Konkr。",
			     "Select Air Mini or Konkr in Model Settings first."),
			lk_t("A/B 返回", "A/B Back"));
		sd_wait_power();
		return 0;
	}

	if (sd_prepare(1) != 0) {
		dprintf(CRITICAL, "auto boot: sd_prepare failed\n");
		goto not_found;
	}

	if (lk_sd_last_read(label, sizeof(label)) != 0 || !label[0]) {
		dprintf(CRITICAL, "auto boot: no last label\n");
		goto not_found;
	}

	dprintf(CRITICAL, "auto boot: last label '%s'\n", label);
	for (i = 0; i < sd_entry_count; i++) {
		if (!strcmp(sd_entries[i].label, label)) {
			dprintf(CRITICAL, "auto boot: entry %d '%s'\n",
				i, sd_entries[i].label);
			sd_boot_quiet = 1;
			sd_boot(i);
			sd_boot_quiet = 0;
			return 0;
		}
	}
	dprintf(CRITICAL, "auto boot: last label not found\n");

not_found:
	sd_sd_power_off();
	bm_menu_gui_message(
		lk_t("自动启动", "Auto boot"),
		lk_t("没有找到可启动的引导项", "No bootable entry found"),
		sd_fb_status(),
		lk_t("请重新选择启动一遍。",
		     "Please select a boot entry again."),
		lk_t("A/B 返回", "A/B Back"));
	sd_wait_power();
	return 0;
}

#if ARMDECK_SD_DEBUG
static void sd_debug_page(void)
{
	char buf[320];
	unsigned char l3 = 0, v3 = 0, l5 = 0, v5 = 0;
	volatile unsigned int *msdc1 = (volatile unsigned int *)0x11240000;

	sd_pad_init ();		/* 先配 pad，再上电 */
	sd_sd_power ();
	mdelay(50);

	mt6360_ldo_read_interface(0x05, &l3, 0xff, 0);
	mt6360_ldo_read_interface(0x09, &v3, 0xff, 0);
	mt6360_ldo_read_interface(0x0b, &l5, 0xff, 0);
	mt6360_ldo_read_interface(0x0f, &v5, 0xff, 0);

	snprintf(buf, sizeof(buf),
		 "LDO3 en/vsel=%02x/%02x   LDO5 en/vsel=%02x/%02x\n"
		 "MSDC_PS=%08x  MSDC_CFG=%08x\n"
		 "SDC_CFG=%08x  PATCH_BIT=%08x\n"
		 "TOPCK 0x10000080=%08x\n"
		 "MODE16=%08x  MODE17=%08x\n"
		 "IES=%08x  SMT=%08x",
		 l3, v3, l5, v5,
		 msdc1[0x48/4], msdc1[0x00/4],
		 msdc1[0x30/4], msdc1[0xb0/4],
		 *(volatile unsigned int *)0x10000080,
		 MSDC_READ32(MSDC1_GPIO_MODE16), MSDC_READ32(MSDC1_GPIO_MODE17),
		 MSDC_READ32(MSDC1_GPIO_IES_ADDR), MSDC_READ32(MSDC1_GPIO_SMT_ADDR));

	bm_menu_gui_message("SD 调试", "寄存器快照（Konkr）", sd_fb_status(),
			    buf, "A/B 返回");
	sd_wait_power();
}
#endif


int bm_sd_loader(void)
{
#if ARMDECK_SD_DEBUG
	sd_debug_page();
	return 0;
#endif

	if (sd_prepare(0) != 0)
		return 0;


	{
		char path[128];

		for (;;) {
			int sel = sd_pick_entry();

			if (sel == -3) {
				sd_sd_power_off();
				return 1;	/* 让主菜单按正常启动继续 */
			}
			if (sel >= 0) {
				sd_boot(sel);
				break;
			}
			if (sel == -2) {
				if (sd_browse_esp(path, sizeof(path))) {
					char dir[128];
					char *slash;
					const char *name;

					snprintf(dir, sizeof(dir), "%s", path);
					slash = strrchr(dir, '/');
					if (slash)
						*slash = '\0';
					slash = strrchr(path, '/');
					name = slash ? slash + 1 : path;
					sd_boot_file(path, name, dir);
					break;
				}
				/* 浏览取消 / 退出浏览：回到启动选项，不直接回主菜单 */
				continue;
			}
			break;		/* -1：返回主菜单 */
		}
	}
	sd_sd_power_off();
	return 0;
}
