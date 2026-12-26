/*
 * Board table and its persistent record.
 *
 * Where the record lives: Android keeps its bootloader messages in the first
 * few KB of the misc partition, and the boot guard owns the last 4 KB, so the
 * board record sits in the 4 KB block before the guard. A magic plus checksum
 * guards against reading garbage (e.g. an erased partition).
 */
#include <sys/types.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <debug.h>
#include <part_interface.h>
#include <platform/mt_typedefs.h>
#include <lk_board.h>

const struct lk_board_profile lk_boards[LK_BOARD_COUNT] = {
	{ "MT6785 (通用)",          0, 0 },   /* defaults, no register access */
	{ "AYANEO Pocket Air Mini", 1, 1 },   /* the board this port was built on */
	{ "Konkr Pocket Advance",   1, 0 },   /* B3: SD on for test */
};

int lk_board_index = -1;
char lk_board_name[LK_BOARD_NAME];

#define LK_BOARD_MAGIC	0x4C4B4452u	/* "LKDR" */
#define LK_BOARD_VERSION	3

/* 同一 4 KB 块里的另一条小记录：上次选中的 SD 引导项（主菜单右侧值框）。 */
#define LK_SD_MAGIC	0x4C4B5344u	/* "LKSD" */
#define LK_SD_SLOT	0x100

struct lk_board_rec {
	u32 magic;
	u32 version;
	u32 index;
	u32 sum;
	char name[LK_BOARD_NAME];
};

const struct lk_board_profile *lk_board(void)
{
	if (lk_board_index < 0 || lk_board_index >= LK_BOARD_COUNT)
		return &lk_boards[0];
	return &lk_boards[lk_board_index];
}

static u32 lk_board_sum(const struct lk_board_rec *rec)
{
	const u8 *p = (const u8 *)rec;
	u32 sum = 0;
	u32 i;

	/* the checksum field itself is excluded */
	for (i = 0; i < sizeof(*rec); i++)
		if (i < offsetof(struct lk_board_rec, sum) ||
		    i >= offsetof(struct lk_board_rec, sum) + sizeof(rec->sum))
			sum = (sum << 1 | sum >> 31) ^ p[i];
	return sum;
}

struct lk_sd_rec {
	u32 magic;
	u32 sum;
	char label[LK_SD_LABEL];
};

static u32 lk_sd_sum(const struct lk_sd_rec *rec)
{
	const u8 *p = (const u8 *)rec;
	u32 sum = 0;
	u32 i;

	for (i = 0; i < sizeof(*rec); i++)
		if (i < offsetof(struct lk_sd_rec, sum) ||
		    i >= offsetof(struct lk_sd_rec, sum) + sizeof(rec->sum))
			sum = (sum << 1 | sum >> 31) ^ p[i];
	return sum;
}

static off_t lk_board_off(void)
{
	u64 sz = partition_get_size_by_name("misc");

	if (sz < 64 * 1024)
		return (off_t)-1;
	/*
	 * 8 KB from the end: the last 4 KB block belongs to the boot guard
	 * (platform.c, "LKGB" record), so the board record lives in the block
	 * just before it.
	 */
	return (off_t)((sz - 8192) & ~(u64)4095);
}

/*
 * A missing / invalid record means "generic": lk uses its own defaults and the
 * misc partition is left untouched. Returns 0 when a specific model is stored.
 */
int lk_board_read(void)
{
	struct lk_board_rec rec;
	off_t off = lk_board_off();

	lk_board_index = 0;			/* generic */
	snprintf(lk_board_name, sizeof(lk_board_name), "%s",
		 lk_boards[0].name);

	if (off < 0)
		return -1;
	if (partition_read("misc", off, (u8 *)&rec, sizeof(rec)) !=
	    (ssize_t)sizeof(rec))
		return -1;
	if (rec.magic != LK_BOARD_MAGIC || rec.version != LK_BOARD_VERSION ||
	    rec.index >= LK_BOARD_COUNT || rec.sum != lk_board_sum(&rec))
		return -1;

	lk_board_index = (int)rec.index;
	snprintf(lk_board_name, sizeof(lk_board_name), "%s",
		 lk_boards[lk_board_index].name);
	return 0;
}

