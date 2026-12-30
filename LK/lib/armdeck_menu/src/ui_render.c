/*
 * Armdeck 共享菜单渲染层（ABL / LK 共用）。
 *
 * 布局全部来自共享核心（lib/armdeck_menu）：
 *   UiLayoutCompute / UiRowsCollect / UiWindowClamp / UiScrollBarGeom
 * 像素全部通过 UiPort*（armdeck_menu_port.c）落到 framebuffer。
 *
 * 重绘策略：整页只在第一次绘制（或内容/尺寸变化）时画；换项只重画
 * 两条行带 + 说明卡正文 + 滚动条，避免整屏刷新造成的闪。
 * 所有绘制都包在 UiPortFrameBegin/End 里，一帧只提交一次。
 */
#include <string.h>

#include "ui_render.h"
#include <ui_core.h>
#include <ui_page.h>
#include <ui_port.h>
#include <ui_spec.h>

#define G_MAX_ROWS 64
#define G_MAX_INFO 7

/* ---- 基础绘制 ----------------------------------------------------------- */

static void
g_rect (uint32_t color, int x, int y, int w, int h)
{
  if (w <= 0 || h <= 0)
    return;
  UiPortFillRect (x, y, w, h, color);
}

static int
g_isqrt (int n)
{
  int r = 0;

  if (n <= 0)
    return 0;
  while ((r + 1) * (r + 1) <= n)
    r++;
  return r;
}

static void
g_round_rect (uint32_t color, int x, int y, int w, int h, int r)
{
  int i;

  if (w <= 0 || h <= 0)
    return;
  if (r > w / 2)
    r = w / 2;
  if (r > h / 2)
    r = h / 2;
  if (r <= 0) {
    g_rect (color, x, y, w, h);
    return;
  }
  g_rect (color, x, y + r, w, h - 2 * r);
  for (i = 0; i < r; i++) {
    int dy    = r - i;
    int inset = r - g_isqrt (r * r - dy * dy);

    g_rect (color, x + inset, y + i, w - 2 * inset, 1);
    g_rect (color, x + inset, y + h - 1 - i, w - 2 * inset, 1);
  }
}

static uint32_t
g_lerp (uint32_t a, uint32_t b, int t, int n)
{
  uint32_t out = 0;
  int      i;

  for (i = 0; i < 3; i++) {
    int sh = i * 8;
    int ca = (int)((a >> sh) & 0xff);
    int cb = (int)((b >> sh) & 0xff);

    out |= (uint32_t)(ca + (cb - ca) * t / n) << sh;
  }
  return out | 0xFF000000u;
}

static void
g_vgradient (uint32_t top, uint32_t bottom, int x, int y, int w, int h,
             int bands)
{
  int i;
  int band_h;
  int drawn = 0;

  if (w <= 0 || h <= 0)
    return;
  if (bands < 1)
    bands = 1;
  band_h = h / bands;
  if (band_h < 1)
    band_h = 1;

  for (i = 0; i < bands; i++) {
    int bh = (i == bands - 1) ? h - drawn : band_h;

    g_rect (g_lerp (top, bottom, i, (bands > 1) ? (bands - 1) : 1), x,
            y + drawn, w, bh);
    drawn += bh;
    if (drawn >= h)
      break;
  }
}

static void
g_round_rect_grad (uint32_t top, uint32_t bottom, int x, int y, int w, int h,
                   int r)
{
  int i;

  if (w <= 0 || h <= 0)
    return;
  if (r > w / 2)
    r = w / 2;
  if (r > h / 2)
    r = h / 2;

  for (i = 0; i < h; i++) {
    int      inset = 0;
    uint32_t c     = g_lerp (top, bottom, i, (h > 1) ? (h - 1) : 1);

    if (r > 0) {
      int dy = 0;

      if (i < r)
        dy = r - i;
      else if (i >= h - r)
        dy = i - (h - 1 - r);
      if (dy)
        inset = r - g_isqrt (r * r - dy * dy);
    }
    g_rect (c, x + inset, y + i, w - 2 * inset, 1);
  }
}

static void
g_card (int x, int y, int w, int h, int r)
{
  g_round_rect (UI_EDGE, x, y, w, h, r);
  g_round_rect (UI_PANEL, x + 1, y + 1, w - 2, h - 2,
                (r > 1) ? (r - 1) : 0);
}

/* 列表右侧为滚动条预留的内边距（与 ABL 保持一致）。 */
static int
g_row_right_pad (const UI_LAYOUT *L)
{
  int pad = L->text_pad * 3 / 4;

  return (pad > 18) ? pad : 18;
}

static int
g_round_inset (int radius, int row, int h)
{
  int dy;

  if (radius <= 0)
    return 0;
  if (row < radius) {
    dy = radius - row;
    return radius - g_isqrt (radius * radius - dy * dy);
  }
  if (row >= h - radius) {
    dy = row - (h - 1 - radius);
    return radius - g_isqrt (radius * radius - dy * dy);
  }
  return 0;
}

/* 只画圆角边框环，避免整行短暂铺成聚焦色。 */
static void
g_round_rect_outline (uint32_t color, int x, int y, int w, int h, int r,
                      int t)
{
  int i;
  int inner_h;
  int inner_r;

  if (w <= 0 || h <= 0)
    return;
  if (r > w / 2)
    r = w / 2;
  if (r > h / 2)
    r = h / 2;
  if (t <= 0 || w <= 2 * t || h <= 2 * t) {
    g_round_rect (color, x, y, w, h, r);
    return;
  }
  inner_h = h - 2 * t;
  inner_r = (r > t) ? (r - t) : 0;

  for (i = 0; i < h; i++) {
    int oi = g_round_inset (r, i, h);
    int l  = x + oi;
    int rt = x + w - oi;

    if (l >= rt)
      continue;
    if (i >= t && i < h - t && inner_h > 0) {
      int ii = t + g_round_inset (inner_r, i - t, inner_h);
      int il = x + ii;
      int ir = x + w - ii;

      if (il > l)
        g_rect (color, l, y + i, il - l, 1);
      if (ir < rt)
        g_rect (color, ir, y + i, rt - ir, 1);
    } else {
      g_rect (color, l, y + i, rt - l, 1);
    }
  }
}

/* Picker / Recovery 风格行卡片：先铺底色，再描边框环（避免切换时整行闪聚焦色）。 */
static void
g_row_card (int x, int y, int w, int h, int r, int selected)
{
  if (selected) {
    g_round_rect (UI_ELEV, x, y, w, h, r);
    g_round_rect_outline (UI_FOCUS, x, y, w, h, r, 2);
  } else {
    g_round_rect (UI_CARD, x, y, w, h, r);
    g_round_rect_outline (UI_EDGE, x, y, w, h, r, 1);
  }
}

/* ---- 文本 --------------------------------------------------------------- */

static int
g_utf8 (const char **pp, unsigned int *cp)
{
  const unsigned char *p = (const unsigned char *)*pp;
  unsigned int         c = p[0];
  unsigned int         v;
  int                  n;
  int                  i;

  if (c < 0x80) {
    *cp = c;
    *pp += 1;
    return 1;
  } else if ((c & 0xE0) == 0xC0) {
    n = 1;
    v = c & 0x1F;
  } else if ((c & 0xF0) == 0xE0) {
    n = 2;
    v = c & 0x0F;
  } else if ((c & 0xF8) == 0xF0) {
    n = 3;
    v = c & 0x07;
  } else {
    *cp = 0xFFFD;
    *pp += 1;
    return 1;
  }
  for (i = 1; i <= n; i++) {
    if ((p[i] & 0xC0) != 0x80) {
      *cp = 0xFFFD;
      *pp += 1;
      return 1;
    }
    v = (v << 6) | (p[i] & 0x3F);
  }
  *cp = v;
  *pp += n + 1;
  return n + 1;
}

static void
g_text (int x, int ytop, int px, uint32_t fg, const char *s)
{
  if (s)
    UiPortDrawText (x, ytop, px, fg, s);
}

static void
g_text_v (int x, int top, int h, int px, uint32_t fg, const char *s)
{
  if (s)
    UiPortDrawText (x, top + (h - UiPortLineHeight (px)) / 2, px, fg, s);
}

static void
g_text_right (int x_right, int ytop, int px, uint32_t fg, const char *s)
{
  if (s)
    UiPortDrawText (x_right - (int)UiPortTextWidth (s, px), ytop, px, fg, s);
}

static void
g_clip (const char *s, int px, int max_w, char *out, int out_len)
{
  const char *p = s;
  int         w = 0;
  int         n = 0;

  if (!s || out_len <= 0) {
    if (out_len > 0)
      out[0] = '\0';
    return;
  }
  s = UiPortTranslate (s);
  p = s;
  while (*p) {
    const char  *start = p;
    unsigned int cp;
    int          nb  = g_utf8 (&p, &cp);
    int          adv = UiPortAdvance (cp, px);

    if (w + adv > max_w || n + nb >= out_len - 4)
      break;
    memcpy (out + n, start, (size_t)nb);
    n += nb;
    w += adv;
  }
  if (*p) {
    memcpy (out + n, "...", 3);
    n += 3;
  }
  out[n] = '\0';
}

