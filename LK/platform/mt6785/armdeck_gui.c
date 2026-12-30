/*
 * LK 侧的菜单渲染入口：只做数据搬运，绘制全部在共享层
 * （lib/armdeck_menu/src/ui_render.c，通过 ui_port.h 出像素）。
 */
#include <armdeck_menu_port.h>
#include <ui_render.h>

void
bm_menu_gui_draw (const char *title, const char *subtitle, const char *status,
                  const char *footer, const char *footer_right, int sel,
                  const char *const *labels,
                  const char *const *titles, const char *const *bodies,
                  const char *const *values,
                  const unsigned char *enabled, const uint32_t *colors,
                  const char *const *info_labels,
                  const char *const *info_values, int info_count, int count)
{
  UiRenderMenuEx (title, subtitle, status, footer, footer_right, sel, labels,
                  titles, bodies, values, enabled, colors, info_labels,
                  info_values, info_count, count);
}

void
bm_menu_gui_invalidate (void)
{
  UiRenderInvalidate ();
  UiRenderInlinePopupInvalidate ();
}

void
bm_menu_gui_pick (const char *title, const char *subtitle, const char *footer,
                  const char *note, const char *const *labels, int count,
                  int sel)
{
  UiRenderPick (title, subtitle, footer, note, labels, count, sel);
}

void
bm_menu_gui_progress (const char *title, const char *subtitle,
                      const char *status, const char *footer,
                      const char *loading, int percent)
{
  UiRenderProgress (title, subtitle, status, footer, loading, percent);
}

void
bm_menu_gui_message (const char *title, const char *subtitle,
                     const char *status, const char *message,
                     const char *footer)
{
  UiRenderMessage (title, subtitle, status, message, footer);
}

void
bm_menu_gui_message_scroll (const char *title, const char *subtitle,
                            const char *status, const char *message,
                            int first, int full_redraw, const char *footer,
                            int *out_total, int *out_visible)
{
  UiRenderMessageScroll (title, subtitle, status, message, first, full_redraw,
                         footer, out_total, out_visible);
}

void
bm_menu_gui_pick2 (const char *title, const char *subtitle, const char *status,
                   const char *footer, const char *note,
                   const char *const *labels,
                   const char *const *bodies, int count, int sel)
{
  UiRenderPick2 (title, subtitle, status, footer, note, labels, bodies, count,
                 sel);
}

void
bm_menu_gui_pick_invalidate (void)
{
  UiRenderPickInvalidate ();
}

void
bm_menu_gui_dropdown (const char *title, const char *subtitle,
                      const char *status, const char *footer,
                      const char *selector_label, const char *selected,
                      const char *desc, const char *const *labels, int count,
                      int sel, int expanded)
{
  UiRenderDropdown (title, subtitle, status, footer, selector_label, selected,
                    desc, labels, count, sel, expanded);
}

void
bm_menu_gui_dropdown_invalidate (void)
{
  UiRenderDropdownInvalidate ();
}

void
bm_menu_gui_inline_popup (const char *const *labels, int count, int sel,
                          int redraw_all)
{
  UiRenderInlinePopup (labels, count, sel, redraw_all);
}

void
bm_menu_gui_inline_popup_invalidate (void)
{
  UiRenderInlinePopupInvalidate ();
}

void
bm_menu_gui_desc_scroll (void)
{
  UiRenderDescScrollStep ();
}

void
bm_menu_gui_overlay (const char *title, const char *body)
{
  UiRenderOverlay (title, body);
}