static off_t lk_sd_off(void)
{
	off_t off = lk_board_off();

	return (off < 0) ? (off_t)-1 : (off_t)(off + LK_SD_SLOT);
}

int lk_sd_last_read(char *label, int len)
{
	struct lk_sd_rec rec;
	off_t off = lk_sd_off();

	if (off < 0 || len <= 0)
		return -1;
	if (partition_read("misc", off, (u8 *)&rec, sizeof(rec)) !=
	    (ssize_t)sizeof(rec))
		return -1;
	if (rec.magic != LK_SD_MAGIC || rec.sum != lk_sd_sum(&rec))
		return -1;
	rec.label[sizeof(rec.label) - 1] = '\0';
	snprintf(label, len, "%s", rec.label);
	return 0;
}

int lk_sd_last_write(const char *label)
{
	struct lk_sd_rec rec;
	off_t off = lk_sd_off();

	if (off < 0 || !label)
		return -1;
	memset(&rec, 0, sizeof(rec));
	rec.magic = LK_SD_MAGIC;
	snprintf(rec.label, sizeof(rec.label), "%s", label);
	rec.sum = lk_sd_sum(&rec);
	return (partition_write("misc", off, (u8 *)&rec, sizeof(rec)) ==
		(ssize_t)sizeof(rec)) ? 0 : -1;
}

int lk_board_write(int idx)
{
	struct lk_board_rec rec;
	off_t off = lk_board_off();

	if (idx < 0 || idx >= LK_BOARD_COUNT || off < 0)
		return -1;

	memset(&rec, 0, sizeof(rec));
	rec.magic = LK_BOARD_MAGIC;
	rec.version = LK_BOARD_VERSION;
	rec.index = (u32)idx;
	snprintf(rec.name, sizeof(rec.name), "%s", lk_boards[idx].name);
	rec.sum = lk_board_sum(&rec);

	if (partition_write("misc", off, (u8 *)&rec, sizeof(rec)) !=
	    (ssize_t)sizeof(rec))
		return -1;

	if (lk_board_read() != 0)
		return -1;
	return (lk_board_index == idx) ? 0 : -1;
}

/* ---------------- panel lock record ---------------- */

#define LK_PANEL_MAGIC	0x4C4B504Eu	/* "LKPN" */
#define LK_PANEL_VERSION 1u
#define LK_PANEL_SLOT	0x200		/* 同一 4KB 块内，board(0x0) / sd(0x100) 之后 */

struct lk_panel_rec {
	u32 magic;
	u32 version;
	u32 panel_id;
	u32 sum;
	char name[LK_PANEL_NAME];
};

static u32 lk_panel_sum(const struct lk_panel_rec *rec)
{
	const u8 *p = (const u8 *)rec;
	u32 sum = 0;
	u32 i;

	for (i = 0; i < sizeof(*rec); i++)
		if (i < offsetof(struct lk_panel_rec, sum) ||
		    i >= offsetof(struct lk_panel_rec, sum) + sizeof(rec->sum))
			sum = (sum << 1 | sum >> 31) ^ p[i];
	return sum;
}

static off_t lk_panel_off(void)
{
	off_t off = lk_board_off();

	return (off < 0) ? (off_t)-1 : (off_t)(off + LK_PANEL_SLOT);
}

/*
 * 读面板锁定记录。
 * 返回 0 表示记录有效，*name / *panel_id 有效；否则 -1（调用方走自动探测）。
 */
int lk_panel_rec_read(char *name, int len, u32 *panel_id)
{
	struct lk_panel_rec rec;
	off_t off = lk_panel_off();

	if (off < 0 || len <= 0)
		return -1;
	if (partition_read("misc", off, (u8 *)&rec, sizeof(rec)) !=
	    (ssize_t)sizeof(rec))
		return -1;
	if (rec.magic != LK_PANEL_MAGIC || rec.version != LK_PANEL_VERSION ||
	    rec.sum != lk_panel_sum(&rec))
		return -1;

	rec.name[sizeof(rec.name) - 1] = '\0';
	if (rec.name[0] == '\0')
		return -1;

	snprintf(name, len, "%s", rec.name);
	if (panel_id)
		*panel_id = rec.panel_id;
	return 0;
}

