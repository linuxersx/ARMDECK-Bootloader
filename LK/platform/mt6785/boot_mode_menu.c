/*This file implements MTK boot mode.*/

#include <sys/types.h>
#include <debug.h>
#include <err.h>
#include <reg.h>
#include <video.h>
#include <platform/mt_typedefs.h>
#include <platform/boot_mode.h>
#include <platform/mt_reg_base.h>
#include <platform/mtk_key.h>
#include <platform/mt_gpio.h>
#include <platform/mt_gpt.h>
#include <platform/mt_pmic.h>
#include <target/cust_key.h>
#include <platform/mtk_wdt.h>
#include <msdc.h>
#include <armdeck_menu_port.h>
#include <lk_board.h>
#include <lk_uninstall.h>
#include <lk_bootlog.h>
#include <vboot_state.h>
#include <log_store_lk.h>
#include <platform/sec_export.h>
#include <platform/verified_boot.h>
#include <string.h>
#ifndef ARMDECK_VERSION
#define ARMDECK_VERSION "unknown"
#endif
extern const char *mt_disp_get_lcm_id(void);
extern const char *get_suffix(void);
extern int set_active_slot(const char *suffix);
extern void get_AB_OTA_param(void);
extern const char *primary_display_get_lcm_name(void);
extern int mt_disp_get_lk_rotation(void);
extern UINT32 DISP_GetScreenWidth(void);
extern UINT32 DISP_GetScreenHeight(void);
extern unsigned int g_lk_panel_id;
extern char *cmdline_get(void);
extern void mt_boot_fastboot_start_early(void);
extern int fastboot_usb_online(void);
extern  int unshield_recovery_detection(void);
extern BOOL recovery_check_command_trigger(void);
extern void boot_mode_menu_select();
extern void mtk_wdt_disable(void);
#define MODULE_NAME "[BOOT_MENU]"
extern bool boot_ftrace;
bool g_boot_menu = false;
bool g_boot_menu_shown = false;

/* 图形菜单接管屏幕时置 1：fastboot 的进度/消息改走这些全局量（见 dl_commands.c） */
int g_ui_owns_screen;
volatile unsigned int g_ui_usb_tick;
volatile int g_ui_usb_pct = -1;
char g_ui_usb_msg[96];

/* 进菜单时把 fastboot gadget 拉起来（旧图形版的行为）：菜单在屏幕上时也能刷机。 */
static bool g_fb_early_started;
static int g_fb_seen_online;
static struct lk_settings bm_cfg;

static const char *bm_fb_status(void)
{
	return fastboot_usb_online() ? "USB FASTBOOT 已连接"
				     : "USB FASTBOOT 等待连线";
}

/*
 * Menu layout:
 *   0 = Recovery   1 = Fastboot   2 = Normal   3 = Normal +ftrace   4 = kmemleak on   5 = Power Off
 *
 * Controls (AYANEO Pocket Air Mini):
 *   VOLUME_UP   -> move the cursor up   (wraps)
 *   VOLUME_DOWN -> move the cursor down (wraps)
 *   POWER       -> confirm / boot the selected entry
 *
 * This device's keypad DT (dtbo fragment@45) has no "mediatek,kpd-hw-recovery-key"
 * and "mediatek,kpd-hw-factory-key = 0", so the MT65XX_MENU_SELECT_KEY /
 * MT65XX_MENU_OK_KEY aliases both collapse to the same raw key (the volume-down
 * matrix line). So instead of relying on those aliases we scan the keypad matrix
 * directly and match the two volume keys by their raw index. The raw index of the
 * pressed key is also shown on screen (see "Key=N") to make retuning easy.
 */
#define BM_KEY_VOLUP_IDX    17  /* raw key index seen for VOLUME_UP   (=0x11, kpd-hw-rstkey) */
#define BM_KEY_VOLDOWN_IDX  0   /* raw key index seen for VOLUME_DOWN (prev. version value) */
#define BM_KEY_SCAN_MAX     72  /* KPD_NUM_KEYS */

/*
 * Konkr Pocket Advance：没有音量键，菜单用 gpio-keys：
 *   方向键上  GPIO 0x59 (89)
 *   方向键下  GPIO 0x4f (79)
 *   A 键      GPIO 0x52 (82)   ← 确认
 * 低电平有效。Air Mini 仍用原有的音量键（键盘矩阵 raw 17/0）。
 */
#define BM_GPIO_UP      89
#define BM_GPIO_DOWN    79
#define BM_GPIO_A       82
#define BM_GPIO_B       83	/* Air Mini 上 A/B 物理键相反，确认键用 83 */
/* Konkr 的 MODE/AYA/R2，可作为进入菜单的备用键 */
#define BM_GPIO_MODE    58	/* key_lc，Air Mini 上是 BTN_MODE */
#define BM_GPIO_AYA     87	/* KEY_AYA，Konkr 上是 BTN_MODE */
#define BM_GPIO_R2      93

static int bm_gpio_keys_inited;
static int bm_is_konkr;

static void bm_gpio_keys_init(void)
{
	static const int pins[] = { BM_GPIO_UP, BM_GPIO_DOWN, BM_GPIO_A, BM_GPIO_B,
				    BM_GPIO_MODE, BM_GPIO_AYA, BM_GPIO_R2 };
	unsigned int i;

	if (bm_gpio_keys_inited)
		return;

	for (i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
		mt_set_gpio_mode(pins[i], GPIO_MODE_00);
		mt_set_gpio_dir(pins[i], GPIO_DIR_IN);
		mt_set_gpio_pull_enable(pins[i], GPIO_PULL_ENABLE);
		mt_set_gpio_pull_select(pins[i], GPIO_PULL_UP);
	}
	bm_gpio_keys_inited = 1;
}

static int bm_gpio_pressed(int pin)
{
	return mt_get_gpio_in(pin) == 0;	/* 低电平有效 */
}

static int bm_up_pressed(void)
{
	return bm_gpio_pressed(BM_GPIO_UP);
}

static int bm_down_pressed(void)
{
	return bm_gpio_pressed(BM_GPIO_DOWN);
}

/* A 键确认；电源键也保留（Air Mini 原来用电源键确认） */
static int bm_confirm_pressed(int pin)
{
	return bm_gpio_pressed(pin) || mtk_detect_key(MTK_PMIC_PWR_KEY);
}

/*
 * Konkr 没有音量键：开机 5 秒窗口内用 PMIC home（raw 17）或
 * MODE/AYA GPIO 进入 LK 菜单。Air Mini 返回 0，不改变原逻辑。
 * 放在 .text（非 .text.boot），避免菜单/入口改动推动启动代码地址。
 */
int bm_kpa_menu_wanted(void)
{
	int konkr = (mt_disp_get_lcm_id() &&
		     strstr(mt_disp_get_lcm_id(), "st7123p")) ||
		    lk_board_index == 2;

	if (!konkr)
		return 0;
	if (mtk_detect_key(17))
		return 1;
	bm_gpio_keys_init();
	return bm_gpio_pressed(BM_GPIO_MODE) ||
	       bm_gpio_pressed(BM_GPIO_AYA);
}