static void
g_paragraph (int x, int ytop, int px, uint32_t fg, int max_w, int max_lines,
             const char *s)
{
  char line[192];
  int  n = 0;
  int  w = 0;
  int  y = ytop;
  int  lines = 0;
  int  gap = 6;

  if (!s)
    return;

  s = UiPortTranslate (s);

  for (;;) {
    if (!*s || *s == '\n') {
      if (*s == '\n')
        s++;
    } else {
      const char  *start = s;
      unsigned int cp;
      int          nb  = g_utf8 (&s, &cp);
      int          adv = UiPortAdvance (cp, px);

      if ((n && (w + adv > max_w)) || (n + nb >= (int)sizeof (line) - 1)) {
        s = start;
      } else {
        memcpy (line + n, start, (size_t)nb);
        n += nb;
        w += adv;
        continue;
      }
    }

    line[n] = '\0';
    if (max_lines > 0 && lines >= max_lines)
      return;
    g_text (x, y, px, fg, line);
    y += UiPortLineHeight (px) + gap;
    lines++;
    n = 0;
    w = 0;
    if (!*s)
      break;
  }
}

/*
 * 与 g_paragraph() 相同的换行规则，只数行数不绘制。
 * 两处逻辑必须保持一致，否则分页会算错。
 */
static int
g_measure_paragraph (const char *s, int px, int max_w)
{
  int n = 0;
  int w = 0;
  int lines = 0;

  if (!s)
    return 0;

  s = UiPortTranslate (s);

  for (;;) {
    if (!*s || *s == '\n') {
      if (*s == '\n')
        s++;
    } else {
      const char  *start = s;
      unsigned int cp;
      int          nb  = g_utf8 (&s, &cp);
      int          adv = UiPortAdvance (cp, px);

      /* 与 g_paragraph() 的 line[192] 上限一致 */
      if ((n && (w + adv > max_w)) || (n + nb >= 191)) {
        s = start;
      } else {
        n += nb;
        w += adv;
        continue;
      }
    }

    lines++;
    n = 0;
    w = 0;
    if (!*s)
      break;
  }
  return lines;
}

/* 消息页正文卡：用满标题栏和页脚之间的高度，并算出一页能放多少行。 */
static int
g_message_geometry (UI_LAYOUT *L, int sub_lines, int *card_h, int *max_w,
                    int *cap)
{
  int w = 0;
  int h = 0;
  int top;
  int bottom;
  int lh;
  int gap = 6;

  UiPortGetScreen (&w, &h);
  UiLayoutCompute (w, h, UI_PX_TITLE, sub_lines, 0, 0, L);
  if (!L->valid)
    return 0;

  top = L->list_y;
  bottom = L->h - L->ftr_h - L->bottom_gap;
  if (bottom <= top)
    bottom = top + L->list_h;

  if (card_h)
    *card_h = bottom - top;
  if (max_w)
    *max_w = L->w - 2 * L->margin - 2 * L->text_pad;
  if (cap) {
    lh = UiPortLineHeight (UI_PX_BODY);
    if (lh <= 0)
      lh = UI_PX_BODY;
    *cap = (bottom - top - 2 * L->text_pad + gap) / (lh + gap);
    if (*cap < 1)
      *cap = 1;
  }
  return 1;
}

/* ---- 页面骨架 ----------------------------------------------------------- */

static void
g_header (const UI_LAYOUT *L, const char *title, const char *subtitle,
          const char *status)
{
  char clipped[128];
  int  max_w;
  int  tw;
  int  x;
  int  text_bottom;
  int  under_w;
  int  under_h;
  int  under_y;

  g_vgradient (UI_HDR_TOP, UI_HDR_BOT, 0, 0, L->w, L->hdr_h, UI_HDR_BANDS);

  max_w = L->w - 2 * L->margin;
  if (status) {
    int sw = (int)UiPortTextWidth (status, UI_PX_BODY);
    if (max_w > 2 * sw + 8 * L->body_px)
      max_w -= 2 * sw;
  }
  if (max_w < 8 * L->body_px)
    max_w = 8 * L->body_px;

  g_clip (title ? title : "ARMDECK", L->title_px, max_w, clipped,
          sizeof (clipped));
  tw = (int)UiPortTextWidth (clipped, L->title_px);
  x  = (L->w - tw) / 2;
  if (x < L->margin)
    x = L->margin;
  g_text (x, L->title_y, L->title_px, UI_TEXT, clipped);
  text_bottom = L->title_y + L->title_px;

  if (subtitle && subtitle[0]) {
    g_clip (subtitle, UI_PX_BODY, L->w - 2 * L->margin, clipped,
            sizeof (clipped));
    tw = (int)UiPortTextWidth (clipped, UI_PX_BODY);
    x  = (L->w - tw) / 2;
    if (x < L->margin)
      x = L->margin;
    g_text (x, L->sub_y, UI_PX_BODY, UI_MUTED, clipped);
    text_bottom = L->sub_y + UI_PX_BODY;
  }

  under_w = L->title_px * 2;
  if (under_w < 48)
    under_w = 48;
  if (under_w > L->w - 2 * L->margin)
    under_w = L->w - 2 * L->margin;
  under_h = L->title_px / 8;
  if (under_h < 4)
    under_h = 4;
  under_y = text_bottom + 3;
  if (under_y > L->hdr_h - under_h - 1)
    under_y = L->hdr_h - under_h - 1;
  if (under_y < 0)
    under_y = 0;
  g_round_rect (UI_ACCENT, (L->w - under_w) / 2, under_y, under_w, under_h,
                under_h / 2);

  if (status)
    g_text_right (L->w - L->margin, L->status_y, UI_PX_BODY, UI_CYAN, status);
}

static void
g_footer (const UI_LAYOUT *L, const char *footer, const char *footer_right)
{
  int top = L->h - L->ftr_h;

  g_rect (UI_FTR, 0, top, L->w, L->ftr_h);
  g_rect (UI_EDGE, 0, top, L->w, 1);
  if (footer)
    g_text_v (L->margin, top, L->ftr_h, UI_PX_BODY, UI_MUTED, footer);
  if (footer_right) {
    int ty = top + (L->ftr_h - UiPortLineHeight (UI_PX_BODY)) / 2;

    g_text_right (L->w - L->margin, ty, UI_PX_BODY, UI_MUTED, footer_right);
  }
}

/* 上下小三角（值框右侧的选择箭头） */
static void
g_tri (uint32_t color, int x, int y, int w, int h, int up)
{
  int i;

  for (i = 0; i < h; i++) {
    int row  = up ? i : (h - 1 - i);
    int half = ((w - 1) * row) / ((h > 1) ? (h - 1) : 1) / 2;

    g_rect (color, x + w / 2 - half, y + i, half * 2 + 1, 1);
  }
}

static int                g_val_sel_valid;
static int                g_val_sel_x, g_val_sel_y, g_val_sel_w, g_val_sel_h;
static int                g_menu_lx, g_menu_ly, g_menu_lw, g_menu_lh;

static void
g_row_clear (const UI_LAYOUT *L, int slot)
{
  int y   = L->row_top + slot * L->pitch;
  int gap = L->pitch - L->row_h;

  g_rect (UI_PANEL, L->list_x + 4, y - gap / 2, L->list_w - 8,
          L->row_h + gap);
}

static void
g_row_paint (const UI_LAYOUT *L, const char *label, const char *value,
             int slot, int is_option, int selected, uint32_t accent)
{
  char clipped[128];
  int  y      = L->row_top + slot * L->pitch;
  int  gap    = L->pitch - L->row_h;
  int  marker = (L->row_h / 3 < 16) ? (L->row_h / 3) : 16;
  int  lx;
  int  max_w;
  int  reserved = 0;

  if (marker < 6)
    marker = 6;

  (void)gap;
  {
    int rx = L->list_x + 6;
    int rw = L->list_x + L->list_w - g_row_right_pad (L) - rx;

    g_row_card (rx, y, rw, L->row_h, L->row_radius,
                is_option && selected);
  }

  if (is_option) {
    g_round_rect (accent ? accent : UI_CYAN, L->list_x + L->text_pad,
                  y + (L->row_h - marker) / 2, marker, marker,
                  (marker >= 4) ? marker / 4 : 0);
    lx = L->list_x + L->text_pad + marker + L->text_pad / 2;
  } else {
    lx = L->list_x + L->text_pad;
  }

  /* 右侧行内下拉选择框（样式对齐设置页的 Enter 下拉框）。 */
  if (value && value[0]) {
    char vclip[64];
    int  right = L->list_x + L->list_w - g_row_right_pad (L) -
                 L->text_pad / 2;
    int  box_w = (L->list_w * 30) / 100;
    int  box_h = L->row_h * 72 / 100;
    int  chev_w = 12;
    int  chev_h = 7;
    int  bx;
    int  by;
    int  tx;
    int  tw;

    if (box_w < 200)
      box_w = 200;
    if (box_w > L->list_w / 2)
      box_w = L->list_w / 2;
    if (box_h < 50)
      box_h = 50;
    if (box_h > 68)
      box_h = 68;
    bx = right - box_w;
    by = y + (L->row_h - box_h) / 2;
    g_round_rect (UI_PANEL, bx, by, box_w, box_h, 8);
    g_round_rect_outline (UI_EDGE, bx, by, box_w, box_h, 8, 1);
    tx = bx + 10;
    tw = box_w - 20 - chev_w - 6;
    if (tw < 32)
      tw = 32;
    g_clip (value, UI_PX_LIST, tw, vclip, sizeof (vclip));
    if (vclip[0])
      g_text_v (tx, by, box_h, UI_PX_LIST, UI_TEXT, vclip);
    g_tri (UI_MUTED, bx + box_w - 10 - chev_w,
           by + (box_h - chev_h) / 2, chev_w, chev_h, 0);
    reserved = box_w + L->text_pad;
    if (selected) {
      g_val_sel_valid = 1;
      g_val_sel_x = bx;
      g_val_sel_y = by;
      g_val_sel_w = box_w;
      g_val_sel_h = box_h;
    }
  }

  max_w = L->list_x + L->list_w - g_row_right_pad (L) -
          L->text_pad / 2 - reserved - lx;
  if (max_w < 0)
    max_w = 0;
  g_clip (label, L->list_px, max_w, clipped, sizeof (clipped));
  g_text_v (lx, y, L->row_h, L->list_px, UI_TEXT, clipped);
}