/* 面板初始化成功后写入（同一块只写一次，之后一直复用）。 */
int lk_panel_rec_write(const char *name, u32 panel_id)
{
	struct lk_panel_rec rec;
	off_t off = lk_panel_off();

	if (off < 0 || !name || !name[0])
		return -1;

	memset(&rec, 0, sizeof(rec));
	rec.magic = LK_PANEL_MAGIC;
	rec.version = LK_PANEL_VERSION;
	rec.panel_id = panel_id;
	snprintf(rec.name, sizeof(rec.name), "%s", name);
	rec.sum = lk_panel_sum(&rec);

	if (partition_write("misc", off, (u8 *)&rec, sizeof(rec)) !=
	    (ssize_t)sizeof(rec))
		return -1;
	return 0;
}

/* 面板初始化失败时清掉，下次启动重新全量探测。 */
void lk_panel_rec_clear(void)
{
	struct lk_panel_rec rec;
	off_t off = lk_panel_off();

	if (off < 0)
		return;
	memset(&rec, 0, sizeof(rec));
	partition_write("misc", off, (u8 *)&rec, sizeof(rec));
}

/* ---------------- LK 启动设置 ---------------- */

#define LK_SETTINGS_MAGIC	0x4C4B5347u	/* "LKSG" */
#define LK_SETTINGS_VERSION	1u
#define LK_SETTINGS_SLOT	0x300

struct lk_settings_rec {
	u32 magic;
	u32 version;
	u32 debug_log;
	u32 sd_log;
	u32 auto_boot;
	u32 hold_vol;
	u32 language;
	u32 sum;
};

static off_t lk_settings_off(void)
{
	off_t off = lk_board_off();

	return (off < 0) ? (off_t)-1 : (off_t)(off + LK_SETTINGS_SLOT);
}

static u32 lk_settings_sum(const struct lk_settings_rec *rec)
{
	const u8 *p = (const u8 *)rec;
	u32 sum = 0;
	u32 i;

	for (i = 0; i < sizeof(*rec); i++)
		if (i < offsetof(struct lk_settings_rec, sum) ||
		    i >= offsetof(struct lk_settings_rec, sum) + sizeof(rec->sum))
			sum = (sum << 1 | sum >> 31) ^ p[i];
	return sum;
}

void lk_settings_defaults(struct lk_settings *s)
{
	if (!s)
		return;
	s->debug_log = 1;
	s->sd_log = 0;
	s->auto_boot = LK_AUTO_ANDROID;
	s->hold_vol = LK_HOLD_ANDROID;
	s->language = 0;
}

int lk_settings_read(struct lk_settings *s)
{
	struct lk_settings_rec rec;
	off_t off = lk_settings_off();

	if (!s)
		return -1;
	lk_settings_defaults(s);
	if (off < 0)
		return -1;
	if (partition_read("misc", off, (u8 *)&rec, sizeof(rec)) !=
	    (ssize_t)sizeof(rec))
		return -1;
	if (rec.magic != LK_SETTINGS_MAGIC ||
	    rec.version != LK_SETTINGS_VERSION ||
	    rec.sum != lk_settings_sum(&rec))
		return -1;

	if (rec.auto_boot > LK_AUTO_LAST_SD || rec.hold_vol > LK_HOLD_ANDROID ||
	    rec.language > 1)
		return -1;

	s->debug_log = rec.debug_log ? 1 : 0;
	s->sd_log = rec.sd_log ? 1 : 0;
	s->auto_boot = (int)rec.auto_boot;
	s->hold_vol = (rec.hold_vol == LK_HOLD_MENU) ?
		      LK_HOLD_ANDROID : (int)rec.hold_vol;
	s->language = (int)rec.language;
	return 0;
}

int lk_settings_write(const struct lk_settings *s)
{
	struct lk_settings_rec rec;
	off_t off = lk_settings_off();

	if (!s || off < 0)
		return -1;

	memset(&rec, 0, sizeof(rec));
	rec.magic = LK_SETTINGS_MAGIC;
	rec.version = LK_SETTINGS_VERSION;
	rec.debug_log = s->debug_log ? 1 : 0;
	rec.sd_log = s->sd_log ? 1 : 0;
	rec.auto_boot = (u32)s->auto_boot;
	rec.hold_vol = (u32)s->hold_vol;
	rec.language = (u32)s->language;
	rec.sum = lk_settings_sum(&rec);

	return (partition_write("misc", off, (u8 *)&rec, sizeof(rec)) ==
		(ssize_t)sizeof(rec)) ? 0 : -1;
}

