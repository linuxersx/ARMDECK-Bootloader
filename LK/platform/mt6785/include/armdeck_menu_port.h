/*
 * LK side of the shared Armdeck menu core.
 *
 * ui_port.h is the platform-neutral drawing contract; the helpers below are
 * LK specific (the core itself never calls them, only the renderer does).
 */
#ifndef _ARMDECK_MENU_PORT_H_
#define _ARMDECK_MENU_PORT_H_

#include <stdint.h>

/* Frame batch: wraps one repaint in video_batch_begin()/end(). */
void UiPortFrameBegin(void);
void UiPortFrameEnd(void);

/* Line-box height / ascent for a requested core font size.  The port maps the
 * core's 30/36/42 to the two bitmap sizes it actually ships (28/20). */
int UiPortLineHeight(int px);
int UiPortAscent(int px);

/* Advance of one code point at the mapped size (for wrapping / clipping). */
int UiPortAdvance(unsigned int cp, int px);

/* The two shipped sizes, so the renderer can ask for "small" text without
 * duplicating the mapping above. */
#define BM_PORT_PX_BIG   28
#define BM_PORT_PX_SMALL 20

/* Graphical boot menu renderer (platform/mt6785/armdeck_gui.c).
 * Item text/visibility stay in boot_mode_menu.c; pass NULL for hidden slots. */
void bm_menu_gui_draw(const char *title, const char *subtitle,
                      const char *status, const char *footer,
                      const char *footer_right, int sel,
                      const char *const *labels, const char *const *titles,
                      const char *const *bodies,
                      const char *const *values,
                      const unsigned char *enabled, const uint32_t *colors,
                      const char *const *info_labels,
                      const char *const *info_values,
                      int info_count, int count);

/* 丢弃上一帧缓存：整页重画（其它页面覆盖过菜单时调用）。 */
void bm_menu_gui_invalidate(void);

/* SD 子菜单上次选中的引导项；从没选过时返回 "未配置"。 */
const char *bm_sd_selected_label(void);

/* 逐字格带底色画字（擦旧文字用，不整片清屏）。 */
void UiPortDrawTextBg(int x, int ytop, int px, uint32_t fg, uint32_t bg,
                      const char *str);

/* 启动进度页（加载文字 + 进度条）。 */
void bm_menu_gui_progress(const char *title, const char *subtitle,
                          const char *status, const char *footer,
                          const char *loading, int percent);

/* 消息页（扫描/启动失败等提示）。 */
void bm_menu_gui_message(const char *title, const char *subtitle,
                         const char *status, const char *message,
                         const char *footer);

/* 可滚动消息页：first = 起始视觉行；超出时右侧画滚动条。 */
void bm_menu_gui_message_scroll(const char *title, const char *subtitle,
                                const char *status, const char *message,
                                int first, int full_redraw, const char *footer,
                                int *out_total, int *out_visible);

/* 带说明卡的选择页。 */
void bm_menu_gui_pick2(const char *title, const char *subtitle,
                       const char *status, const char *footer,
                       const char *note,
                       const char *const *labels, const char *const *bodies,
                       int count, int sel);

/* Picker / Recovery 风格的整页下拉选择页（只做 UI，不执行选择动作）。 */
void bm_menu_gui_dropdown(const char *title, const char *subtitle,
                          const char *status, const char *footer,
                          const char *selector_label, const char *selected,
                          const char *desc, const char *const *labels,
                          int count, int sel, int expanded);
void bm_menu_gui_dropdown_invalidate(void);

/* 主菜单行内下拉浮层（启动选项 UI 预览）。 */
void bm_menu_gui_inline_popup(const char *const *labels, int count, int sel,
                              int redraw_all);
void bm_menu_gui_inline_popup_invalidate(void);

/* 居中提示卡（fastboot / USB 传输），不清屏。 */
void bm_menu_gui_overlay(const char *title, const char *body);

/* 说明卡自动滚动一步（每 0.5s 一次）。 */
void bm_menu_gui_desc_scroll(void);

/* 进入选择页前调用：丢弃上一页缓存。 */
void bm_menu_gui_pick_invalidate(void);

/* 通用选择页：一列可选标签 + 底部说明。 */
void bm_menu_gui_pick(const char *title, const char *subtitle,
                      const char *footer, const char *note,
                      const char *const *labels, int count, int sel);

#endif /* _ARMDECK_MENU_PORT_H_ */