static void
g_scrollbar (const UI_LAYOUT *L, int first, int visible, int total)
{
  UI_SCROLLBAR sb;

  if (!UiScrollBarGeom (L, first, visible, total, &sb) || !sb.valid)
    return;
  g_rect (UI_EDGE, sb.x, sb.y, sb.w, sb.h);
  g_round_rect (UI_CYAN, sb.x, sb.thumb_y, sb.w, sb.thumb_h,
                (sb.w > 4) ? sb.w / 2 : 2);
}

/* ---- 说明卡 ------------------------------------------------------------- */

static void
g_desc_frame (const UI_LAYOUT *L)
{
  int x;
  int w;

  if (L->desc_w <= 0 || L->desc_h <= 0)
    return;
  x = L->desc_x + L->text_pad;
  w = L->desc_w - 2 * L->text_pad;

  g_card (L->desc_x, L->desc_y, L->desc_w, L->desc_h, L->radius);
  g_text (x, L->desc_y + L->head_y, UI_PX_BODY, UI_CYAN, "说明");
  g_rect (UI_EDGE, x, L->desc_y + L->sep_y, w, 2);
}

/* 取一行（按宽度换行）。返回 1 = 有内容，0 = 结束。 */
static int
g_wrap_line (const char *s, int px, int max_w, char *out, int out_len,
             const char **next)
{
  int n = 0;
  int w = 0;

  if (!s || !*s)
    return 0;

  for (;;) {
    const char  *start = s;
    unsigned int cp;
    int          nb;
    int          adv;

    if (!*s || *s == '\n') {
      if (*s == '\n')
        s++;
      break;
    }
    nb  = g_utf8 (&s, &cp);
    adv = UiPortAdvance (cp, px);
    if ((n && (w + adv > max_w)) || (n + nb >= out_len - 1)) {
      s = start;
      break;
    }
    memcpy (out + n, start, (size_t)nb);
    n += nb;
    w += adv;
  }
  out[n] = '\0';
  if (next)
    *next = s;
  return 1;
}

/* 说明卡正文：逐行"先清这一行再写"，避免整片卡闪。
 * 支持自动滚动：每 0.5s 下移一行，到底回顶部。 */
#define DESC_MAX_LINES 24
static char g_desc_lines_buf[DESC_MAX_LINES][192];
static int  g_desc_lines;	/* 正文总行数 */
static int  g_desc_cap;		/* 可见行数 */
static int  g_desc_scroll;	/* 当前首行 */

static int
desc_wrap_all (const char *body, int px, int max_w)
{
  const char *p;
  int         n = 0;

  body = UiPortTranslate (body);
  p = body ? body : "";

  while (n < DESC_MAX_LINES &&
         g_wrap_line (p, px, max_w, g_desc_lines_buf[n],
                      sizeof (g_desc_lines_buf[n]), &p))
    n++;
  return n;
}

static void
g_desc_body (const UI_LAYOUT *L, const char *body, const char *footer)
{
  char clipped[128];
  int  x      = L->desc_x + L->text_pad;
  int  w      = L->desc_w - 2 * L->text_pad;
  int  top    = L->desc_y + L->body_top;
  int  bottom = L->desc_y + L->desc_h - L->desc_foot_h;
  int  lh     = UiPortLineHeight (UI_PX_BODY);
  int  step   = lh + 6;
  int  i;

  if (L->desc_w <= 0 || L->desc_h <= 0)
    return;

  g_desc_cap   = (bottom - top) / step;
  if (g_desc_cap < 1)
    g_desc_cap = 1;
  g_desc_lines = desc_wrap_all (body, UI_PX_BODY, w);

  if (g_desc_scroll > g_desc_lines - g_desc_cap)
    g_desc_scroll = 0;
  if (g_desc_scroll < 0)
    g_desc_scroll = 0;

  for (i = 0; i < g_desc_cap; i++) {
    int y = top + i * step;

    g_rect (UI_PANEL, x - 6, y - 3, w + 12, step);
    if (g_desc_scroll + i < g_desc_lines)
      g_text (x, y, UI_PX_BODY, UI_TEXT,
              g_desc_lines_buf[g_desc_scroll + i]);
  }

  /* 底栏：小区域，一次清 + 写；整体上移 6px，避免贴住卡片下边框 */
  {
    int fb = bottom - 6;

    g_rect (UI_PANEL, x - 6, fb, w + 12, L->desc_foot_h);
    g_rect (UI_EDGE, x, fb, w, 2);
    if (footer) {
      g_clip (footer, UI_PX_BODY, w, clipped, sizeof (clipped));
      g_text_v (x, fb + 2, L->desc_foot_h - 6, UI_PX_BODY, UI_MUTED,
                clipped);
    }
  }
}

/* ---- 设备信息卡 --------------------------------------------------------- */

static void
g_info_card (const UI_LAYOUT *L, const char *const *labels,
             const char *const *values, int count)
{
  char clipped[64];
  int  x;
  int  w;
  int  label_w;
  int  i;

  if (L->info_w <= 0 || L->info_h <= 0)
    return;

  g_card (L->info_x, L->info_y, L->info_w, L->info_h, L->radius);
  x = L->info_x + L->text_pad;
  w = L->info_w - 2 * L->text_pad;
  g_text (x, L->info_y + L->head_y, UI_PX_BODY, UI_CYAN, "设备信息");
  g_rect (UI_EDGE, x, L->info_y + L->sep_y, w, 2);

  label_w = 0;
  for (i = 0; i < count && i < G_MAX_INFO; i++) {
    int tw = labels[i] ? (int)UiPortTextWidth (labels[i], UI_PX_BODY) : 0;

    if (tw > label_w)
      label_w = tw;
  }
  label_w += L->text_pad;
  if (label_w > w * 2 / 3)
    label_w = w * 2 / 3;
  for (i = 0; i < count && i < G_MAX_INFO; i++) {
    int y = L->info_y + L->body_top + i * L->info_pitch;

    if (y + UiPortLineHeight (UI_PX_BODY) > L->info_y + L->info_h - 6)
      break;
    if (labels[i])
      g_text (x, y, UI_PX_BODY, UI_MUTED, labels[i]);
    g_clip (values[i] ? values[i] : "-", UI_PX_BODY, w - label_w, clipped,
            sizeof (clipped));
    g_text (x + label_w, y, UI_PX_BODY, UI_TEXT, clipped);
  }
}

/* ---- 主菜单：整页 / 局部 ------------------------------------------------- */

static int                g_have;
static int                g_count;
static int                g_sel;
static int                g_info_n;
static int                g_sel_src;
static int                g_first;
static const char        *g_labels[G_MAX_ROWS];
static const char        *g_titles[G_MAX_ROWS];
static const char        *g_bodies[G_MAX_ROWS];
static unsigned char      g_enabled[G_MAX_ROWS];
static uint32_t           g_colors[G_MAX_ROWS];
static char               g_values[G_MAX_ROWS][48];
static char               g_title[64];
static char               g_subtitle[64];
static char               g_status_txt[64];
static char               g_footer_txt[128];
static char               g_footer_right[128];
static char               g_info_l[G_MAX_INFO][24];
static char               g_info_v[G_MAX_INFO][48];

static int
g_same_str (const char *a, const char *b)
{
  return strncmp (a ? a : "", b ? b : "", 63) == 0;
}

static int
g_same_rows (const char *const *labels, const char *const *titles,
             const char *const *bodies, const char *const *values,
             const unsigned char *enabled, const uint32_t *colors, int n)
{
  int i;

  if (n != g_count)
    return 0;
  for (i = 0; i < n; i++) {
    if (labels[i] != g_labels[i] || titles[i] != g_titles[i] ||
        bodies[i] != g_bodies[i] ||
        !g_same_str (values ? values[i] : "", g_values[i]) ||
        (unsigned char)(enabled ? enabled[i] : 1) != g_enabled[i] ||
        (colors ? colors[i] : UI_CYAN) != g_colors[i])
      return 0;
  }
  return 1;
}