/* ---------------- 菜单语言 ---------------- */

int lk_lang_en;

const char *lk_t(const char *zh, const char *en)
{
	return lk_lang_en ? en : zh;
}

void lk_lang_load(void)
{
	struct lk_settings s;

	lk_settings_read(&s);
	lk_lang_en = s.language != 0;
}

int lk_lang_toggle(void)
{
	struct lk_settings s;

	lk_settings_read(&s);
	s.language = s.language ? 0 : 1;
	lk_settings_write(&s);
	lk_lang_en = s.language != 0;
	return lk_lang_en;
}

struct lk_tr {
	const char *zh;
	const char *en;
};

static const struct lk_tr lk_tr_exact[] = {
	/* 主菜单 */
	{ "启动系统", "Boot System" },
	{ "启动 Android 系统", "Boot Android" },
	{ "按默认流程启动 boot_a / boot_b 里的原厂 Android 镜像。",
	  "Boot the stock Android image from boot_a / boot_b." },
	{ "切换语言 (Language)", "Toggle Language" },
	{ "切换菜单语言", "Switch menu language" },
	{ "在中文和 English 之间切换。", "Switch between Chinese and English." },
	{ "启动选项", "Boot Options" },
	{ "从 TF 卡 / 内部分区选择系统启动", "Boot from TF card / internal partitions" },
	{ "扫描 TF 卡和内部 eMMC 的 FAT 分区：根目录或任意子目录里只要有 Image.gz / Image / vmlinuz / initramfs.gz / initrd.gz / dtbs.img（或旧的 board.dtb），就是一个引导项；根目录的 KERNEL / boot.img 也能直接启动。\n另外可以进「浏览分区文件」手动选空分区里的 boot.img。\n目录里放 title.txt 可自定义显示名；改内核只动卡上的文件。",
	  "Scan FAT partitions on the TF card and internal eMMC: any Image.gz / Image / vmlinuz / initramfs.gz / initrd.gz / dtbs.img (or old board.dtb) in the root or a subdirectory is a boot entry; a KERNEL / boot.img in the root can also boot directly.\nYou can also use Browse partition files to pick boot.img from an empty partition.\nPut title.txt in the directory to customize the name; kernel changes only touch card files." },
	{ "设定机型", "Model Select" },
	{ "选择这台机器的机型", "Select this device's model" },
	{ "选中的机型写入 misc 分区（倒数第 2 个 4 KB 块，最后一块留给启动 guard）。\n换机型（刷了别的机器的固件）时重新选一次。",
	  "The selected model is written to misc (second-to-last 4 KB block; the last block is reserved for the boot guard).\nSelect again when changing models (after flashing another device's firmware)." },
	{ "系统信息", "System Info" },
	{ "设备与启动状态", "Device and boot status" },
	{ "查看机型、内存、存储、序列号、启动原因、当前槽位和 USB 状态。",
	  "View model, memory, storage, serial, boot reason, current slot and USB status." },
	{ "设置", "Settings" },
	{ "LK 启动设置", "LK boot settings" },
	{ "调试日志、长按音量加、切换启动槽位、清除 misc。",
	  "Debug log, Hold Vol+, boot slot and misc clear." },
	{ "自动启动", "Auto boot" },
	{ "无按键启动行为", "Boot without keys" },
	{ "Android 直接进系统；LK菜单 停在启动菜单；上次启动 启动上次选择的引导项。\n在此按 A 切换。",
	  "Android boots directly; LK MENU stays in the menu; Last Boot boots the last selected entry.\nPress A here to switch." },
	{ "Recovery 模式", "Recovery Mode" },
	{ "从 recovery 分区启动恢复镜像。", "Boot the recovery image from the recovery partition." },
	{ "重启", "Reboot" },
	{ "重启设备", "Reboot device" },
	{ "重新启动设备。", "Restart the device." },
	{ "关机", "Power Off" },
	{ "关闭设备。", "Power off the device." },
	{ "卸载内部储存 Linux", "Uninstall internal Linux" },
	{ "删除内部 Linux 分区", "Remove internal Linux partitions" },
	{ "只列出 userdata 之后的关键分区；* 分区会被删除，userdata 扩展。\n保留 flashinfo/sgpt；执行时写主/备 GPT。",
	  "Only key partitions after userdata are listed; * partitions are deleted and userdata is extended.\nflashinfo/sgpt are kept; uninstall writes primary/backup GPT." },
	{ "内部存储 GPT 分区（仅关键分区）", "Internal storage GPT (key partitions)" },
	{ "方向键/音量键 移动   A 执行/返回   B 返回", "Arrows/Vol: Move   A: Select   B: Back" },
	{ "读取失败", "Read failed" },
	{ "无法读取或校验内部存储 GPT（pgpt）。", "Cannot read or verify the internal storage GPT (pgpt)." },
	{ "系统保留", "Reserved" },
	{ "将被删除", "Will delete" },
	{ "保留并扩展到可用末尾", "Keep and extend" },
	{ "保留", "Keep" },
	{ "已检测到内部 Linux：* 分区将被删除，执行卸载会写 GPT。",
	  "Internal Linux found: * partitions will be deleted; uninstall writes GPT." },
	{ "未检测到内部 Linux：userdata 之后没有可删除分区。",
	  "No internal Linux found: no removable partitions after userdata." },
	{ "执行卸载（删除 * 分区）", "Uninstall (delete *)" },
	{ "删除 * 标记的分区，把 userdata 扩展到可用末尾；保留 flashinfo/sgpt。不可逆。",
	  "Delete * partitions, extend userdata. flashinfo/sgpt kept. Irreversible." },
	{ "确认执行", "Confirm" },
	{ "会删除 * 标记的分区，并把 userdata 扩展到可用末尾；\n保留 flashinfo/sgpt。操作不可逆，完成后自动重启。\n\nA 确认执行    B 取消",
	  "Delete * partitions and extend userdata;\nflashinfo/sgpt are kept. Irreversible; reboots when done.\n\nA confirm    B cancel" },
	{ "完成", "Done" },
	{ "GPT 已更新，正在重启…", "GPT updated; rebooting…" },
	{ "失败", "Failed" },
	{ "没有找到 userdata 分区", "userdata partition not found" },
	{ "备份 GPT 不可用或空间不足", "backup GPT unavailable" },
	{ "写入失败，尝试回滚 GPT", "write failed; rollback attempted" },
	{ "GPT 读取/校验失败", "GPT read/verify failed" },

	/* 头栏 / 页脚 */
	{ "ARMDECK引导菜单(LK)", "ARMDECK Boot Menu (LK)" },
	{ "作者: QQ: 大古队员   AKA: linuxersx   AKA: B站丿书香丿",
	  "Author: QQ: 大古队员   AKA: linuxersx   AKA: bilibili 丿书香丿" },
	{ "方向键/音量键 移动    A 确认    B 返回", "Arrows/Vol: Move   A: OK   B: Back" },
	{ "方向键/音量键 移动   A 确认   B 返回", "Arrows/Vol: Move   A: OK   B: Back" },
	{ "方向键/音量键 移动   A 修改   B 返回", "Arrows/Vol: Move   A: Change   B: Back" },
	{ "本LK仅免费使用，如您花钱购买请找他麻烦", "This LK is free; if you paid, contact the seller." },
	{ "说明", "Details" },
	{ "设备信息", "Device Info" },
	{ "USB FASTBOOT 已连接", "USB FASTBOOT connected" },
	{ "USB FASTBOOT 等待连线", "USB FASTBOOT waiting" },

	/* 设备信息卡 */
	{ "机型", "Model" },
	{ "处理器", "CPU" },
	{ "内存", "Memory" },
	{ "内置储存", "Internal" },
	{ "SD 卡", "SD Card" },
	{ "LK 构建", "LK Build" },
	{ "MT6785 (通用)", "MT6785 (generic)" },
	{ "未设定", "Not set" },
	{ "未配置", "Not configured" },
	{ "检测中…", "Detecting…" },
	{ "未插入", "Not inserted" },
	{ "未知", "Unknown" },
	{ "已锁定", "Locked" },
	{ "已解锁", "Unlocked" },
	{ "已启用", "Enabled" },
	{ "已禁用", "Disabled" },
	{ "已连接", "Connected" },
	{ "等待连线", "Waiting" },
	{ "GREEN (已通过)", "GREEN (passed)" },
	{ "YELLOW (自定义密钥)", "YELLOW (custom key)" },
	{ "ORANGE (已解锁)", "ORANGE (unlocked)" },
	{ "RED (校验失败)", "RED (verify failed)" },

	/* 设置页 */
	{ "清除 LK 的 misc 数据", "Clear LK misc data" },
	{ "返回", "Back" },
	{ "开", "On" },
	{ "关", "Off" },
	{ "菜单", "Menu" },
	{ "切换 boot_a / boot_b 的当前活动槽。切换后本次启动即生效。",
	  "Switch the active boot_a / boot_b slot. Takes effect on this boot." },
	{ "控制 LK 的 RAM 日志；关闭后「上一步日志」不再更新。",
	  "Control the LK RAM log; when off, Last log stops updating." },
	{ "无按键启动时：Android 直接进系统；LK菜单 停在启动菜单；上次启动 启动上次选择的引导项。",
	  "On boot without keys: Android boots directly; LK MENU stays in the menu; Last Boot boots the last selected entry." },
	{ "LK菜单", "LK MENU" },
	{ "上次启动", "Last Boot" },
	{ "开机按住音量加时执行的动作：Android / Recovery。",
	  "Action when holding Vol+ at power-on: Android / Recovery." },
	{ "清除机型、面板锁定、上次启动项、语言、调试日志、自动启动、长按音量加；不改 Android 的活动槽位。",
	  "Clear model, panel lock, last boot entry, language, debug log, auto boot and Hold Vol+; Android boot slot is unchanged." },
	{ "返回主菜单。", "Back to main menu." },
	{ "设置保存在 misc", "Saved in misc" },
	{ "调试日志已打开", "Debug log: on" },
	{ "调试日志已关闭", "Debug log: off" },
	{ "已恢复默认设置", "Defaults restored" },
	{ "清除 misc 失败", "Failed to clear misc" },
	{ "已清除 LK 的 misc 数据，重启后重新选择机型",
	  "LK misc data cleared; select the model again after reboot" },
	{ "切换启动槽位失败", "Slot switch failed" },
	{ "保存失败（misc 写入错误）", "Save failed (misc write error)" },
	{ "还原默认设置", "Reset defaults" },
	{ "确认操作", "Confirm" },
	{ "恢复调试日志、自动启动、长按音量加为默认值。\n不改动机型、面板记录和启动槽位。\n\nA 确认还原    B 取消",
	  "Reset debug log, auto boot and Hold Vol+ to defaults.\nModel, panel record and boot slot are unchanged.\n\nA Confirm    B Cancel" },
	{ "A 确认还原    B 取消", "A Confirm    B Cancel" },
	{ "A 确认   B 取消", "A Confirm   B Cancel" },

	/* 设定机型 */
	{ "跳过（本次不保存）", "Skip (do not save)" },
	{ "通用配置：不使用任何板级寄存器，SD / BROM 等机型相关功能关闭。",
	  "Generic: no board registers; SD / BROM features are disabled." },
	{ "AYANEO Pocket Air Mini：SD 上电与寄存器访问按这台机器配置；dtbs.img 里用 apamini。",
	  "AYANEO Pocket Air Mini: SD power and registers use this model's config; use apamini in dtbs.img." },
	{ "Konkr Pocket Advance：SD 上电与寄存器访问按这台机器配置；dtbs.img 里用 kpa。",
	  "Konkr Pocket Advance: SD power and registers use this model's config; use kpa in dtbs.img." },
	{ "不写入记录，下次进入菜单时会再次询问。", "Do not save; ask again next time." },
	{ "记录写入 misc 倒数第 2 个 4 KB 块", "Record is written to the second-to-last 4 KB block of misc" },

	/* 启动选项 / 分区浏览 */
	{ "启动选项 (TF/内部)", "Boot Options" },
	{ "选择要启动的引导项", "Choose a boot entry" },
	{ "Android（正常启动）", "Android (normal boot)" },
	{ "使用正常启动流程，引导当前活动槽的 Android 系统",
	  "Boot the current active slot's Android system normally" },
	{ "浏览分区文件", "Browse partition files" },
	{ "先选 FAT 分区（TF 卡或内部），再浏览并直接引导 boot.img / KERNEL",
	  "Pick a FAT partition (TF card or internal), then browse and boot boot.img / KERNEL" },
	{ "返回主菜单", "Back to main menu" },
	{ "返回上一级菜单", "Back to previous menu" },
	{ "没有自动识别到引导目录；可用「浏览分区文件」手动选 boot.img",
	  "No boot directory found; use Browse partition files to pick boot.img" },
	{ "选中后按确认启动", "Press confirm to boot" },
	{ "分区文件浏览", "Partition browser" },
	{ "选择 FAT 分区", "Select FAT partition" },
	{ "没有 FAT 分区", "No FAT partition" },
	{ "TF 卡和内部存储都没有检测到 FAT/FAT32/exFAT 分区",
	  "No FAT/FAT32/exFAT partition found on TF card or internal storage" },
	{ "A 选择此分区并浏览文件", "A: select this partition and browse" },
	{ "返回上一页", "Back" },
	{ "返回启动选项", "Back to boot options" },
	{ "重新选择分区", "Select partition again" },
	{ "返回分区列表", "Back to partition list" },
	{ "退出浏览", "Exit browse" },
	{ "返回上一级目录", "Back to parent directory" },
	{ "目录：A 进入", "Directory: A to enter" },
	{ "文件：A 直接引导（boot.img / ROCKNIX KERNEL）",
	  "File: A to boot (boot.img / ROCKNIX KERNEL)" },
	{ "方向键 移动   A 进入/引导   B 返回", "Arrows: Move   A: Enter/Boot   B: Back" },
	{ "方向键 移动   A 选择   B 返回", "Arrows: Move   A: Select   B: Back" },
	{ "扫描中", "Scanning" },
	{ "正在扫描 TF 卡…", "Scanning TF card…" },
	{ "无卡", "No card" },
	{ "没有检测到可用的 TF 卡（已重试 3 次）", "No usable TF card (retried 3 times)" },
	{ "挂载失败", "Mount failed" },
	{ "无法挂载 TF 卡上的文件系统（已重试 3 次）", "Cannot mount the TF card filesystem (retried 3 times)" },
	{ "无法挂载所选分区", "Cannot mount the selected partition" },
	{ "该机型未配置 SD 初始化", "SD init is not configured for this model" },
	{ "TF 卡", "TF card" },
	{ "内部", "Internal" },
	{ "卡根目录", "Card root" },
	{ "未选择机型", "No model selected" },
	{ "未选机型", "No model selected" },
	{ "请先在主菜单「设定机型」里选择 Air Mini 或 Konkr，\n再进入启动选项。",
	  "Select Air Mini or Konkr in Model Settings first, then open Boot Options." },
	{ "未检测到 TF 卡：仅显示内部 eMMC 与 Android 启动项",
	  "No TF card: showing internal eMMC and Android entries only" },
	{ "启动失败", "Boot failed" },
	{ "解析 boot.img 失败", "Failed to parse boot.img" },
	{ "boot_linux 返回了", "boot_linux returned" },
	{ "解析 KERNEL 失败", "Failed to parse KERNEL" },
	{ "读不出这个文件", "Cannot read this file" },
	{ "文件不存在、读坏了，或者太大了", "Missing, corrupt, or too large" },
	{ "这个文件不能启动", "This file cannot boot" },
	{ "它不是 boot.img / ROCKNIX KERNEL（缺少 ANDROID! 头）",
	  "Not a boot.img / ROCKNIX KERNEL (missing ANDROID! header)" },
	{ "未设定机型", "Model not set" },
	{ "当前是 MT6785（通用）配置，这个镜像里有多份 DTB，无法确定用哪一份。",
	  "Generic MT6785: multiple DTBs in this image; cannot choose one." },
	{ "请返回主菜单选『设定机型』", "Return to the main menu and select a model." },
	{ "没有匹配到 DTB", "No matching DTB" },
	{ "镜像里的 DTB 和当前机型名都不匹配", "No DTB matches the selected model." },
	{ "A/B 返回主菜单", "A/B Back to menu" },
	{ "正在读取 KERNEL…", "Reading KERNEL…" },
	{ "无法重新挂载该分区", "Cannot remount this partition" },
	{ "正在读取引导文件…", "Reading boot files…" },
	{ "正在启动 Linux…", "Starting Linux…" },
	{ "引导文件无效", "Invalid boot files" },
	{ "文件不可用", "File unavailable" },
	{ "当前是 MT6785（通用）配置，dtbs.img 里有多份 DTB，无法确定用哪一份。",
	  "Generic MT6785: multiple DTBs in dtbs.img; cannot choose one." },
	{ "dtbs.img 里没有与当前机型名匹配的 DTB", "No DTB in dtbs.img matches the selected model." },
};