/*
 * Konkr 的 R2 等价于 Air Mini 的“音量上”：开机按住时按设置里的
 * hold_vol 启动 Android / Recovery，不进菜单；菜单内不参与操作。
 */
int bm_kpa_volup_pressed(void)
{
	int konkr = (mt_disp_get_lcm_id() &&
		     strstr(mt_disp_get_lcm_id(), "st7123p")) ||
		    lk_board_index == 2;

	if (!konkr)
		return 0;
	bm_gpio_keys_init();
	return bm_gpio_pressed(BM_GPIO_R2);
}

#if !defined(USER_LOAD) || defined(MTK_BUILD_ROOT) || defined(MTK_BUILD_ENHANCE_MENU)
#define BM_HAS_EXTRA_ITEMS 1
#else
#define BM_HAS_EXTRA_ITEMS 0
#endif

#define BM_MENU_SLOTS 11

/*
 * AYANEO: menu contents copied from the graphical build (labels + detail text).
 * The key handling below and every action are unchanged; entries whose feature
 * has not been ported yet stay visible but are not selectable.
 */
struct bm_menu_item {
	const char *label;
	const char *title;
	const char *body;
	unsigned int color;
	int enabled;
};

static const char *const bm_auto_names[3] = {
	"Android", "LK菜单", "上次启动"
};

static const struct bm_menu_item bm_menu_table[BM_MENU_SLOTS] = {
	[0] = { "启动系统", "启动 Android 系统",
		"按默认流程启动 boot_a / boot_b 里的原厂 Android 镜像。",
		0xFF4ADE80u, 1 },
	[1] = { "切换语言 (Language)", "切换菜单语言",
		"在中文和 English 之间切换。",
		0xFF9E98D4u, 1 },
	[2] = { "自动启动", "无按键启动行为",
		"Android 直接进系统；LK菜单 停在启动菜单；"
		"上次启动 启动上次选择的引导项。\n"
		"在此按 A 切换。",
		0xFF5FD3F3u, 1 },
	[3] = { "启动选项", "从 TF 卡 / 内部分区选择系统启动",
		"扫描 TF 卡和内部 eMMC 的 FAT 分区：根目录或任意子目录里只要有 "
		"Image.gz / Image / vmlinuz / initramfs.gz / initrd.gz / dtbs.img"
		"（或旧的 board.dtb），就是一个引导项；根目录的 KERNEL / boot.img"
		" 也能直接启动。\n"
		"另外可以进「浏览分区文件」手动选空分区里的 boot.img。\n"
		"目录里放 title.txt 可自定义显示名；改内核只动卡上的文件。",
		0xFF4ADE80u, 1 },
	[4] = { "设定机型", "选择这台机器的机型",
		"选中的机型写入 misc 分区（倒数第 2 个 4 KB 块，最后一块留给启动 guard）。\n"
		"换机型（刷了别的机器的固件）时重新选一次。",
		0xFF5FD3F3u, 1 },
	[5] = { "系统信息", "设备与启动状态",
		"查看机型、内存、存储、序列号、启动原因、当前槽位和 USB 状态。",
		0xFF9E98D4u, 1 },
	[6] = { "设置", "LK 启动设置",
		"调试日志、长按音量加、切换启动槽位、清除 misc。",
		0xFF9E98D4u, 1 },
	[7] = { "卸载内部储存 Linux", "删除内部 Linux 分区",
		"只列出 userdata 之后的关键分区；* 分区会被删除，userdata 扩展。\n"
		"保留 flashinfo/sgpt；执行时写主/备 GPT。",
		0xFFFF6B6Bu, 1 },
	[8] = { "Recovery 模式", "Android Recovery",
		"从 recovery 分区启动恢复镜像。",
		0xFFFFD166u, 1 },
	[9] = { "重启", "重启设备",
		"重新启动设备。",
		0xFFEFEDFFu, 1 },
	[10] = { "关机", "关机",
		"关闭设备。",
		0xFFEFEDFFu, 1 },
};

static int bm_menu_visible(int i)
{
	return (i >= 0) && (i < BM_MENU_SLOTS);
}

static int bm_menu_enabled(int i)
{
	return bm_menu_visible(i) && bm_menu_table[i].enabled;
}

static int bm_menu_step(int sel, int dir)
{
	int n = sel;
	int guard = 0;

	do {
		n = (n + dir + BM_MENU_SLOTS) % BM_MENU_SLOTS;
		if (++guard > BM_MENU_SLOTS)
			return sel;
	} while (!bm_menu_enabled(n));

	return n;
}

/* ---- 设备信息卡 --------------------------------------------------------- */

#define BM_INFO_ROWS 6

static const char *bm_info_label[BM_INFO_ROWS];
static char bm_info_value[BM_INFO_ROWS][48];
static const char *bm_info_value_ptr[BM_INFO_ROWS];

static void bm_info_build(void)
{
	extern u32 memory_size(void);
	u32 ram = memory_size();
	int i;

	bm_info_label[0] = "机型";
	snprintf(bm_info_value[0], sizeof(bm_info_value[0]), "%s",
		 lk_board_name[0] ? lk_board_name : "未设定");

	bm_info_label[1] = "处理器";
	snprintf(bm_info_value[1], sizeof(bm_info_value[1]), "%s", "MT6785");

	bm_info_label[2] = "内存";
	snprintf(bm_info_value[2], sizeof(bm_info_value[2]), "%u.%u GB",
		 (unsigned)(ram >> 30),
		 (unsigned)(((ram >> 28) & 3) * 25 / 10));

	bm_info_label[3] = "内置储存";
	{
		extern struct mmc_card *mmc_get_card(int id);
		struct mmc_card *emmc = mmc_get_card(0);

		if (emmc && emmc->blklen && emmc->nblks) {
			u64 bytes = (u64)emmc->blklen * emmc->nblks;

			if (bytes >= ((u64)1 << 30))
				snprintf(bm_info_value[3],
					 sizeof(bm_info_value[3]), "%u GB",
					 (unsigned)(bytes >> 30));
			else
				snprintf(bm_info_value[3],
					 sizeof(bm_info_value[3]), "%u MB",
					 (unsigned)(bytes >> 20));
		} else {
			snprintf(bm_info_value[3],
				 sizeof(bm_info_value[3]), "-");
		}
	}

	bm_info_label[4] = "SD 卡";
	{
		extern int bm_sd_probed, bm_sd_present;
		extern u64 bm_sd_bytes;

		if (!lk_board()->sd_init)
			snprintf(bm_info_value[4], sizeof(bm_info_value[4]),
				 "%s", "未配置");
		else if (!bm_sd_probed)
			snprintf(bm_info_value[4], sizeof(bm_info_value[4]),
				 "%s", "检测中…");
		else if (bm_sd_present)
			snprintf(bm_info_value[4], sizeof(bm_info_value[4]),
				 "%u GB", (unsigned)(bm_sd_bytes >> 30));
		else
			snprintf(bm_info_value[4], sizeof(bm_info_value[4]),
				 "%s", "未插入");
	}

	bm_info_label[5] = "LK 构建";
	snprintf(bm_info_value[5], sizeof(bm_info_value[5]),
		 "v%s %s %s", ARMDECK_VERSION, __DATE__, __TIME__);

	for (i = 0; i < BM_INFO_ROWS; i++)
		bm_info_value_ptr[i] = bm_info_value[i];
}