static int
g_same_info (const char *const *labels, const char *const *values, int n)
{
  int i;

  if (n != g_info_n)
    return 0;
  for (i = 0; i < n; i++) {
    if (!g_same_str(labels[i], g_info_l[i]) ||
        !g_same_str(values[i], g_info_v[i]))
      return 0;
  }
  return 1;
}

static void
g_cache_info (const char *const *labels, const char *const *values, int n)
{
  int i;

  /* 存完整字符串：比较用的必须和入参一致，截断会导致永远"不相等"→整屏重画 */
  for (i = 0; i < n && i < G_MAX_INFO; i++) {
    strncpy (g_info_l[i], labels[i] ? labels[i] : "", sizeof (g_info_l[i]) - 1);
    g_info_l[i][sizeof (g_info_l[i]) - 1] = '\0';
    strncpy (g_info_v[i], values[i] ? values[i] : "", sizeof (g_info_v[i]) - 1);
    g_info_v[i][sizeof (g_info_v[i]) - 1] = '\0';
  }
  g_info_n = n;
}

/* ---- 对外入口 ----------------------------------------------------------- */

void
UiRenderMenuEx (const char *title, const char *subtitle, const char *status,
                const char *footer, const char *footer_right, int sel,
                const char *const *labels, const char *const *titles,
                const char *const *bodies, const char *const *values,
                const unsigned char *enabled, const uint32_t *colors,
                const char *const *info_labels,
                const char *const *info_values, int info_count, int count)
{
  UI_PAGE     page;
  UI_ROW      rows[G_MAX_ROWS];
  UI_LAYOUT   L;
  UI_ROWS     R;
  int         w = 0;
  int         h = 0;
  int         n = 0;
  int         oi = 0;
  int         osel = 0;
  int         first;
  int         partial = 0;
  int         i;
  const char *row_values[G_MAX_ROWS];

  if (!labels || count <= 0)
    return;
  if (count > G_MAX_ROWS)
    count = G_MAX_ROWS;
  if (info_count > G_MAX_INFO)
    info_count = G_MAX_INFO;
  if (info_count < 0)
    info_count = 0;

  UiPortGetScreen (&w, &h);
  if (w <= 0 || h <= 0)
    return;

  for (i = 0; i < count; i++) {
    int on;

    if (!labels[i])
      continue;
    on = enabled ? enabled[i] : 1;

    rows[n].label = labels[i];
    rows[n].desc  = bodies ? bodies[i] : 0;
    row_values[n] = values ? values[i] : 0;
    rows[n].color = colors ? colors[i] : UI_CYAN;
    rows[n].kind  = on ? UI_ROW_OPTION : UI_ROW_TEXT;
    if (on) {
      if (i == sel)
        osel = oi;
      oi++;
    }
    n++;
  }
  if (n == 0)
    return;

  memset (&page, 0, sizeof (page));
  page.title      = title;
  page.subtitle   = subtitle;
  page.rows       = rows;
  page.row_count  = n;
  page.sel        = osel;
  page.title_px   = UI_PX_TITLE;

  UiLayoutCompute (w, h, UI_PX_TITLE, subtitle ? 1 : 0, n, info_count > 0, &L);
  if (!L.valid)
    return;
  UiRowsCollect (&page, &R);
  g_menu_lx = L.list_x;
  g_menu_ly = L.list_y;
  g_menu_lw = L.list_w;
  g_menu_lh = L.list_h;
  first = UiWindowClamp (0, L.visible, R.display_count,
                         UiRowsOptionToDisplayRow (&R, osel));

  if (g_have && g_same_str (title, g_title) &&
      g_same_str (subtitle, g_subtitle) && g_same_str (status, g_status_txt) &&
      g_same_str (footer, g_footer_txt) &&
      g_same_str (footer_right, g_footer_right) &&
      g_first == first && g_same_info (info_labels, info_values, info_count) &&
      g_same_rows (labels, titles, bodies, values, enabled, colors, n))
    partial = 1;

  UiPortFlipRequest (!partial);
  UiPortFrameBegin ();

  if (partial) {
    if (osel != g_sel) {
      g_val_sel_valid = 0;
      g_desc_scroll = 0;
      int old_slot = (g_sel >= 0) ? UiRowsOptionToDisplayRow (&R, g_sel) - first
                                  : -1;
      /* osel 是"可选项序号"，显示行号要经过映射（中间有不可选行） */
      int new_slot = (osel >= 0)
                         ? UiRowsOptionToDisplayRow (&R, osel) - first
                         : -1;

      /* 先把两条行带都清掉，再分别画：避免相邻行带互相覆盖留残影 */
      if (old_slot >= 0 && old_slot < L.visible)
        g_row_clear (&L, old_slot);
      if (new_slot >= 0 && new_slot < L.visible && new_slot != old_slot)
        g_row_clear (&L, new_slot);
      if (old_slot >= 0 && old_slot < L.visible) {
        int dr = first + old_slot;

        g_row_paint (&L, rows[R.row_menu[dr]].label,
                     row_values[R.row_menu[dr]], old_slot,
                     R.row_option[dr] >= 0, 0, rows[R.row_menu[dr]].color);
      }
      if (new_slot >= 0 && new_slot < L.visible) {
        int dr = first + new_slot;

        g_row_paint (&L, rows[R.row_menu[dr]].label,
                     row_values[R.row_menu[dr]], new_slot,
                     R.row_option[dr] >= 0, 1, rows[R.row_menu[dr]].color);
      }

      g_desc_body (&L, (sel >= 0 && sel < count && bodies) ? bodies[sel] : 0,
                   (sel >= 0 && sel < count && titles) ? titles[sel] : 0);
      g_scrollbar (&L, first, L.visible, R.display_count);
    }
  } else {
    g_val_sel_valid = 0;
    g_rect (UI_BG, 0, 0, L.w, L.h);
    g_header (&L, title, subtitle, status);
    g_footer (&L, footer, footer_right);
    g_card (L.list_x, L.list_y, L.list_w, L.list_h, L.radius);

    for (i = 0; i < L.visible; i++) {
      int dr  = first + i;
      int opt = R.row_option[dr];

      g_row_clear (&L, i);
      g_row_paint (&L, rows[R.row_menu[dr]].label,
                   row_values[R.row_menu[dr]], i, opt >= 0, opt == osel,
                   rows[R.row_menu[dr]].color);
    }

    g_desc_frame (&L);
    g_desc_body (&L, (sel >= 0 && sel < count && bodies) ? bodies[sel] : 0,
                 (sel >= 0 && sel < count && titles) ? titles[sel] : 0);
    if (info_count > 0)
      g_info_card (&L, info_labels, info_values, info_count);
    g_scrollbar (&L, first, L.visible, R.display_count);
  }

  UiPortFrameEnd ();

  /* 缓存这一帧 */
  g_count = n;
  g_sel   = osel;
  g_sel_src = sel;
  g_first = first;
  for (i = 0; i < n; i++) {
    g_labels[i]  = labels[i];
    g_titles[i]  = titles[i];
    g_bodies[i]  = bodies[i];
    g_enabled[i] = (unsigned char)(enabled ? enabled[i] : 1);
    g_colors[i]  = colors ? colors[i] : UI_CYAN;
    g_values[i][0] = '\0';
    if (values && values[i])
      strncpy (g_values[i], values[i], sizeof (g_values[i]) - 1);
  }
  g_title[0] = '\0';
  if (title)
    strncpy (g_title, title, sizeof (g_title) - 1);
  g_subtitle[0] = '\0';
  if (subtitle)
    strncpy (g_subtitle, subtitle, sizeof (g_subtitle) - 1);
  g_status_txt[0] = '\0';
  if (status)
    strncpy (g_status_txt, status, sizeof (g_status_txt) - 1);
  g_footer_txt[0] = '\0';
  if (footer)
    strncpy (g_footer_txt, footer, sizeof (g_footer_txt) - 1);
  g_footer_right[0] = '\0';
  if (footer_right)
    strncpy (g_footer_right, footer_right, sizeof (g_footer_right) - 1);
  g_cache_info (info_labels, info_values, info_count);
  g_have = 1;
}

void
UiRenderMenu (const char *title, const char *subtitle, const char *status,
              const char *footer, const char *footer_right, int sel,
              const char *const *labels, const char *const *titles,
              const char *const *bodies, const unsigned char *enabled,
              const char *const *info_labels, const char *const *info_values,
              int info_count, int count)
{
  UiRenderMenuEx (title, subtitle, status, footer, footer_right, sel, labels,
                  titles, bodies, 0, enabled, 0, info_labels, info_values,
                  info_count, count);
}

void
UiRenderInvalidate (void)
{
  g_have = 0;
}

/* ---- 通用选择页（设定机型等） -------------------------------------------- */

/* ---- 通用选择页（局部重绘，与主菜单同一套策略） ------------------------ */

static int           p_have;
static int           p_sel;
static int           p_count;
static int           p_first;
static char          p_title[64];
static char          p_sub[64];
static char          p_status[64];
static char          p_footer[128];
static char          p_note[128];
static const char   *p_labels[G_MAX_ROWS];
static const char   *p_bodies[G_MAX_ROWS];

static int
p_same_str (const char *a, const char *b)
{
  return strncmp (a ? a : "", b ? b : "", 63) == 0;
}

