/*
 * 启动日志屏幕输出：调试日志打开时，启动阶段用黑底白字滚动显示 LK 日志。
 */
#ifndef _LK_BOOTLOG_H_
#define _LK_BOOTLOG_H_

/* 设置「是否想要屏幕日志」（由调试日志开关控制）。 */
void lk_bootlog_set_enabled(int on);

/* 真正进入启动阶段时调用：清黑屏、打印 log store 末尾、开始实时回显。 */
void lk_bootlog_enable(void);

/* 退出启动日志模式（进入菜单或启动失败回菜单时）。 */
void lk_bootlog_disable(void);

/* 当前是否正在屏幕输出日志。 */
int lk_bootlog_active(void);

/* dprintf 字符钩子。 */
void lk_bootlog_putc(char c);

#endif /* _LK_BOOTLOG_H_ */