/*
 * Drawing only. The table above, key handling and every action stay here;
 * armdeck_gui.c paints these labels through the shared menu core.
 */
static const char *bm_boot_preview_label;

const char *bm_boot_preview_label_get(void)
{
	return bm_boot_preview_label ? bm_boot_preview_label : bm_sd_selected_label();
}

static void bm_menu_draw(int sel)
{
	const char *labels[BM_MENU_SLOTS];
	const char *titles[BM_MENU_SLOTS];
	const char *bodies[BM_MENU_SLOTS];
	unsigned char enabled[BM_MENU_SLOTS];
	uint32_t colors[BM_MENU_SLOTS];
	int i;

	for (i = 0; i < BM_MENU_SLOTS; i++) {
		labels[i] = bm_menu_table[i].label;
		titles[i] = bm_menu_table[i].title;
		bodies[i] = bm_menu_table[i].body;
		enabled[i] = (unsigned char)bm_menu_table[i].enabled;
		colors[i] = bm_menu_table[i].color;
	}

	{
		extern const char *bm_boot_preview_label_get(void);
		const char *values[BM_MENU_SLOTS] = { 0 };

		/* 主菜单右侧值：自动启动 + 启动选项当前选择（UI 预览值优先） */
		values[2] = bm_auto_names[bm_cfg.auto_boot];
		values[3] = bm_boot_preview_label_get();

		bm_menu_gui_draw("ARMDECK引导菜单(LK)",
				 "作者: QQ: 大古队员   AKA: linuxersx   AKA: B站丿书香丿",
				 bm_fb_status(),
				 "方向键/音量键 移动    A 确认    B 返回",
				 "本LK仅免费使用，如您花钱购买请找他麻烦",
				 sel, labels, titles, bodies, values, enabled, colors,
				 bm_info_label, bm_info_value_ptr,
				 BM_INFO_ROWS, BM_MENU_SLOTS);
	}
}

/* Scan the keypad matrix and return the first pressed raw key index, or -1. */
static int bm_scan_key(void)
{
	int i;

	for (i = 0; i < BM_KEY_SCAN_MAX; i++) {
		if (mtk_detect_key((unsigned short)i))
			return i;
	}
	return -1;
}

/*
 * 设定机型：一列机型名 + “跳过”，A/B（或电源）确认。
 * 返回选中的机型下标；-1 = 本次不保存。
 */
static const char *bm_model_desc(int i)
{
	if (i < 0 || i >= LK_BOARD_COUNT)
		return "不写入记录，下次进入菜单时会再次询问。";
	if (i == 0)
		return "通用配置：不使用任何板级寄存器，SD / BROM 等机型相关功能关闭。";
	if (i == 1)
		return "AYANEO Pocket Air Mini：SD 上电与寄存器访问按这台机器配置；"
		       "dtbs.img 里用 apamini。";
	return "Konkr Pocket Advance：SD 上电与寄存器访问按这台机器配置；"
	       "dtbs.img 里用 kpa。";
}

/* 从 LK cmdline 里取 key=value 的 value（key 带等号）。 */
static void bm_cmdline_value(const char *key, char *out, size_t n)
{
	const char *p = cmdline_get();
	size_t kl = strlen(key);

	if (!out || n == 0)
		return;
	out[0] = '\0';
	while (p && *p) {
		while (*p == ' ')
			p++;
		if (!strncmp(p, key, kl)) {
			const char *v = p + kl;
			size_t i = 0;

			while (*v && *v != ' ' && i + 1 < n)
				out[i++] = *v++;
			out[i] = '\0';
			return;
		}
		p = strchr(p, ' ');
		if (p)
			p++;
	}
}

/* 校验启动状态 → 文本（对应 ABL 的 Verified boot 行）。 */
static const char *bm_boot_state_name(void)
{
	switch (g_boot_state) {
	case BOOT_STATE_GREEN:
		return "GREEN (已通过)";
	case BOOT_STATE_YELLOW:
		return "YELLOW (自定义密钥)";
	case BOOT_STATE_ORANGE:
		return "ORANGE (已解锁)";
	case BOOT_STATE_RED:
		return "RED (校验失败)";
	default:
		return "未知";
	}
}

/* 取 LK 日志的最后一行；没有日志时返回空串。 */
static void bm_last_log_line(char *out, int n)
{
	u32 base, start, total, end;
	const char *p, *q, *e;
	int len, i, j = 0;

	if (!out || n <= 0)
		return;
	out[0] = '\0';

	base = current_buf_addr_get();
	start = current_lk_buf_addr_get();
	total = current_buf_pl_lk_log_size_get();
	if (!base || !start || !total || total > LOG_STORE_SIZE)
		return;
	if (start < base || (start - base) >= total)
		return;

	end = base + total;
	p = (const char *)end;
	q = (const char *)start;
	while (p > q && (p[-1] == '\0' || p[-1] == '\n' || p[-1] == '\r'))
		p--;
	if (p <= q)
		return;

	e = p;
	while (p > q && p[-1] != '\n' && p[-1] != '\r')
		p--;
	len = (int)(e - p);
	if (len > n - 1) {
		p += len - (n - 1);
		len = n - 1;
	}
	for (i = 0; i < len; i++) {
		unsigned char c = (unsigned char)p[i];

		out[j++] = (c >= 0x20 && c < 0x7f) ? (char)c : ' ';
	}
	while (j > 0 && out[j - 1] == ' ')
		j--;
	out[j] = '\0';
}