static int
p_same_labels (const char *const *labels, const char *const *bodies, int count)
{
  int i;

  if (count != p_count)
    return 0;
  for (i = 0; i < count; i++)
    if (labels[i] != p_labels[i] || (bodies ? bodies[i] : 0) != p_bodies[i])
      return 0;
  return 1;
}

static void
p_put_str (char *dst, int len, const char *src)
{
  dst[0] = '\0';
  if (src)
    strncpy (dst, src, len - 1);
}

/* 选择页右侧滚动条；局部重绘行时也必须重画，否则会被行清屏擦掉。 */
static void
p_scrollbar (const UI_LAYOUT *L, int x, int cw, int first, int visible,
             int count)
{
  int track_x;
  int track_y;
  int track_h;
  int thumb_h;
  int thumb_y;

  if (count <= visible)
    return;

  track_x = x + cw - 10;
  track_y = L->list_y + L->list_pad;
  track_h = visible * L->pitch - (L->pitch - L->row_h);
  thumb_h = track_h * visible / count;
  thumb_y = track_y + (track_h - thumb_h) * first / (count - visible);
  if (thumb_h < 12)
    thumb_h = 12;

  g_rect (UI_EDGE, track_x, track_y, 4, track_h);
  g_round_rect (UI_CYAN, track_x, thumb_y, 4, thumb_h, 2);
}

static void
p_row (const UI_LAYOUT *L, int x, int cw, const char *label, int slot,
       int selected)
{
  char clipped[128];
  int  y   = L->list_y + L->list_pad + slot * L->pitch;
  int  gap = L->pitch - L->row_h;
  int  mh  = 14;

  (void)gap;
  {
    int row_w = cw - 6 - g_row_right_pad (L);

    g_rect (UI_PANEL, x + 4, y - (L->pitch - L->row_h) / 2, cw - 8,
            L->row_h + (L->pitch - L->row_h));
    g_row_card (x + 6, y, row_w, L->row_h, L->row_radius, selected);

    g_round_rect (selected ? UI_TEXT : UI_CYAN, x + L->text_pad,
                  y + (L->row_h - mh) / 2, mh, mh, (mh >= 4) ? mh / 4 : 0);
    g_clip (label, UI_PX_LIST,
            row_w - 2 * L->text_pad - mh - L->text_pad / 2, clipped,
            sizeof (clipped));
  }
  g_text_v (x + L->text_pad + mh + L->text_pad / 2, y, L->row_h, UI_PX_LIST,
            UI_TEXT, clipped);
}

void
UiRenderPick2 (const char *title, const char *subtitle, const char *status,
               const char *footer, const char *note, const char *const *labels,
               const char *const *bodies, int count, int sel)
{
  UI_LAYOUT L;
  int       w = 0;
  int       h = 0;
  int       i;
  int       visible;
  int       first;
  int       x;
  int       cw;
  int       full;
  int       redraw = 0;

  if (!labels || count <= 0)
    return;
  if (count > G_MAX_ROWS)
    count = G_MAX_ROWS;

  UiPortGetScreen (&w, &h);
  UiLayoutCompute (w, h, UI_PX_TITLE, subtitle ? 1 : 0, count, 0, &L);
  if (!L.valid)
    return;

  if (bodies) {
    x  = L.list_x;
    cw = L.list_w;
  } else {
    x  = L.margin;
    cw = L.w - 2 * L.margin;
  }
  visible = (L.list_h - 2 * L.list_pad) / L.pitch;
  if (visible < 1)
    visible = 1;
  if (visible > count)
    visible = count;

  if (sel < 0)
    sel = 0;
  if (sel >= count)
    sel = count - 1;
  first = sel - visible / 2;
  if (first < 0)
    first = 0;
  if (first > count - visible)
    first = count - visible;

  full = !p_have || !p_same_str (title, p_title) ||
         !p_same_str (subtitle, p_sub) || !p_same_str (status, p_status) ||
         !p_same_str (footer, p_footer) ||
         !p_same_str (note, p_note) || !p_same_labels (labels, bodies, count) ||
         first != p_first;

  if (!full && sel == p_sel)
    return; /* 没有任何变化：不画、不提交 */

  UiPortFlipRequest (full);
  UiPortFrameBegin ();

  if (!full) {
    /* 只重画旧/新两行（有说明卡时再重画说明正文） */
    int old_slot = (p_sel >= 0) ? p_sel - p_first : -1;
    int new_slot = (sel >= 0) ? sel - first : -1;

    if (old_slot >= 0 && old_slot < visible)
      p_row (&L, x, cw, labels[first + old_slot], old_slot, 0);
    if (new_slot >= 0 && new_slot < visible)
      p_row (&L, x, cw, labels[first + new_slot], new_slot, 1);
    if (bodies)
      g_desc_body (&L, bodies[sel], note);
    p_scrollbar (&L, x, cw, first, visible, count);
  } else {
    g_rect (UI_BG, 0, 0, L.w, L.h);
    g_header (&L, title, subtitle, status);
    g_footer (&L, footer, 0);
    if (bodies) {
      g_card (L.list_x, L.list_y, L.list_w, L.list_h, L.radius);
      for (i = 0; i < visible; i++)
        p_row (&L, L.list_x, L.list_w, labels[first + i], i, first + i == sel);
      g_desc_frame (&L);
      g_desc_body (&L, bodies[sel], note);
    } else {
      g_card (x, L.list_y, cw, L.list_h, L.radius);
      for (i = 0; i < visible; i++)
        p_row (&L, x, cw, labels[first + i], i, first + i == sel);
      if (note) {
        int  ny = L.list_y + L.list_h - L.desc_foot_h;
        char clipped[128];

        g_rect (UI_PANEL, x + L.text_pad - 6, ny, cw - 2 * L.text_pad + 12,
                L.desc_foot_h);
        g_rect (UI_EDGE, x + L.text_pad, ny, cw - 2 * L.text_pad, 2);
        g_clip (note, UI_PX_BODY, cw - 2 * L.text_pad, clipped,
                sizeof (clipped));
        g_text_v (x + L.text_pad, ny + 2, L.desc_foot_h - 2, UI_PX_BODY,
                  UI_MUTED, clipped);
      }
    }
    p_scrollbar (&L, x, cw, first, visible, count);
  }

  UiPortFrameEnd ();

  p_have = 1;
  g_have = 0;	/* 选择页覆盖过主菜单，下次回主菜单整页重画 */
  p_sel  = sel;
  p_count = count;
  p_first = first;
  p_put_str (p_title, sizeof (p_title), title);
  p_put_str (p_sub, sizeof (p_sub), subtitle);
  p_put_str (p_status, sizeof (p_status), status);
  p_put_str (p_footer, sizeof (p_footer), footer);
  p_put_str (p_note, sizeof (p_note), note);
  for (i = 0; i < count; i++)
    p_labels[i] = labels[i];
  for (i = 0; i < count; i++)
    p_bodies[i] = bodies ? bodies[i] : 0;
}

void
UiRenderPickInvalidate (void)
{
  p_have = 0;
}

void
UiRenderPick (const char *title, const char *subtitle, const char *footer,
              const char *note, const char *const *labels, int count, int sel)
{
  UiRenderPick2 (title, subtitle, 0, footer, note, labels, 0, count, sel);
}

/* ---- 消息页 ------------------------------------------------------------- */

/* 从 first 行开始绘制，最多 max_lines 行；返回正文总视觉行数。 */
static int
g_paragraph_scrolled (int x, int ytop, int px, uint32_t fg, int max_w,
                      int max_lines, int first, const char *s)
{
  char line[192];
  int  n = 0;
  int  w = 0;
  int  y = ytop;
  int  lines = 0;
  int  drawn = 0;
  int  gap = 6;

  if (!s)
    return 0;

  s = UiPortTranslate (s);

  for (;;) {
    if (!*s || *s == '\n') {
      if (*s == '\n')
        s++;
    } else {
      const char  *start = s;
      unsigned int cp;
      int          nb  = g_utf8 (&s, &cp);
      int          adv = UiPortAdvance (cp, px);

      if ((n && (w + adv > max_w)) || (n + nb >= (int)sizeof (line) - 1)) {
        s = start;
      } else {
        memcpy (line + n, start, (size_t)nb);
        n += nb;
        w += adv;
        continue;
      }
    }

    line[n] = '\0';
    if ((lines >= first) && (drawn < max_lines)) {
      g_text (x, y, px, fg, line);
      y += UiPortLineHeight (px) + gap;
      drawn++;
    }
    lines++;
    n = 0;
    w = 0;
    if (!*s)
      break;
  }
  return lines;
}

/* 消息页右侧滚动条：只有正文超过可见行数时才画。 */
static void
g_message_scrollbar (const UI_LAYOUT *L, int card_h, int first, int visible,
                     int total)
{
  int bar_w;
  int x;
  int track_y;
  int track_h;
  int thumb_h;
  int thumb_y;
  int max_first;

  if (total <= visible || visible <= 0)
    return;

  bar_w = (L->text_pad / 5 > 4) ? (L->text_pad / 5) : 4;
  x = L->margin + (L->w - 2 * L->margin) -
      ((L->text_pad / 2 > 10) ? (L->text_pad / 2) : 10);
  track_y = L->list_y + L->text_pad;
  track_h = card_h - 2 * L->text_pad;
  if (track_h < 8)
    return;

  thumb_h = track_h * visible / total;
  if (thumb_h < 2 * UI_PX_BODY / 3)
    thumb_h = 2 * UI_PX_BODY / 3;
  if (thumb_h > track_h)
    thumb_h = track_h;

  max_first = total - visible;
  thumb_y = track_y;
  if (max_first > 0)
    thumb_y += (track_h - thumb_h) * first / max_first;

  g_rect (UI_EDGE, x, track_y, bar_w, track_h);
  g_round_rect (UI_CYAN, x, thumb_y, bar_w, thumb_h, bar_w / 2);
}

