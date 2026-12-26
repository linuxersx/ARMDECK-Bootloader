/*
 * GPT 解析与卸载写入：给「卸载内部储存 Linux」页面用。
 */
#ifndef _LK_UNINSTALL_H_
#define _LK_UNINSTALL_H_

#include <platform/mt_typedefs.h>

#define LK_UNINSTALL_MAX_PARTS	60
#define LK_UNINSTALL_NAME_LEN	40

struct lk_gpt_part {
	char name[LK_UNINSTALL_NAME_LEN];
	u64 bytes;
	int will_delete;	/* userdata 之后的非保留分区 */
	int reserved;		/* flashinfo / sgpt 等 */
};

/*
 * 读 pgpt 并解析主 GPT。
 * out 可为 NULL（只查 installed）；max 为 out 容量。
 * 返回分区数（可能大于 max），失败返回 -1。
 * installed = userdata 之后存在非保留的在用分区。
 */
int lk_uninstall_scan(struct lk_gpt_part *out, int max, int *installed);

/* 便捷函数。 */
int lk_uninstall_installed(void);
int lk_uninstall_list(struct lk_gpt_part *out, int max);

/*
 * 执行卸载：删除 userdata 之后的分区（保留 flashinfo/sgpt），
 * 把 userdata 扩展到保留区之前或磁盘末尾，写回主/备 GPT。
 * 返回：
 *   0  成功
 *  -1  GPT 读取/校验失败
 *  -2  没有 userdata
 *  -3  sgpt 不存在/空间不足
 *  -4  写入失败（已尝试回滚）
 */
int lk_uninstall_apply(void);

#endif /* _LK_UNINSTALL_H_ */