/* 系统信息页：连续滚动，右侧滚动条，A/B 返回。 */
static void bm_system_info_show(void)
{
#define BM_INFO_MAX_LINES 24
	char lines[BM_INFO_MAX_LINES][96];
	char body[3072];
	char serial[64], reason[64], slot[32];
	char log[96];
	const char *lcm_name;
	unsigned int rot, w, h, panel_id;
	int lock_state = -1;
	int lock_known;
	int is_konkr = (mt_disp_get_lcm_id() &&
			strstr(mt_disp_get_lcm_id(), "st7123p")) ? 1 : 0;
	int confirm_pin = is_konkr ? BM_GPIO_A : BM_GPIO_B;
	int back_pin = is_konkr ? BM_GPIO_B : BM_GPIO_A;
	int cnt = 0, i, n;
	int first = 0, total = 0, visible = 0, max_first = 0;
	int full_redraw = 1;

#define BM_LINE(...) do { \
		if (cnt < BM_INFO_MAX_LINES) \
			snprintf(lines[cnt], sizeof(lines[cnt]), __VA_ARGS__); \
		cnt++; \
	} while (0)

	bm_info_build();
	bm_cmdline_value("androidboot.serialno=", serial, sizeof(serial));
	bm_cmdline_value("androidboot.bootreason=", reason, sizeof(reason));
	bm_cmdline_value("androidboot.slot_suffix=", slot, sizeof(slot));

	lock_known = (sec_query_device_lock(&lock_state) == 0);
	lcm_name = primary_display_get_lcm_name();
	rot = (unsigned int)mt_disp_get_lk_rotation();
	w = (unsigned int)DISP_GetScreenWidth();
	h = (unsigned int)DISP_GetScreenHeight();
	if (rot == 90 || rot == 270) {
		unsigned int t = w;

		w = h;
		h = t;
	}
	panel_id = g_lk_panel_id;
	bm_last_log_line(log, sizeof(log));

	BM_LINE("机型: %s", bm_info_value[0]);
	BM_LINE("处理器: MT6785");
	BM_LINE("序列号: %s", serial[0] ? serial : "未知");
	BM_LINE("平台: %s", PLATFORM);
	BM_LINE("设备状态: %s",
		lock_known ? (lock_state == DEVICE_STATE_LOCKED ?
			      "已锁定" : "已解锁") : "未知");
	BM_LINE("安全启动: %s",
		seclib_sec_boot_enabled(1) ? "已启用" : "已禁用");
	BM_LINE("校验启动: %s", bm_boot_state_name());
	BM_LINE("启动方式: LK → Linux");
	BM_LINE("内存: %s", bm_info_value[2]);
	BM_LINE("显示: %u x %u", w, h);
	BM_LINE("LK 构建: %s", bm_info_value[5]);
	BM_LINE("内部存储: %s", bm_info_value[3]);
	BM_LINE("SD 卡: %s", bm_info_value[4]);
	BM_LINE("上一步日志: %s", log[0] ? log : "-");
	BM_LINE("面板: %s", lcm_name ? lcm_name : "未知");
	BM_LINE("面板旋转: %u°", rot);
	BM_LINE("面板 ID: 0x%08x", panel_id);
	BM_LINE("启动原因: %s", reason[0] ? reason : "未知");
	BM_LINE("当前槽位: %s", slot[0] ? slot : "未知");
	BM_LINE("USB Fastboot: %s",
		fastboot_usb_online() ? "已连接" : "等待连线");
	BM_LINE("SD 上次选择: %s", bm_sd_selected_label());
#undef BM_LINE

	/* 全部字段拼成一份正文，滚动由消息页负责。 */
	n = 0;
	for (i = 0; i < cnt; i++) {
		if (n < (int)sizeof(body))
			n += snprintf(body + n, sizeof(body) - n, "%s%s",
				      i ? "\n" : "", lines[i]);
		if (n > (int)sizeof(body))
			n = sizeof(body);
	}
	body[(n < (int)sizeof(body)) ? n : (int)sizeof(body) - 1] = '\0';

	for (;;) {
		bm_menu_gui_message_scroll("系统信息", "设备与启动状态",
					   bm_fb_status(), body, first,
					   full_redraw, "上下滚动  A/B 返回",
					   &total, &visible);
		full_redraw = 0;

		max_first = (total > visible) ? (total - visible) : 0;
		if (first > max_first)
			first = max_first;
		if (first < 0)
			first = 0;

		/* 等进入页面的按键松开 */
		while (bm_confirm_pressed(confirm_pin) ||
		       bm_gpio_pressed(back_pin) ||
		       bm_up_pressed() || bm_down_pressed())
			mdelay(20);

		for (;;) {
			int k = bm_scan_key();
			int up = bm_up_pressed() ||
				 (!is_konkr && (k == BM_KEY_VOLUP_IDX));
			int down = bm_down_pressed() ||
				   (!is_konkr && (k == BM_KEY_VOLDOWN_IDX));

			if (bm_confirm_pressed(confirm_pin) ||
			    bm_gpio_pressed(back_pin)) {
				while (bm_confirm_pressed(confirm_pin) ||
				       bm_gpio_pressed(back_pin))
					mdelay(20);
				return;
			}
			if (up && !down) {
				if (first > 0)
					first--;
				while (bm_scan_key() >= 0 || bm_up_pressed())
					mdelay(20);
				break;
			}
			if (down && !up) {
				if (first < max_first)
					first++;
				while (bm_scan_key() >= 0 || bm_down_pressed())
					mdelay(20);
				break;
			}
			if (k >= 0) {
				while (bm_scan_key() >= 0)
					mdelay(20);
			}
			mdelay(20);
		}
	}
#undef BM_INFO_MAX_LINES
}

/* ---------------- 设置页 ---------------- */

static void bm_settings_apply(const struct lk_settings *s)
{
	log_store_enable = s->debug_log ? 1 : 0;
	lk_bootlog_set_enabled(s->debug_log);
}

static int bm_settings_confirm_reset(void)
{
	int is_konkr = (mt_disp_get_lcm_id() &&
			strstr(mt_disp_get_lcm_id(), "st7123p")) ? 1 : 0;
	int confirm_pin = is_konkr ? BM_GPIO_A : BM_GPIO_B;
	int back_pin = is_konkr ? BM_GPIO_B : BM_GPIO_A;

	bm_menu_gui_message(
		lk_t("还原默认设置", "Reset settings"),
		lk_t("确认操作", "Confirm"),
		bm_fb_status(),
		lk_t("清除 LK 在 misc 中的全部数据：\n"
		     "机型、面板锁定、上次启动项、语言、调试日志、自动启动、长按音量加。\n\n"
		     "不会清除 Android 的 bootloader_control 活动槽位。\n"
		     "清除后下次开机会重新询问机型。\n\n"
		     "A 确认清除    B 取消",
		     "Clear all LK data in misc:\n"
		     "model, panel lock, last boot entry, language, debug log, auto boot, hold-vol-up.\n\n"
		     "Android bootloader_control (active slot) is kept.\n"
		     "The model prompt will appear on next boot.\n\n"
		     "A confirm    B cancel"),
		lk_t("A 确认   B 取消", "A confirm   B cancel"));

	while (bm_confirm_pressed(confirm_pin) || bm_gpio_pressed(back_pin))
		mdelay(20);
	for (;;) {
		if (bm_confirm_pressed(confirm_pin)) {
			while (bm_confirm_pressed(confirm_pin))
				mdelay(20);
			return 1;
		}
		if (bm_gpio_pressed(back_pin)) {
			while (bm_gpio_pressed(back_pin))
				mdelay(20);
			return 0;
		}
		mdelay(20);
	}
}