static const struct lk_tr lk_tr_prefix[] = {
	{ "机型: ", "Model: " },
	{ "处理器: ", "CPU: " },
	{ "序列号: ", "Serial: " },
	{ "平台: ", "Platform: " },
	{ "设备状态: ", "Device state: " },
	{ "安全启动: ", "Secure boot: " },
	{ "校验启动: ", "Verified boot: " },
	{ "启动方式: ", "Boot: " },
	{ "内存: ", "Memory: " },
	{ "显示: ", "Display: " },
	{ "LK 构建: ", "LK build: " },
	{ "内部存储: ", "Internal storage: " },
	{ "SD 卡: ", "SD card: " },
	{ "上一步日志: ", "Last log: " },
	{ "面板: ", "Panel: " },
	{ "面板旋转: ", "Panel rotation: " },
	{ "面板 ID: ", "Panel ID: " },
	{ "启动原因: ", "Boot reason: " },
	{ "当前槽位: ", "Current slot: " },
	{ "USB Fastboot: ", "USB Fastboot: " },
	{ "SD 上次选择: ", "Last SD selection: " },
	{ "切换启动槽位：", "Boot slot: " },
	{ "调试日志：", "Debug log: " },
	{ "自动启动：", "Auto boot: " },
	{ "长按音量加：", "Hold Vol+: " },
	{ "内置 ", "Internal " },
	{ "USB 传输中…", "USB transfer…" },
};