void
UiRenderMessage (const char *title, const char *subtitle, const char *status,
                 const char *message, const char *footer)
{
  UI_LAYOUT L;
  int       card_h = 0;
  int       max_w = 0;
  int       cap = 0;

  if (!g_message_geometry (&L, subtitle ? 1 : 0, &card_h, &max_w, &cap))
    return;

  UiPortFlipRequest (1);
  UiPortFrameBegin ();
  g_rect (UI_BG, 0, 0, L.w, L.h);
  g_header (&L, title, subtitle, status);
  g_footer (&L, footer, 0);
  g_card (L.margin, L.list_y, L.w - 2 * L.margin, card_h, L.radius);
  g_paragraph (L.margin + L.text_pad, L.list_y + L.text_pad, UI_PX_BODY,
               UI_TEXT, max_w, cap, message);
  UiPortFrameEnd ();

  g_have = 0;
  p_have = 0;	/* 消息页覆盖过选择页，下次选择页整页重画 */
}

void
UiRenderProgress (const char *title, const char *subtitle, const char *status,
                  const char *footer, const char *loading, int percent)
{
  UI_LAYOUT L;
  int       card_h = 0;
  int       max_w = 0;
  int       cap = 0;
  int       lh;
  int       x;
  int       w;
  int       bar_y;
  int       bar_h = 14;
  int       fill;

  if (!g_message_geometry (&L, subtitle ? 1 : 0, &card_h, &max_w, &cap))
    return;

  if (percent < 0)
    percent = 0;
  if (percent > 100)
    percent = 100;

  lh = UiPortLineHeight (UI_PX_BODY);
  if (lh <= 0)
    lh = UI_PX_BODY;

  x = L.margin + L.text_pad;
  w = L.w - 2 * L.margin - 2 * L.text_pad;
  if (w < 32)
    w = 32;

  UiPortFlipRequest (1);
  UiPortFrameBegin ();
  g_rect (UI_BG, 0, 0, L.w, L.h);
  g_header (&L, title, subtitle, status);
  g_footer (&L, footer, 0);
  g_card (L.margin, L.list_y, L.w - 2 * L.margin, card_h, L.radius);

  g_text_v (x, L.list_y + L.text_pad, lh, UI_PX_BODY, UI_CYAN,
            (loading != NULL) ? loading : "正在启动…");

  bar_y = L.list_y + L.text_pad + lh + 16;
  g_round_rect (UI_EDGE, x, bar_y, w, bar_h, bar_h / 2);
  fill = (int)((long)w * percent / 100);
  if (fill >= bar_h) {
    g_round_rect (UI_ACCENT, x, bar_y, fill, bar_h, bar_h / 2);
  }

  g_text_v (x, bar_y + bar_h + 14, lh, UI_PX_BODY, UI_MUTED,
            "正在启动，请稍候...");
  UiPortFrameEnd ();

  g_have = 0;
  p_have = 0;
}

void
UiRenderMessageScroll (const char *title, const char *subtitle,
                       const char *status, const char *message, int first,
                       int full_redraw, const char *footer, int *out_total,
                       int *out_visible)
{
  UI_LAYOUT L;
  int       card_h = 0;
  int       max_w = 0;
  int       cap = 0;
  int       total;
  int       cr;

  if (!g_message_geometry (&L, subtitle ? 1 : 0, &card_h, &max_w, &cap)) {
    if (out_total)
      *out_total = 0;
    if (out_visible)
      *out_visible = 0;
    return;
  }

  total = g_measure_paragraph (message, UI_PX_BODY, max_w);
  if (first < 0)
    first = 0;
  if (total > cap) {
    if (first > total - cap)
      first = total - cap;
  } else {
    first = 0;
  }

  UiPortFlipRequest (full_redraw);
  UiPortFrameBegin ();
  if (full_redraw) {
    g_rect (UI_BG, 0, 0, L.w, L.h);
    g_header (&L, title, subtitle, status);
    g_footer (&L, footer, 0);
    g_card (L.margin, L.list_y, L.w - 2 * L.margin, card_h, L.radius);
  } else {
    /* 单缓冲：滚动时只重画卡片内部，头栏/页脚/边框保持不动。 */
    cr = L.radius - 2;
    if (cr < 0)
      cr = 0;
    g_round_rect (UI_PANEL, L.margin + 2, L.list_y + 2,
                  L.w - 2 * L.margin - 4, card_h - 4, cr);
  }
  g_paragraph_scrolled (L.margin + L.text_pad, L.list_y + L.text_pad,
                        UI_PX_BODY, UI_TEXT, max_w, cap, first, message);
  g_message_scrollbar (&L, card_h, first, (total < cap) ? total : cap, total);
  UiPortFrameEnd ();

  if (out_total)
    *out_total = total;
  if (out_visible)
    *out_visible = (total < cap) ? total : cap;

  g_have = 0;
  p_have = 0;	/* 消息页覆盖过选择页，下次选择页整页重画 */
}

/* 0.5s 一步：下移一行，到底回顶部并只重画说明正文。 */
void
UiRenderDescScrollStep (void)
{
  UI_LAYOUT L;
  int       w = 0;
  int       h = 0;

  if (!g_have || g_desc_lines <= g_desc_cap)
    return;

  /* flip 模式下不能只画说明正文（另一块缓冲会不同步）：整帧重画 */
  if (UiPortFlipEnabled ()) {
    const char   *labels[G_MAX_ROWS];
    const char   *titles[G_MAX_ROWS];
    const char   *bodies[G_MAX_ROWS];
    const char   *values[G_MAX_ROWS];
    const char   *info_l[G_MAX_INFO];
    const char   *info_v[G_MAX_INFO];
    unsigned char enabled[G_MAX_ROWS];
    uint32_t      colors[G_MAX_ROWS];
    int           i;

    for (i = 0; i < g_count; i++) {
      labels[i] = g_labels[i];
      titles[i] = g_titles[i];
      bodies[i] = g_bodies[i];
      values[i] = g_values[i][0] ? g_values[i] : 0;
      enabled[i] = g_enabled[i];
      colors[i]  = g_colors[i];
    }
    for (i = 0; i < g_info_n && i < G_MAX_INFO; i++) {
      info_l[i] = g_info_l[i];
      info_v[i] = g_info_v[i];
    }

    g_desc_scroll++;
    if (g_desc_scroll > g_desc_lines - g_desc_cap)
      g_desc_scroll = 0;

    UiRenderMenuEx (g_title, g_subtitle, g_status_txt, g_footer_txt,
                    g_footer_right, g_sel_src, labels, titles, bodies, values,
                    enabled, colors, info_l, info_v, g_info_n, g_count);
    return;
  }

  UiPortGetScreen (&w, &h);
  UiLayoutCompute (w, h, UI_PX_TITLE, g_subtitle[0] ? 1 : 0, g_count,
                   g_info_n > 0, &L);
  if (!L.valid)
    return;

  g_desc_scroll++;
  if (g_desc_scroll > g_desc_lines - g_desc_cap)
    g_desc_scroll = 0;

  UiPortFlipRequest (0);
  UiPortFrameBegin ();
  g_desc_body (&L, g_bodies[g_sel_src], g_titles[g_sel_src]);
  UiPortFrameEnd ();
}


/* ---- 居中覆盖卡（fastboot / USB 传输提示，不整页重画） ------------------ */

void
UiRenderOverlay (const char *title, const char *body)
{
  UI_LAYOUT L;
  int       w = 0;
  int       h = 0;
  int       cw, ch, cx, cy;

  UiPortGetScreen (&w, &h);
  UiLayoutCompute (w, h, UI_PX_TITLE, 0, 0, 0, &L);
  if (!L.valid)
    return;

  cw = w * 3 / 5;
  ch = h / 3;
  if (cw < 320)
    cw = 320;
  if (ch < 160)
    ch = 160;
  cx = (w - cw) / 2;
  cy = (h - ch) / 2;

  UiPortFlipRequest (0);
  UiPortFrameBegin ();
  g_card (cx, cy, cw, ch, L.radius);
  if (title)
    g_text (cx + L.text_pad, cy + L.head_y, UI_PX_BODY, UI_CYAN, title);
  g_rect (UI_EDGE, cx + L.text_pad, cy + L.head_y + L.body_px + 4,
          cw - 2 * L.text_pad, 2);
  g_paragraph (cx + L.text_pad, cy + L.head_y + L.body_px + 12, UI_PX_BODY,
               UI_TEXT, cw - 2 * L.text_pad, 6, body);
  UiPortFrameEnd ();

  /* 下面是菜单，不需要让渲染层下次整页重画 */
}