static void bm_settings_menu(void)
{
	struct lk_settings s;
	char slot_l[64], dbg_l[64], hold_l[64];
	char note[96] = "设置保存在 misc";
	const char *labels[5];
	const char *bodies[5];
	static const char *const hold_names[2] = {
		"Android", "Recovery"
	};
	static const int hold_vals[2] = {
		LK_HOLD_ANDROID, LK_HOLD_RECOVERY
	};
	int sel = 0;
	const int n = 5;
	int is_konkr = (mt_disp_get_lcm_id() &&
			strstr(mt_disp_get_lcm_id(), "st7123p")) ? 1 : 0;
	int confirm_pin = is_konkr ? BM_GPIO_A : BM_GPIO_B;
	int back_pin = is_konkr ? BM_GPIO_B : BM_GPIO_A;

	lk_settings_read(&s);

	labels[0] = slot_l;
	labels[1] = dbg_l;
	labels[2] = hold_l;
	labels[3] = "清除 LK 的 misc 数据";
	labels[4] = "返回";

	bodies[0] = "切换 boot_a / boot_b 的当前活动槽。切换后本次启动即生效。";
	bodies[1] = "控制 LK 的 RAM 日志；关闭后「上一步日志」不再更新。";
	bodies[2] = "开机按住音量加时执行的动作：Android / Recovery。";
	bodies[3] = "清除机型、面板锁定、上次启动项、语言、调试日志、"
		    "自动启动、长按音量加；不改 Android 的活动槽位。";
	bodies[4] = "返回主菜单。";

	bm_menu_gui_pick_invalidate();
	for (;;) {
		const char *suffix = get_suffix();
		int cur_a = suffix &&
			((suffix[0] == 'a') ||
			 (suffix[0] == '_' && suffix[1] == 'a'));
		const char *slot = suffix ?
			(suffix[0] == '_' ? suffix + 1 : suffix) : "?";
		int k, up, down;
		int hold_sel = (s.hold_vol == LK_HOLD_RECOVERY) ? 1 : 0;

		snprintf(slot_l, sizeof(slot_l), "切换启动槽位：%s", slot);
		snprintf(dbg_l, sizeof(dbg_l), "调试日志：%s",
			 s.debug_log ? "开" : "关");
		snprintf(hold_l, sizeof(hold_l), "长按音量加：%s",
			 hold_names[hold_sel]);

		bm_menu_gui_pick2("设置", "LK 启动设置", bm_fb_status(),
				  "方向键/音量键 移动   A 修改   B 返回",
				  note, labels, bodies, n, sel);

		if (bm_confirm_pressed(confirm_pin)) {
			int save = 1;

			while (bm_confirm_pressed(confirm_pin))
				mdelay(20);

			if (sel == 0) {
				const char *next = cur_a ? "_b" : "_a";

				if (set_active_slot(next) == 0) {
					get_AB_OTA_param();
					snprintf(note, sizeof(note),
						 lk_t("已切换到 %s，下次启动生效",
						      "Switched to %s (next boot)"),
						 next);
				} else {
					snprintf(note, sizeof(note),
						 "切换启动槽位失败");
				}
				save = 0;
			} else if (sel == 1) {
				s.debug_log = !s.debug_log;
				bm_settings_apply(&s);
				snprintf(note, sizeof(note), "调试日志已%s",
					 s.debug_log ? "打开" : "关闭");
			} else if (sel == 2) {
				hold_sel = (hold_sel + 1) % 2;
				s.hold_vol = hold_vals[hold_sel];
				snprintf(note, sizeof(note), "长按音量加：%s",
					 hold_names[hold_sel]);
			} else if (sel == 3) {
				if (bm_settings_confirm_reset()) {
					extern void bm_sd_forget(void);

					save = 0;
					if (lk_misc_clear_all() != 0) {
						snprintf(note, sizeof(note),
							 "清除 misc 失败");
					} else {
						/* 内存态回到默认；不把默认值写回 misc，
						 * 让下次启动按“无记录”重新询问机型。 */
						lk_settings_defaults(&s);
						bm_cfg = s;
						bm_settings_apply(&s);
						lk_lang_en = 0;
						bm_sd_forget();
						bm_info_build();
						snprintf(note, sizeof(note),
							 "已清除 LK 的 misc 数据，重启后重新选择机型");
					}
				} else {
					save = 0;
				}
				/* 确认页覆盖过选择页，强制整页重绘 */
				bm_menu_gui_pick_invalidate();
			} else {
				return;	/* 返回 */
			}

			if (save && lk_settings_write(&s) != 0)
				snprintf(note, sizeof(note), "保存失败（misc 写入错误）");
			continue;
		}
		if (bm_gpio_pressed(back_pin)) {
			while (bm_gpio_pressed(back_pin))
				mdelay(20);
			return;
		}

		k = bm_scan_key();
		up = bm_up_pressed() || (!is_konkr && (k == BM_KEY_VOLUP_IDX));
		down = bm_down_pressed() || (!is_konkr && (k == BM_KEY_VOLDOWN_IDX));
		if (up && !down) {
			sel = (sel + n - 1) % n;
			while (bm_scan_key() >= 0 || bm_up_pressed())
				mdelay(20);
		} else if (down && !up) {
			sel = (sel + 1) % n;
			while (bm_scan_key() >= 0 || bm_down_pressed())
				mdelay(20);
		} else if (k >= 0) {
			while (bm_scan_key() >= 0)
				mdelay(20);
		}
		mdelay(20);
	}
}

/* 卸载内部储存 Linux：只列关键分区，确认后写主/备 GPT。 */
static void bm_uninstall_menu(void)
	__attribute__((section(".uninstall_text"), noinline, used));