static char lk_tr_buf[256];

const char *lk_translate(const char *s)
{
	size_t i;

	if (!lk_lang_en || !s || !s[0])
		return s;

	for (i = 0; i < sizeof(lk_tr_exact) / sizeof(lk_tr_exact[0]); i++) {
		if (!strcmp(s, lk_tr_exact[i].zh))
			return lk_tr_exact[i].en;
	}

	for (i = 0; i < sizeof(lk_tr_prefix) / sizeof(lk_tr_prefix[0]); i++) {
		size_t n = strlen(lk_tr_prefix[i].zh);

		if (!strncmp(s, lk_tr_prefix[i].zh, n)) {
			char tmp[192];

			snprintf(tmp, sizeof(tmp), "%s", lk_translate(s + n));
			snprintf(lk_tr_buf, sizeof(lk_tr_buf), "%s%s",
				 lk_tr_prefix[i].en, tmp);
			return lk_tr_buf;
		}
	}

	return s;
}

/*
 * 清除 LK 在 misc 里的全部私有数据。
 *
 * 布局：misc 开头是 Android 的 bootloader messages / bootloader_control，
 * LK 的记录在倒数第 2 个 4 KB 块（LKDR/LKSD/LKPN/LKSG），
 * boot guard（LKGB）在最后一个 4 KB 块。这里只清这两个块。
 */
int lk_misc_clear_all(void)
{
	static u8 zero[4096];
	u64 sz = partition_get_size_by_name("misc");
	off_t lk_off, guard_off;

	if (sz < 64 * 1024)
		return -1;

	lk_off = (off_t)((sz - 8192) & ~(u64)4095);
	guard_off = (off_t)(sz - 4096);

	memset(zero, 0, sizeof(zero));
	if (partition_write("misc", lk_off, zero, sizeof(zero)) !=
	    (ssize_t)sizeof(zero))
		return -1;
	if (guard_off != lk_off &&
	    partition_write("misc", guard_off, zero, sizeof(zero)) !=
	    (ssize_t)sizeof(zero))
		return -1;

	/* 内存态也回到“未记录机型”的通用 profile。 */
	lk_board_index = 0;
	snprintf(lk_board_name, sizeof(lk_board_name), "%s", lk_boards[0].name);
	return 0;
}
