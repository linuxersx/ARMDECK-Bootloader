/*
 * 启动日志屏幕输出。
 *
 * 只在调试日志打开、且真正开始启动时启用；菜单显示时不启用。
 * 使用 LK 的 8x16 ASCII 视频控制台，黑底白字滚动。
 */
#include <string.h>

#include <video.h>
#include <log_store_lk.h>
#include <lk_bootlog.h>

extern void video_set_bgfg_colors(unsigned int bg, unsigned int fg);

static int  lk_log_wanted;
static int  lk_log_active;
static int  lk_log_busy;
static char lk_log_line[192];
static int  lk_log_len;

static void lk_log_flush(void)
{
	if (lk_log_len <= 0) {
		lk_log_busy = 1;
		video_puts("\n");
		lk_log_busy = 0;
		return;
	}

	lk_log_line[lk_log_len] = '\0';
	lk_log_busy = 1;
	video_puts(lk_log_line);
	lk_log_busy = 0;
	lk_log_len = 0;
}

void lk_bootlog_putc(char c)
{
	if (!lk_log_active || lk_log_busy)
		return;

	if (c == '\r')
		return;
	if (c == '\n') {
		if (lk_log_len < (int)sizeof(lk_log_line) - 1)
			lk_log_line[lk_log_len++] = '\n';
		lk_log_flush();
		return;
	}

	if (c == '\t' || (c >= 0x20 && c < 0x7f)) {
		lk_log_line[lk_log_len++] = c;
	} else {
		lk_log_line[lk_log_len++] = ' ';
	}

	if (lk_log_len >= (int)sizeof(lk_log_line) - 1)
		lk_log_flush();
}

static void lk_log_dump_tail(void)
{
	u32 base = current_buf_addr_get();
	u32 start = current_lk_buf_addr_get();
	u32 total = current_buf_pl_lk_log_size_get();
	u32 end, begin, i;
	int lines = 0;

	if (!base || !start || !total || total > LOG_STORE_SIZE)
		return;
	if (start < base || (start - base) >= total)
		return;

	end = base + total;
	if (end <= start)
		return;

	begin = start;
	for (i = end; i > start && (end - i) < 4096; i--) {
		if (*(const u8 *)(i - 1) == '\n') {
			lines++;
			if (lines > 20) {
				begin = i;
				break;
			}
		}
	}

	lk_log_len = 0;
	for (i = begin; i < end; i++)
		lk_bootlog_putc(*(const char *)i);
	lk_log_flush();
}

void lk_bootlog_set_enabled(int on)
{
	lk_log_wanted = on != 0;
	if (!lk_log_wanted) {
		lk_log_active = 0;
		lk_log_len = 0;
	}
}

void lk_bootlog_enable_real(void) __attribute__((section(".uninstall_text"), noinline, used));
void lk_bootlog_enable_real(void)
{
	if (!lk_log_wanted || lk_log_active)
		return;

	/* 先清屏；此时 active 仍为 0，避免清屏过程自己写日志造成递归。 */
	lk_log_busy = 1;
	video_set_bgfg_colors(0xFF000000, 0xFFFFFFFF);
	video_clean_screen();
	video_set_cursor(0, 0);
	lk_log_busy = 0;

	lk_log_active = 1;
	lk_log_len = 0;

	lk_log_dump_tail();
}

void lk_bootlog_disable(void)
{
	lk_log_active = 0;
	lk_log_busy = 0;
	lk_log_len = 0;
}

int lk_bootlog_active_real(void) __attribute__((section(".uninstall_text"), noinline, used));
int lk_bootlog_active_real(void)
{
	return lk_log_active;
}

void lk_bootlog_enable(void)
{
	lk_bootlog_enable_real();
}

int lk_bootlog_active(void)
{
	return lk_bootlog_active_real();
}