static void bm_uninstall_menu(void)
{

#define BM_UNINSTALL_MAX LK_UNINSTALL_MAX_PARTS
	static struct lk_gpt_part parts[BM_UNINSTALL_MAX];
	static char labels[BM_UNINSTALL_MAX + 2][LK_UNINSTALL_NAME_LEN + 4];
	static char bodies[BM_UNINSTALL_MAX + 2][96];
	const char *labelp[BM_UNINSTALL_MAX + 2];
	const char *bodyp[BM_UNINSTALL_MAX + 2];
	char size[32];
	int n, installed = 0, cnt = 0, sel = 0, i, action = -1;
	int saw_userdata = 0;
	int is_konkr = (mt_disp_get_lcm_id() &&
			strstr(mt_disp_get_lcm_id(), "st7123p")) ? 1 : 0;
	int confirm_pin = is_konkr ? BM_GPIO_A : BM_GPIO_B;
	int back_pin = is_konkr ? BM_GPIO_B : BM_GPIO_A;

	n = lk_uninstall_scan(parts, BM_UNINSTALL_MAX, &installed);
	if (n < 0) {
		bm_menu_gui_message(lk_t("卸载内部储存 Linux",
					 "Uninstall internal Linux"),
				    lk_t("读取失败", "Read failed"),
				    bm_fb_status(),
				    lk_t("无法读取或校验内部存储 GPT（pgpt）。",
					 "Cannot read or verify the internal storage GPT (pgpt)."),
				    "A/B 返回");
		while (bm_confirm_pressed(confirm_pin) ||
		       bm_gpio_pressed(back_pin))
			mdelay(20);
		for (;;) {
			if (bm_confirm_pressed(confirm_pin) ||
			    bm_gpio_pressed(back_pin))
				return;
			mdelay(20);
		}
	}
	if (n > BM_UNINSTALL_MAX)
		n = BM_UNINSTALL_MAX;

	/* 只列关键分区：userdata 以及它之后的 Linux/保留分区。
	 * userdata 之前的 Android 分区不显示，避免几十行滚动。 */
	for (i = 0; i < n; i++) {
		const char *status;
		unsigned long mb;

		if (!saw_userdata) {
			if (strcmp(parts[i].name, "userdata"))
				continue;
			saw_userdata = 1;
		}
		if (cnt >= BM_UNINSTALL_MAX)
			break;

		if (parts[i].reserved)
			status = lk_t("系统保留", "Reserved");
		else if (parts[i].will_delete)
			status = lk_t("将被删除", "Will delete");
		else if (!strcmp(parts[i].name, "userdata"))
			status = lk_t("保留并扩展到可用末尾",
				      "Keep and extend");
		else
			status = lk_t("保留", "Keep");

		if (parts[i].bytes >= ((u64)1 << 30)) {
			unsigned gb = (unsigned)(parts[i].bytes >> 30);
			unsigned frac = (unsigned)(((parts[i].bytes >> 20) % 1024)
						   * 10 / 1024);

			snprintf(size, sizeof(size), "%u.%u GB", gb, frac);
		} else {
			mb = (unsigned long)(parts[i].bytes >> 20);
			snprintf(size, sizeof(size), "%lu MB", mb);
		}

		snprintf(labels[cnt], sizeof(labels[cnt]), "%s%s",
			 parts[i].will_delete ? "* " : "", parts[i].name);
		snprintf(bodies[cnt], sizeof(bodies[cnt]),
			 lk_t("大小 %s / %s", "Size %s / %s"),
			 size, status);
		labelp[cnt] = labels[cnt];
		bodyp[cnt] = bodies[cnt];
		cnt++;
	}

	if (installed) {
		snprintf(labels[cnt], sizeof(labels[cnt]), "%s",
			 lk_t("执行卸载（删除 * 分区）", "Uninstall (delete *)"));
		labelp[cnt] = labels[cnt];
		bodyp[cnt] = lk_t("删除 * 标记的分区，把 userdata 扩展到可用末尾；"
				  "保留 flashinfo/sgpt。不可逆。",
				  "Delete * partitions, extend userdata. "
				  "flashinfo/sgpt kept. Irreversible.");
		action = cnt;
		cnt++;
	}

	snprintf(labels[cnt], sizeof(labels[cnt]), "%s",
		 lk_t("返回", "Back"));
	labelp[cnt] = labels[cnt];
	bodyp[cnt] = lk_t("返回主菜单。", "Back to main menu.");
	cnt++;

	bm_menu_gui_pick_invalidate();
	for (;;) {
		int k, up, down;

		bm_menu_gui_pick2(
			lk_t("卸载内部储存 Linux", "Uninstall internal Linux"),
			lk_t("内部存储 GPT 分区（仅关键分区）",
			     "Internal storage GPT (key partitions)"),
			bm_fb_status(),
			lk_t("方向键/音量键 移动   A 执行/返回   B 返回",
			     "Arrows/Vol: Move   A: Select   B: Back"),
			installed ?
				lk_t("已检测到内部 Linux：* 分区将被删除，执行卸载会写 GPT。",
				     "Internal Linux found: * partitions will be deleted; uninstall writes GPT.") :
				lk_t("未检测到内部 Linux：userdata 之后没有可删除分区。",
				     "No internal Linux found: no removable partitions after userdata."),
			labelp, bodyp, cnt, sel);

		if (bm_confirm_pressed(confirm_pin)) {
			int confirmed = 0;

			while (bm_confirm_pressed(confirm_pin))
				mdelay(20);

			if (sel != action)
				return;

			bm_menu_gui_message(
				lk_t("卸载内部储存 Linux", "Uninstall internal Linux"),
				lk_t("确认执行", "Confirm"),
				bm_fb_status(),
				lk_t("会删除 * 标记的分区，并把 userdata 扩展到可用末尾；\n"
				     "保留 flashinfo/sgpt。操作不可逆，完成后自动重启。\n\n"
				     "A 确认执行    B 取消",
				     "Delete * partitions and extend userdata;\n"
				     "flashinfo/sgpt are kept. Irreversible; reboots when done.\n\n"
				     "A confirm    B cancel"),
				lk_t("A 确认   B 取消", "A confirm   B cancel"));

			while (bm_confirm_pressed(confirm_pin) ||
			       bm_gpio_pressed(back_pin))
				mdelay(20);
			for (;;) {
				if (bm_confirm_pressed(confirm_pin)) {
					while (bm_confirm_pressed(confirm_pin))
						mdelay(20);
					confirmed = 1;
					break;
				}
				if (bm_gpio_pressed(back_pin)) {
					while (bm_gpio_pressed(back_pin))
						mdelay(20);
					break;
				}
				mdelay(20);
			}
			if (!confirmed) {
				bm_menu_gui_pick_invalidate();
				continue;
			}

			{
				int rc = lk_uninstall_apply();
				const char *why;

				if (rc == 0) {
					bm_menu_gui_message(
						lk_t("卸载内部储存 Linux", "Uninstall internal Linux"),
						lk_t("完成", "Done"),
						bm_fb_status(),
						lk_t("GPT 已更新，正在重启…",
						     "GPT updated; rebooting…"),
						NULL);
					mdelay(1500);
					mtk_arch_reset(1);
				}
				switch (rc) {
				case -2: why = lk_t("没有找到 userdata 分区",
						    "userdata partition not found"); break;
				case -3: why = lk_t("备份 GPT 不可用或空间不足",
						    "backup GPT unavailable"); break;
				case -4: why = lk_t("写入失败，尝试回滚 GPT",
						    "write failed; rollback attempted"); break;
				default: why = lk_t("GPT 读取/校验失败",
						    "GPT read/verify failed"); break;
				}
				bm_menu_gui_message(
					lk_t("卸载内部储存 Linux", "Uninstall internal Linux"),
					lk_t("失败", "Failed"),
					bm_fb_status(), why,
					lk_t("A/B 返回", "A/B Back"));
				while (!bm_confirm_pressed(confirm_pin) &&
				       !bm_gpio_pressed(back_pin))
					mdelay(20);
				while (bm_confirm_pressed(confirm_pin) ||
				       bm_gpio_pressed(back_pin))
					mdelay(20);
				return;
			}
		}

		if (bm_gpio_pressed(back_pin)) {
			while (bm_gpio_pressed(back_pin))
				mdelay(20);
			return;
		}

		k = bm_scan_key();
		up = bm_up_pressed() || (!is_konkr && (k == BM_KEY_VOLUP_IDX));
		down = bm_down_pressed() ||
		       (!is_konkr && (k == BM_KEY_VOLDOWN_IDX));
		if (up && !down) {
			sel = (sel + cnt - 1) % cnt;
			while (bm_scan_key() >= 0 || bm_up_pressed())
				mdelay(20);
		} else if (down && !up) {
			sel = (sel + 1) % cnt;
			while (bm_scan_key() >= 0 || bm_down_pressed())
				mdelay(20);
		} else if (k >= 0) {
			while (bm_scan_key() >= 0)
				mdelay(20);
		}
		mdelay(20);
	}
#undef BM_UNINSTALL_MAX
}