/* ---- 整页下拉选择器（Picker / Recovery 风格） ---------------------------- */

typedef struct {
  int w, h;
  UI_LAYOUT L;
  int col_x, col_w;
  int sx, sy, sw, sh;
  int lx, ly, lw, lh;
  int pad, row_h, pitch, radius, row_radius;
  int visible, first;
  int val_x, val_w, val_y;
} DD_GEOM;

static int      d_have;
static int      d_sel;
static int      d_first;
static int      d_count;
static int      d_expanded;
static DD_GEOM  d_g;
static char     d_title[64];
static char     d_sub[64];
static char     d_status[64];
static char     d_footer[128];
static char     d_selector_txt[32];
static char     d_selected[96];
static char     d_desc[192];
static const char *d_labels[G_MAX_ROWS];

static int
d_same_str (const char *a, const char *b)
{
  return strncmp (a ? a : "", b ? b : "", 63) == 0;
}

static int
d_same_labels (const char *const *labels, int count)
{
  int i;

  if (count != d_count)
    return 0;
  for (i = 0; i < count; i++) {
    if (!labels[i])
      return 0;
    if (!d_labels[i] || strcmp (labels[i], d_labels[i]) != 0)
      return 0;
  }
  return 1;
}

static void
d_layout (int w, int h, const char *subtitle, int count, int sel,
          DD_GEOM *G)
{
  int max_w;
  int gap;
  int bottom;
  int vis;

  memset (G, 0, sizeof (*G));
  G->w = w;
  G->h = h;
  UiLayoutCompute (w, h, UI_PX_TITLE, subtitle ? 1 : 0, 0, 0, &G->L);
  if (!G->L.valid)
    return;
  max_w = w - 2 * G->L.margin;
  if (max_w < 0)
    max_w = w;
  G->col_w = w * 62 / 100;
  if (G->col_w > max_w)
    G->col_w = max_w;
  if (G->col_w < 12 * UI_PX_BODY)
    G->col_w = max_w;
  if (G->col_w < 8 * UI_PX_BODY)
    G->col_w = w;
  G->col_x = (w - G->col_w) / 2;

  gap = G->L.row_gap;
  if (gap < 8)
    gap = 8;
  G->sx = G->col_x;
  G->sy = G->L.hdr_h + G->L.content_gap;
  G->sw = G->col_w;
  /* 下拉选择框高度比列表行更紧凑，像选择器输入框。 */
  G->sh = G->L.row_h * 3 / 4;
  if (G->sh < 56)
    G->sh = 56;
  if (G->sh > 80)
    G->sh = 80;
  G->lx = G->col_x;
  G->ly = G->sy + G->sh + gap;
  G->lw = G->col_w;
  G->pad = G->L.list_pad;
  G->row_h = G->L.row_h;
  G->pitch = G->L.pitch;
  G->radius = G->L.radius;
  G->row_radius = G->L.row_radius;
  bottom = h - G->L.ftr_h - G->L.bottom_gap;
  {
    int avail = (bottom > G->ly) ? (bottom - G->ly) : 0;
    vis = (avail > 2 * G->pad && G->pitch > 0)
              ? ((avail - 2 * G->pad + G->L.row_gap) / G->pitch)
              : 1;
  }
  if (vis < 1)
    vis = 1;
  if (vis > 4)
    vis = 4; /* 下拉菜单最多同时展开 4 行 */
  if (vis > count)
    vis = count;
  G->visible = vis;
  G->first = (count > vis) ? UiWindowClamp (0, vis, count, sel) : 0;
  {
    int tight = G->pad * 2 + G->row_h;
    int avail = (bottom > G->ly) ? (bottom - G->ly) : 0;
    if (vis > 1)
      tight += (vis - 1) * G->pitch;
    G->lh = (tight < avail) ? tight : avail;
  }
}

static void
d_selector (DD_GEOM *G, const char *label, const char *selected, int expanded)
{
  char clipped[128];
  int  fill = expanded ? UI_ELEV : UI_CARD;
  int  thick = expanded ? 2 : 1;
  const char *lbl = (label && label[0]) ? label : "启动选项";
  int  th = UI_PX_BODY;
  int  vth = UI_PX_LIST;
  int  lw;
  int  tx;
  int  ax;
  int  ay;
  int  aw = 14;
  int  ah = 8;

  g_round_rect (fill, G->sx, G->sy, G->sw, G->sh, G->radius);
  g_round_rect_outline (expanded ? UI_FOCUS : UI_EDGE, G->sx, G->sy, G->sw,
                        G->sh, G->radius, thick);

  tx = G->sx + G->pad * 2;
  lw = (int)UiPortTextWidth (lbl, UI_PX_BODY);
  g_text_v (tx, G->sy, G->sh, UI_PX_BODY, UI_TEXT, lbl);

  ax = tx + lw + 12;
  ay = G->sy + (G->sh - ah) / 2;
  {
    int i;
    for (i = 0; i < ah; i++) {
      int span = aw - (aw - 3) * i / (ah - 1);
      if (span < 1)
        span = 1;
      g_rect (expanded ? UI_FOCUS : UI_TEXT, ax + (aw - span) / 2, ay + i,
              span, 1);
    }
  }
  G->val_x = ax + aw + 12;
  if (G->val_x >= G->sx + G->sw - G->pad) {
    G->val_w = 0;
  } else {
    G->val_w = G->sx + G->sw - G->pad - G->val_x;
  }
  G->val_y = G->sy + (G->sh - vth) / 2;
  if (G->val_w > 0) {
    g_clip (selected ? selected : "", UI_PX_LIST, G->val_w, clipped,
            sizeof (clipped));
    if (clipped[0])
      g_text_v (G->val_x, G->sy, G->sh, UI_PX_LIST, UI_TEXT, clipped);
  }
  (void)th; (void)thick; (void)UI_FOCUS;
}

static void
d_redraw_selector_value (DD_GEOM *G, const char *selected, int expanded)
{
  char clipped[128];
  int  fill = expanded ? UI_ELEV : UI_CARD;
  int  thick = expanded ? 2 : 1;

  if (G->val_w <= 0)
    return;
  g_rect (fill, G->val_x, G->sy + thick, G->val_w, G->sh - 2 * thick);
  g_clip (selected ? selected : "", UI_PX_LIST, G->val_w, clipped,
          sizeof (clipped));
  if (clipped[0])
    g_text_v (G->val_x, G->sy, G->sh, UI_PX_LIST, UI_TEXT, clipped);
}

static void
d_row (DD_GEOM *G, const char *label, int slot, int selected)
{
  char clipped[128];
  int  y = G->ly + G->pad + slot * G->pitch;
  int  gap = G->pitch - G->row_h;
  int  rpad = G->L.text_pad * 3 / 4;
  int  rx = G->lx + 6;
  int  rw;
  int  mh = 16;
  int  lx;

  if (rpad < 18)
    rpad = 18;
  rw = G->lx + G->lw - rpad - rx;

  g_rect (UI_PANEL, G->lx + 4, y - gap / 2, G->lw - 8, G->row_h + gap);
  g_row_card (rx, y, rw, G->row_h, G->row_radius, selected);

  g_round_rect (selected ? UI_TEXT : UI_CYAN, G->lx + G->L.text_pad,
                y + (G->row_h - mh) / 2, mh, mh, (mh >= 4) ? mh / 4 : 0);
  lx = G->lx + G->L.text_pad + mh + G->L.text_pad / 2;
  g_clip (label ? label : "", UI_PX_LIST,
          rx + rw - G->L.text_pad / 2 - lx, clipped, sizeof (clipped));
  g_text_v (lx, y, G->row_h, UI_PX_LIST, UI_TEXT, clipped);
}

static void
d_draw_list (DD_GEOM *G, const char *const *labels, int count, int sel,
             int first)
{
  int i;
  UI_LAYOUT DL = G->L;

  g_card (G->lx, G->ly, G->lw, G->lh, G->radius);
  for (i = 0; i < G->visible; i++) {
    int idx = first + i;
    if (idx >= count)
      break;
    d_row (G, labels[idx], i, idx == sel);
  }
  DL.list_x = G->lx;
  DL.list_y = G->ly;
  DL.list_w = G->lw;
  DL.list_h = G->lh;
  DL.row_top = G->ly + G->pad;
  DL.pitch = G->pitch;
  DL.row_h = G->row_h;
  g_scrollbar (&DL, first, G->visible, count);
}

static void
d_draw_desc (DD_GEOM *G, const char *desc)
{
  int x;
  int y;
  int w;
  int card_h;
  int lines;
  int lh = UiPortLineHeight (UI_PX_BODY);
  int gap = 6;

  if (G->lh <= 0)
    return;
  if (lh <= 0)
    lh = UI_PX_BODY;
  card_h = G->L.text_pad * 2 + lh + 12 + 3 * (lh + gap);
  if (card_h > G->lh)
    card_h = G->lh;
  g_card (G->lx, G->ly, G->lw, card_h, G->radius);
  if (!desc || !desc[0])
    return;
  x = G->lx + G->L.text_pad;
  y = G->ly + G->L.text_pad;
  w = G->lw - 2 * G->L.text_pad;
  g_text (x, y, UI_PX_BODY, UI_CYAN, "说明");
  y += lh + 8;
  g_rect (UI_EDGE, x, y - 4, w, 1);
  lines = (card_h - 2 * G->L.text_pad - (lh + 12) + gap) / (lh + gap);
  if (lines < 1)
    lines = 1;
  g_paragraph (x, y, UI_PX_BODY, UI_TEXT, w, lines, desc);
}

