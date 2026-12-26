/*
 * Per-model board profiles for MT6785 handhelds, plus the tiny persistent
 * record that remembers which one this unit is.
 *
 * Kept out of the menu code on purpose: adding a model should be a table edit
 * in board.c, not a change to the menu or to the platform port.
 */
#ifndef _BOARD_H_
#define _BOARD_H_

#include <platform/mt_typedefs.h>

/* longest model name we store (bytes, including the NUL) */
#define LK_BOARD_NAME	32
/* longest SD entry label we remember (bytes, including the NUL) */
#define LK_SD_LABEL	48

/* keep in sync with lk_boards[] in board.c */
#define LK_BOARD_COUNT	3

/*
 * Per-model board profile.
 *
 *   sd_init : bring the SD rails (MT6360 LDO5/LDO3) up and init the MSDC
 *             controller. The generic MT6785 entry leaves this off: it must
 *             not touch any board register, so SD stays uninitialised.
 *   hw_regs : allow board-specific register pokes (BROM boot flag, touch
 *             rail / pinmux probing). Off for the generic entry as well.
 *
 * The Air Mini carries the configuration this port was brought up with; the
 * other entries stay on lk defaults until their tables are filled in.
 */
struct lk_board_profile {
	const char *name;
	u8 sd_init;
	u8 hw_regs;
};

extern const struct lk_board_profile lk_boards[LK_BOARD_COUNT];

/* selection state: index 0 is the generic "MT6785" profile */
extern int lk_board_index;
extern char lk_board_name[LK_BOARD_NAME];

/* Clamped accessor: every user of board data goes through this. */
const struct lk_board_profile *lk_board(void);

/* Read/write the record in the tail of the misc partition. */
int lk_board_read(void);
int lk_board_write(int idx);

/* Last SD boot entry picked in the submenu (shown as the row's value). */
int lk_sd_last_read(char *label, int len);
int lk_sd_last_write(const char *label);

/*
 * 面板锁定记录（misc 同一 4KB 块，偏移 +0x200）。
 *
 * LK 首次成功初始化面板后，把命中的 LCM 驱动名和面板 ID 记下来，
 * 之后启动直接用它，跳过逐个候选的探测（多候选探测本身就可能在
 * 不匹配的面板上崩溃）。初始化失败时会清掉，下次重新全量探测。
 */
#define LK_PANEL_NAME	32

int lk_panel_rec_read(char *name, int len, u32 *panel_id);
int lk_panel_rec_write(const char *name, u32 panel_id);
void lk_panel_rec_clear(void);

/*
 * LK 启动设置（misc 同一 4KB 块，偏移 +0x300）。
 *
 * 对应 ABL 设置页里的：调试日志、日志写 SD、自动启动、长按音量加。
 * language 先预留，等菜单双语一起接。
 */
#define LK_AUTO_ANDROID		0
#define LK_AUTO_MENU		1
#define LK_AUTO_LAST_SD		2

#define LK_HOLD_MENU		0
#define LK_HOLD_RECOVERY	1
#define LK_HOLD_ANDROID		2

struct lk_settings {
	int debug_log;	/* 0/1 */
	int sd_log;	/* reserved: SD 日志已移除，保留字段避免设置记录重排 */
	int auto_boot;	/* LK_AUTO_* */
	int hold_vol;	/* LK_HOLD_* */
	int language;	/* 0 = 中文，1 = English（预留） */
};

void lk_settings_defaults(struct lk_settings *s);
int lk_settings_read(struct lk_settings *s);
int lk_settings_write(const struct lk_settings *s);

/*
 * 清除 LK 在 misc 里的全部私有记录：
 *   - 机型记录 LKDR、上次启动 LKSD、面板锁定 LKPN、设置 LKSG
 *   - boot guard（LKGB）
 * 不动 Android 的 bootloader_control（活动槽位）和 misc 开头的 bootloader
 * messages。返回 0 成功。
 */
int lk_misc_clear_all(void);

/* 菜单语言：0 = 中文，1 = English。 */
extern int lk_lang_en;
void lk_lang_load(void);
int lk_lang_toggle(void);

/* 按当前语言选择文案。 */
const char *lk_t(const char *zh, const char *en);

/* 菜单绘制入口用的整句翻译（静态文案 + 常见前缀）。 */
const char *lk_translate(const char *s);

#endif /* _BOARD_H_ */