static int bm_model_select(int cur)
{
	int n = LK_BOARD_COUNT + 1;
	int sel = (cur >= 0 && cur < LK_BOARD_COUNT) ? cur : 0;
	const char *labels[LK_BOARD_COUNT + 1];
	const char *bodies[LK_BOARD_COUNT + 1];
	int is_konkr = (mt_disp_get_lcm_id() &&
			strstr(mt_disp_get_lcm_id(), "st7123p")) ? 1 : 0;
	/* A/B 在两台机器上是反的：确认键之外的另一个就是返回键 */
	int confirm_pin = is_konkr ? BM_GPIO_A : BM_GPIO_B;
	int back_pin = is_konkr ? BM_GPIO_B : BM_GPIO_A;
	int i;

	for (i = 0; i < LK_BOARD_COUNT; i++) {
		labels[i] = lk_boards[i].name;
		bodies[i] = bm_model_desc(i);
	}
	labels[LK_BOARD_COUNT] = "跳过（本次不保存）";
	bodies[LK_BOARD_COUNT] = bm_model_desc(-1);

	bm_menu_gui_pick_invalidate();
	for (;;) {
		int k;
		int up;
		int down;

		bm_menu_gui_pick2("设定机型", "选择这台机器的机型",
				  bm_fb_status(),
				  "方向键/音量键 移动   A 确认   B 返回",
				  "记录写入 misc 倒数第 2 个 4 KB 块",
				  labels, bodies, n, sel);

		if (bm_confirm_pressed(confirm_pin)) {
			while (bm_confirm_pressed(confirm_pin))
				mdelay(20);
			return (sel == n - 1) ? -1 : sel;
		}
		if (bm_gpio_pressed(back_pin)) {
			while (bm_gpio_pressed(back_pin))
				mdelay(20);
			return -1;	/* B：返回（不保存） */
		}

		k = bm_scan_key();
		up = bm_up_pressed() || (!is_konkr && (k == BM_KEY_VOLUP_IDX));
		down = bm_down_pressed() || (!is_konkr && (k == BM_KEY_VOLDOWN_IDX));

		if (up && !down) {
			sel = (sel + n - 1) % n;
			while (bm_scan_key() >= 0 || bm_up_pressed())
				mdelay(20);
		} else if (down && !up) {
			sel = (sel + 1) % n;
			while (bm_scan_key() >= 0 || bm_down_pressed())
				mdelay(20);
		} else if (k >= 0) {
			while (bm_scan_key() >= 0)
				mdelay(20);
		}
		mdelay(20);
	}
}