void
UiRenderDropdown (const char *title, const char *subtitle, const char *status,
                  const char *footer, const char *selector_label,
                  const char *selected, const char *desc,
                  const char *const *labels, int count, int sel, int expanded)
{
  DD_GEOM G;
  int     w = 0;
  int     h = 0;
  int     i;
  int     same;

  if (!labels || count <= 0)
    return;
  if (count > G_MAX_ROWS)
    count = G_MAX_ROWS;
  if (sel < 0)
    sel = 0;
  if (sel >= count)
    sel = count - 1;

  UiPortGetScreen (&w, &h);
  if (w <= 0 || h <= 0)
    return;
  d_layout (w, h, subtitle, count, sel, &G);
  if (!G.L.valid)
    return;

  same = d_have && d_same_str (title, d_title) &&
         d_same_str (subtitle, d_sub) && d_same_str (status, d_status) &&
         d_same_str (footer, d_footer) &&
         d_same_str (selector_label, d_selector_txt) &&
         d_same_labels (labels, count) && d_count == count &&
         d_expanded == expanded && d_g.w == w && d_g.h == h;

  /* 同窗口内只换高亮：局部重画选择框值和旧/新高亮行，避免整页闪烁。 */
  if (same && G.first == d_first) {
    int old_slot = sel == d_sel ? -1 : d_sel - G.first;
    int new_slot = sel == d_sel ? -1 : sel - G.first;
    int value_changed = !d_same_str (selected, d_selected);

    if (old_slot < 0 && new_slot < 0 && !value_changed)
      return;

    UiPortFlipRequest (0);
    UiPortFrameBegin ();
    if (value_changed)
      d_redraw_selector_value (&G, selected, expanded);
    if (old_slot >= 0 && old_slot < G.visible)
      d_row (&G, labels[G.first + old_slot], old_slot, 0);
    if (new_slot >= 0 && new_slot < G.visible)
      d_row (&G, labels[G.first + new_slot], new_slot, 1);
    if (old_slot >= 0 || new_slot >= 0) {
      UI_LAYOUT DL = G.L;
      DL.list_x = G.lx;
      DL.list_y = G.ly;
      DL.list_w = G.lw;
      DL.list_h = G.lh;
      DL.row_top = G.ly + G.pad;
      DL.pitch = G.pitch;
      DL.row_h = G.row_h;
      g_scrollbar (&DL, G.first, G.visible, count);
    }
    UiPortFrameEnd ();
  } else {
    UiPortFlipRequest (1);
    UiPortFrameBegin ();
    g_rect (UI_BG, 0, 0, w, h);
    g_header (&G.L, title, subtitle, status);
    g_footer (&G.L, footer, 0);
    d_selector (&G, selector_label, selected, expanded);
    if (expanded)
      d_draw_list (&G, labels, count, sel, G.first);
    else
      d_draw_desc (&G, desc);
    UiPortFrameEnd ();
    g_have = 0;
    p_have = 0;
  }

  d_g = G;
  d_have = 1;
  d_sel = sel;
  d_first = G.first;
  d_count = count;
  d_expanded = expanded;
  d_title[0] = '\0';
  if (title)
    strncpy (d_title, title, sizeof (d_title) - 1);
  d_sub[0] = '\0';
  if (subtitle)
    strncpy (d_sub, subtitle, sizeof (d_sub) - 1);
  d_status[0] = '\0';
  if (status)
    strncpy (d_status, status, sizeof (d_status) - 1);
  d_footer[0] = '\0';
  if (footer)
    strncpy (d_footer, footer, sizeof (d_footer) - 1);
  d_selector_txt[0] = '\0';
  if (selector_label)
    strncpy (d_selector_txt, selector_label, sizeof (d_selector_txt) - 1);
  d_selected[0] = '\0';
  if (selected)
    strncpy (d_selected, selected, sizeof (d_selected) - 1);
  d_desc[0] = '\0';
  if (desc)
    strncpy (d_desc, desc, sizeof (d_desc) - 1);
  for (i = 0; i < count; i++)
    d_labels[i] = labels[i];
}

void
UiRenderDropdownInvalidate (void)
{
  d_have = 0;
}


/* ---- 主菜单行内下拉浮层（Enter 那种下拉菜单） ---------------------------- */

static struct {
  int         valid;
  int         x, y, w, h, pad, item_h, pitch;
  int         sel, first, count, visible;
  const char *labels[G_MAX_ROWS];
} ip;

static void
ip_row (int slot, int selected)
{
  char clip[128];
  int  idx = ip.first + slot;
  int  rx = ip.x + ip.pad;
  int  ry = ip.y + ip.pad + slot * ip.pitch;
  int  rw = ip.w - 2 * ip.pad;

  if (!ip.valid || idx >= ip.count)
    return;
  g_rect (UI_PANEL, ip.x + 2, ry, ip.w - 4, ip.item_h);
  if (selected) {
    g_round_rect (UI_ELEV, rx, ry, rw, ip.item_h, 8);
    g_round_rect_outline (UI_FOCUS, rx, ry, rw, ip.item_h, 8, 1);
  }
  g_clip (ip.labels[idx] ? ip.labels[idx] : "", UI_PX_LIST, rw - 24, clip,
          sizeof (clip));
  g_text_v (rx + 12, ry, ip.item_h, UI_PX_LIST, UI_TEXT, clip);
}

static void
ip_panel (void)
{
  int i;

  if (!ip.valid)
    return;
  g_round_rect (UI_EDGE, ip.x - 1, ip.y - 1, ip.w + 2, ip.h + 2, 11);
  g_round_rect (UI_PANEL, ip.x, ip.y, ip.w, ip.h, 10);
  for (i = 0; i < ip.visible; i++)
    ip_row (i, ip.first + i == ip.sel);
}

void
UiRenderInlinePopup (const char *const *labels, int count, int sel,
                     int redraw_all)
{
  int i;
  int full = redraw_all || !ip.valid;

  if (!labels || count <= 0 || !g_val_sel_valid)
    return;
  if (count > G_MAX_ROWS)
    count = G_MAX_ROWS;
  if (sel < 0)
    sel = 0;
  if (sel >= count)
    sel = count - 1;

  if (!ip.valid) {
    int item_h = g_val_sel_h;
    int pad = 6;
    int pitch;
    int vis;
    int w;
    int x;
    int h;
    int y;

    if (item_h < 54)
      item_h = 54;
    if (item_h > 72)
      item_h = 72;
    pitch = item_h + 2;
    vis = (count < 4) ? count : 4;
    w = g_val_sel_w;
    if (w < 220)
      w = 220;
    if (g_menu_lw > 16 && w > g_menu_lw - 16)
      w = g_menu_lw - 16;
    x = g_val_sel_x + g_val_sel_w - w;
    if (g_menu_lw > 0) {
      if (x + w > g_menu_lx + g_menu_lw - 4)
        x = g_menu_lx + g_menu_lw - 4 - w;
      if (x < g_menu_lx + 4)
        x = g_menu_lx + 4;
    }
    h = pad * 2 + (vis - 1) * pitch + item_h;
    y = g_val_sel_y + g_val_sel_h + 4;
    if (g_menu_lh > 0 && y + h > g_menu_ly + g_menu_lh - 4)
      y = g_val_sel_y - 4 - h;
    if (g_menu_lh > 0 && y < g_menu_ly + 4)
      y = g_menu_ly + 4;
    memset (&ip, 0, sizeof (ip));
    ip.valid = 1;
    ip.pad = pad;
    ip.item_h = item_h;
    ip.pitch = pitch;
    ip.visible = vis;
    ip.count = count;
    ip.sel = sel;
    ip.x = x;
    ip.y = y;
    ip.w = w;
    ip.h = h;
    for (i = 0; i < count; i++)
      ip.labels[i] = labels[i];
    ip.first = UiWindowClamp (0, vis, count, sel);
  } else {
    int old_sel = ip.sel;
    int new_first;

    if (ip.count != count)
      full = 1;
    if (!full) {
      new_first = UiWindowClamp (0, ip.visible, count, sel);
      if (new_first != ip.first)
        full = 1;
    }
    if (full) {
      ip.count = count;
      ip.sel = sel;
      for (i = 0; i < count; i++)
        ip.labels[i] = labels[i];
      ip.first = UiWindowClamp (0, ip.visible, count, sel);
    } else {
      if (sel == old_sel)
        return;
      ip.sel = sel;
    }
  }

  if (full) {
    UiPortFlipRequest (0);
    UiPortFrameBegin ();
    ip_panel ();
    UiPortFrameEnd ();
    return;
  }
  /* 同窗口内换高亮：重画浮层同一矩形内的条目即可，底层菜单不动。 */
  UiPortFlipRequest (0);
  UiPortFrameBegin ();
  ip_panel ();
  UiPortFrameEnd ();
}

void
UiRenderInlinePopupInvalidate (void)
{
  ip.valid = 0;
  g_val_sel_valid = 0;
}