void boot_mode_menu_select()
{
	int select = 0;  /* 0 = 启动系统 */

	g_boot_menu_shown = true;
	lk_bootlog_disable();

#ifdef MACH_FPGA_NO_DISPLAY
	g_boot_mode = RECOVERY_BOOT;
	return ;
#else
	video_clean_screen();
	lk_settings_read(&bm_cfg);
	bm_settings_apply(&bm_cfg);
	lk_lang_en = bm_cfg.language != 0;
	bm_gpio_keys_init();
	if (lk_board_read() != 0) {
		/* 没有机型记录：第一次进菜单先问一次（跳过则下次再问） */
		int idx;

		bm_info_build();
		idx = bm_model_select(lk_board_index);
		if (idx >= 0)
			(void)lk_board_write(idx);
	}
	if (!g_fb_early_started) {
		g_fb_early_started = true;
		mt_boot_fastboot_start_early();
	}
	g_fb_seen_online = fastboot_usb_online();
	bm_info_build();
	bm_menu_gui_invalidate();
	bm_menu_draw(select);
	g_ui_owns_screen = 1;

	/*
	 * 机型已确定（上面可能刚让用户选过）→ 按该机型的 SD 配置做一次探测，
	 * 探测完只刷新信息卡。
	 */
	if (lk_board()->sd_init) {
		extern void bm_sd_probe(void);
		extern void bm_sd_power_off(void);

		bm_sd_probe();
		bm_sd_power_off();	/* 卡只在探测时上电，菜单里保持断电 */
		bm_info_build();
		bm_menu_gui_invalidate();
		bm_menu_draw(select);
	}
	{
		int is_konkr = (mt_disp_get_lcm_id() &&
				strstr(mt_disp_get_lcm_id(), "st7123p")) ||
			       lk_board_index == 2;
		/* Air Mini 的 A/B 是反的：确认键用 B(83)，Konkr 用 A(82) */
		int confirm_pin = is_konkr ? BM_GPIO_A : BM_GPIO_B;

		bm_is_konkr = is_konkr;

		int inline_open = 0;
		int inline_count = 0;
		int inline_sel = 0;
		const char *inline_labels[20];

		ulong scroll_t = get_timer(0);
		int ui_overlay = 0;
		unsigned int usb_seen = 0;

		while (1) {
			int k;

			/*
			 * USB / fastboot 传输中：输出走居中提示卡，不再回到文字菜单。
			 * 传输期间不处理菜单按键，避免提示卡被行重绘覆盖。
			 */
			{
				int show = g_ui_usb_tick &&
					   (get_timer(0) - g_ui_usb_tick) < 3000;

				if (show) {
					if (g_ui_usb_tick != usb_seen) {
						char body[96];

						usb_seen = g_ui_usb_tick;
						ui_overlay = 1;
						if (g_ui_usb_pct >= 0)
							snprintf(body, sizeof(body),
								 "USB 传输中…\n%d%%",
								 g_ui_usb_pct);
						else
							snprintf(body, sizeof(body), "%s",
								 g_ui_usb_msg[0] ?
								 g_ui_usb_msg :
								 "USB 传输中…");
						bm_menu_gui_overlay("USB / Fastboot",
								    body);
					}
					/* 传输中或 3 秒保持期内：不处理按键，窗口不关 */
					mdelay(20);
					continue;
				}
				if (ui_overlay) {
					ui_overlay = 0;
					bm_menu_gui_invalidate();
					bm_menu_draw(select);
				}
			}
			if (inline_open) {
				int ik = bm_scan_key();
				int iup = bm_up_pressed() ||
					  (!is_konkr && ik == BM_KEY_VOLUP_IDX);
				int idown = bm_down_pressed() ||
					    (!is_konkr && ik == BM_KEY_VOLDOWN_IDX);

				if (bm_confirm_pressed(confirm_pin)) {
					while (bm_confirm_pressed(confirm_pin))
						mdelay(20);
					if (inline_sel == inline_count - 1) {
						/* 返回主菜单：只关浮层 */
					} else {
						bm_boot_preview_label =
							inline_labels[inline_sel];
					}
					inline_open = 0;
					bm_menu_gui_invalidate();
					bm_menu_draw(select);
					continue;
				}
				if (bm_gpio_pressed(back_pin)) {
					while (bm_gpio_pressed(back_pin))
						mdelay(20);
					inline_open = 0;
					bm_menu_gui_invalidate();
					bm_menu_draw(select);
					continue;
				}
				if (iup && !idown) {
					inline_sel = (inline_sel + inline_count - 1) %
						     inline_count;
					bm_menu_gui_inline_popup(inline_labels,
								 inline_count,
								 inline_sel, 0);
					while (bm_scan_key() >= 0 || bm_up_pressed())
						mdelay(20);
				} else if (idown && !iup) {
					inline_sel = (inline_sel + 1) % inline_count;
					bm_menu_gui_inline_popup(inline_labels,
								 inline_count,
								 inline_sel, 0);
					while (bm_scan_key() >= 0 || bm_down_pressed())
						mdelay(20);
				} else if (ik >= 0) {
					while (bm_scan_key() >= 0)
						mdelay(20);
				}
				mdelay(20);
				continue;
			}

			int up;
			int down;

			/* 确认：A 键；电源键也保留 */
			if (bm_confirm_pressed(confirm_pin)) {
				while (bm_confirm_pressed(confirm_pin))
					mdelay(20);
				g_boot_menu = true;
				if (select == 1) {
					/* 切换语言：立即重绘菜单 */
					lk_lang_toggle();
					bm_menu_gui_invalidate();
					bm_menu_draw(select);
					continue;
				}
				if (select == 2) {
					/* 自动启动：主菜单直接循环 */
					struct lk_settings ncfg = bm_cfg;

					ncfg.auto_boot = (ncfg.auto_boot + 1) % 3;
					if (lk_settings_write(&ncfg) == 0)
						bm_cfg = ncfg;
					bm_menu_gui_invalidate();
					bm_menu_draw(select);
					continue;
				}
				if (select == 3) {
					/* 启动选项：先弹“扫描中…”浮层，再扫描条目（UI 预览，不接启动流程） */
					extern int bm_sd_inline_labels(const char **labels,
								       int max);
					static const char *scan_label[1] = {
						"扫描中..."
					};

					bm_menu_gui_inline_popup(scan_label, 1, 0, 1);
					inline_count = bm_sd_inline_labels(inline_labels,
									   20);
					if (inline_count > 0) {
						inline_sel = 0;
						inline_open = 1;
						bm_menu_gui_inline_popup(
							inline_labels, inline_count,
							inline_sel, 1);
					} else {
						bm_menu_gui_invalidate();
						bm_menu_draw(select);
					}
					continue;
				}
				if (select == 5) {
					/* 系统信息：显示后回菜单 */
					bm_system_info_show();
					bm_menu_gui_invalidate();
					bm_menu_draw(select);
					continue;
				}
				if (select == 6) {
					/* 设置：显示后回菜单，重新读取设置 */
					bm_settings_menu();
					lk_settings_read(&bm_cfg);
					bm_settings_apply(&bm_cfg);
					lk_lang_en = bm_cfg.language != 0;
					bm_menu_gui_invalidate();
					bm_menu_draw(select);
					continue;
				}
				if (select == 7) {
					/* 卸载内部储存 Linux：第一步只读列出 GPT */
					bm_uninstall_menu();
					bm_menu_gui_invalidate();
					bm_menu_draw(select);
					continue;
				}
				if (select == 4) {
					/* 设定机型：选完回到菜单，不启动 */
					int idx = bm_model_select(lk_board_index);

					if (idx >= 0)
						(void)lk_board_write(idx);
					{
						extern void bm_sd_forget(void);
						extern void bm_sd_probe(void);
						extern void bm_sd_power_off(void);

						bm_sd_forget();
						if (lk_board()->sd_init) {
							bm_sd_probe();
							bm_sd_power_off();
						}
					}
					bm_info_build();
					bm_menu_gui_invalidate();
					bm_menu_draw(select);
					continue;
				}
				dprintf(0, "[A/POWER] confirm select:%d\n", select);
				break;
			}

			k = bm_scan_key();
			/* Konkr：只方向键上/下；Air Mini：保留原来的音量键 17/0 */
			up = bm_up_pressed() || (!is_konkr && (k == BM_KEY_VOLUP_IDX));
			down = bm_down_pressed() || (!is_konkr && (k == BM_KEY_VOLDOWN_IDX));

			if (up && !down) {                   /* 上：方向键上 */
				g_boot_menu = true;
				select = bm_menu_step(select, -1);
				bm_menu_draw(select);
				video_set_cursor(video_get_rows() / 2 + 8, 0);
				while (bm_scan_key() >= 0 || bm_up_pressed())
					mdelay(20);
			} else if (down && !up) {            /* 下：方向键下 */
				g_boot_menu = true;
				select = bm_menu_step(select, +1);
				bm_menu_draw(select);
				video_set_cursor(video_get_rows() / 2 + 8, 0);
				while (bm_scan_key() >= 0 || bm_down_pressed())
					mdelay(20);
			} else if (k >= 0) {                 /* 未知按键：忽略 */
				while (bm_scan_key() >= 0)
					mdelay(20);
			}
			/* 说明卡自动滚动：0.5s 一行 */
			if (get_timer(scroll_t) >= 2000) {
				scroll_t = get_timer(0);
				bm_menu_gui_desc_scroll();
			}

			/* 菜单在屏幕上时 USB 可能随时枚举/掉线，状态变了就重画 */
			if (fastboot_usb_online() != g_fb_seen_online) {
				g_fb_seen_online = fastboot_usb_online();
				bm_menu_draw(select);
			}
			mdelay(20);
		}
	}

	switch (select) {
	case 0: /* 启动系统 */
		g_boot_mode = NORMAL_BOOT;
		break;
	case 8: /* Recovery 模式 */
		g_boot_mode = RECOVERY_BOOT;
		break;
	case 9: /* 重启 */
		mtk_arch_reset(1);
		while (1)
			;
		break;
	case 10: /* 关机 */
		video_printf("Powering off...\n");
		mt_power_off();
		/* mt_power_off() should not return; hang to be safe */
		while (1)
			;
		break;
	default:
		g_boot_mode = NORMAL_BOOT;
		break;
	}

	video_set_cursor(video_get_rows() / 2 + 8, 0);
	return;
#endif
}

BOOL boot_menu_key_trigger(void)
{
	//wait
	ulong begin = get_timer(0);
	dprintf(INFO, "\n%s Check  boot menu\n",MODULE_NAME);
	dprintf(INFO, "%s Wait for menu keys (VOL_DOWN+POWER)\n",MODULE_NAME);

	//let some case of recovery mode pass.
	if (unshield_recovery_detection()) {
		return TRUE;
	}

	/*
	 * 入口键：raw 17 = Konkr 的 homekey（也是 Air Mini 的音量上）；
	 * raw 0 / 电源+0 保留 Air Mini 原来的方式。
	 */
	bm_gpio_keys_init();
	while (get_timer(begin) < 5000) {
		if (mtk_detect_key(BM_KEY_VOLUP_IDX) ||
		    mtk_detect_key(BM_KEY_VOLDOWN_IDX) ||
		    (mtk_detect_key(MTK_PMIC_PWR_KEY) &&
		     mtk_detect_key(BM_KEY_VOLDOWN_IDX))) {
			mtk_wdt_disable();
			boot_mode_menu_select();
			mtk_wdt_init();
			return TRUE;
		}
	}
	return FALSE;
}

BOOL boot_menu_detection(void)
{
	return boot_menu_key_trigger();
}


int unshield_recovery_detection(void)
{
	//because recovery_check_command_trigger's BOOL is different from the BOOL in this file.
	//so use code like this type.
	return recovery_check_command_trigger()? TRUE:FALSE;
}
