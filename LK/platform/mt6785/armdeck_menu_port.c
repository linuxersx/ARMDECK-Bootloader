/*
 * Armdeck 共享菜单核心 <-> LK 平台层。
 *
 * ui_port.h 是平台无关的绘制契约；核心（ui_core.c）只做算术，从不调用它。
 * 渲染层（boot_menu_ui.c）只通过 UiPort* 画像素，因此 LK 特有的东西
 * （video_* 原语、子集位图字体、video_batch_*）全部收在这个文件里。
 *
 * 映射：
 *   UiPortGetScreen   -> DISP_GetScreenWidth()/DISP_GetScreenHeight()
 *   UiPortFillRect    -> video_clear_image_by_color()，在这里裁剪
 *                        （该原语不做任何边界检查，越界会直接写坏显存）
 *   UiPortTextWidth   -> 本文件的 ui_width()
 *   UiPortDrawText    -> 本文件的 ui_text()（ytop 是字格顶部，内部转基线）
 *   UiPortFlush       -> 空：页面用 UiPortFrameBegin/End 包住整帧
 *   UiPortBlit        -> 空（菜单没有离屏缓冲）
 *
 * 字号：核心按共享规格传 30/36/42，LK 只带 28/20 两档子集字库（42px 会让
 * 字库超出 2MB 的 lk 分区），所以这里按"档位"映射：
 *   UI_PX_TITLE(42) / UI_PX_LIST(36) -> 28px
 *   UI_PX_BODY (30) 及其它更小的值   -> 20px
 */
#include <string.h>

#include <string.h>

#include <boot_menu_font.h>
#include <ui_port.h>

#include <armdeck_menu_port.h>
#include <lk_board.h>

/* dev/video/mtk_cfb.c 的内部原语（没有公开头文件）。 */
extern void video_clear_image_by_color(const unsigned int data,
				       unsigned int xpos, unsigned int ypos,
				       unsigned int width, unsigned int height);
extern void video_blend_glyph(unsigned int x, unsigned int y, unsigned int w,
			      unsigned int h, const unsigned char *alpha,
			      unsigned int fg);
extern void video_batch_begin(void);
extern void video_batch_end(void);

/* target/k85v1_64/include/target/board.h 把 CFG_DISPLAY_* 映射到这两个。 */
extern unsigned int DISP_GetScreenWidth(void);
extern unsigned int DISP_GetScreenHeight(void);

/* 0 / 90 / 180 / 270：由当前点亮的面板驱动决定（ST7123P=90，ST7703=0）。 */
extern int mt_disp_get_lk_rotation(void);
extern void mt_disp_wait_vsync(void);
extern int mt_disp_flip_to(void *va);
extern int mt_disp_flip_hw(void *va);

/* 双缓冲：前台 fb 由 mt_disp_drv.c 持有，后台取紧跟其后的那一帧。 */
extern void *mt_get_fb_addr(void);
extern void *mt_get_tempfb_addr(void);
extern unsigned int mt_get_fb_size(void);
extern void mt_disp_present(void *va);
extern void mt_disp_wait_vsync(void);
extern void video_batch_end_no_update(void);
extern unsigned int DISP_GetFBRamSize(void);
extern void video_set_draw_base(void *base);
extern unsigned int video_get_line_len(void);
extern unsigned int video_get_fb_height(void);

/* page 1 = BOOT_MENU_LAYER 前台（cfb_fb_addrs）；page 0 是内核 FB_LAYER。 */
static void *bk_base;		/* 离屏整页缓冲（temp fb = page 2） */
static void *bk_draw;		/* 本帧是否画在 bk_base 上 */
static int   flip_request;	/* 1 = 本帧整页画到离屏并一次上屏 */

/* page flip：A=第一帧，B=第二帧，交替绘制/显示 */
#define ARMDECK_FLIP 0
static void *flip_a;
static void *flip_b;
static void *flip_draw;
static int   flip_cur;
static int   flip_ok;
static int   flip_checked;

static int
flip_available (void)
{
  if (!flip_checked) {
    unsigned int fs = mt_get_fb_size ();

    flip_checked = 1;
    flip_a = mt_get_fb_addr ();
    if (flip_a && fs && DISP_GetFBRamSize () >= 2 * fs) {
      flip_b = (void *)((unsigned char *)flip_a + fs);
      flip_ok = 1;
    }
  }
  return flip_ok;
}

int
UiPortFlipEnabled (void)
{
#if ARMDECK_FLIP
  return flip_available ();
#else
  return 0;
#endif
}

void
UiPortFlipRequest (int full)
{
  flip_request = full;
}

/* 本次帧的脏矩形（物理坐标，右下开区间）。 */
static int d_x0, d_y0, d_x1, d_y1;

static void
dirty_reset (void)
{
  d_x0 = d_y0 = 0x7fffffff;
  d_x1 = d_y1 = -1;
}

static void
dirty_add (int x, int y, int w, int h)
{
  if (w <= 0 || h <= 0)
    return;
  if (x < d_x0)
    d_x0 = x;
  if (y < d_y0)
    d_y0 = y;
  if (x + w > d_x1)
    d_x1 = x + w;
  if (y + h > d_y1)
    d_y1 = y + h;
}

/* ---- 字号映射 ----------------------------------------------------------- */

static int
lk_px (int px)
{
  return (px >= 34) ? BM_PORT_PX_BIG : BM_PORT_PX_SMALL;
}

void
UiPortFrameBegin (void)
{
  /* 整页切换先画到 temp fb（page 2），FrameEnd 一次 memcpy 到 page 1。 */
  bk_draw = 0;
  if (flip_request) {
    if (!bk_base)
      bk_base = mt_get_tempfb_addr ();
    if (bk_base) {
      bk_draw = bk_base;
      video_set_draw_base (bk_base);
    } else {
      video_set_draw_base (0);
    }
  } else {
    /* 页内移动/滚动：直接改 page 1 前台，保持低延迟。 */
    video_set_draw_base (0);
  }

  dirty_reset ();
  video_batch_begin ();
}

void
UiPortFrameEnd (void)
{
  void *front = (void *)((unsigned char *)mt_get_fb_addr () + mt_get_fb_size ());

  video_set_draw_base (0);

  if (bk_draw) {
    /* 整页：一次 memcpy 到 page 1，再只清这一页并触发。 */
    mt_disp_wait_vsync ();
    memcpy (front, bk_draw, mt_get_fb_size ());
    bk_draw = 0;
  }

  flip_request = 0;
  video_batch_end_no_update ();
  mt_disp_present (front);
}

int
UiPortLineHeight (int px)
{
  const struct bm_font *f = bm_font_pick (lk_px (px));

  return f->ascent + f->descent;
}

int
UiPortAscent (int px)
{
  return bm_font_pick (lk_px (px))->ascent;
}

/* ---- UTF-8 -------------------------------------------------------------- */

static int
ui_utf8 (const char **pp, unsigned int *cp)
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

int
UiPortAdvance (unsigned int cp, int px)
{
  const struct bm_font  *f = bm_font_pick (lk_px (px));
  const struct bm_glyph *g = bm_font_glyph (f, cp, 0);

  return g ? (int)g->adv : (f->px / 2);
}

/* ---- UiPort 实现 -------------------------------------------------------- */

void
UiPortGetScreen (int *w, int *h)
{
  int pw;
  int ph;
  int rot;

  if (!w || !h)
    return;

  pw  = (int)DISP_GetScreenWidth ();
  ph  = (int)DISP_GetScreenHeight ();
  rot = mt_disp_get_lk_rotation ();

  /* 逻辑坐标系 = 旋转后的坐标系：90/270 时宽高互换。 */
  if (rot == 90 || rot == 270) {
    *w = ph;
    *h = pw;
  } else {
    *w = pw;
    *h = ph;
  }
}

void
UiPortFillRect (int x, int y, int w, int h, uint32_t argb)
{
  int sw = 0;
  int sh = 0;
  int pw;
  int ph;
  int rot;
  int lx;
  int ly;
  int t;

  if (w <= 0 || h <= 0)
    return;

  /* 先在逻辑坐标系里裁剪（UiPort* 契约：调用方可以画到屏幕外）。 */
  UiPortGetScreen (&sw, &sh);
  if (x < 0) {
    w += x;
    x = 0;
  }
  if (y < 0) {
    h += y;
    y = 0;
  }
  if (x >= sw || y >= sh)
    return;
  if (x + w > sw)
    w = sw - x;
  if (y + h > sh)
    h = sh - y;
  if (w <= 0 || h <= 0)
    return;

  pw  = (int)DISP_GetScreenWidth ();
  ph  = (int)DISP_GetScreenHeight ();
  rot = mt_disp_get_lk_rotation ();
  lx  = x;
  ly  = y;

  /*
   * 逻辑 -> 物理（与 dev/video/mtk_cfb.c 的 cfb_lk_putchar_rot 同一约定）：
   *   90  : (x,y) -> (pw-1-y, x)
   *   270 : (x,y) -> (y, ph-1-x)
   * 矩形旋转后宽高互换，仍然是一个矩形，所以直接交给 memset 原语。
   */
  if (rot == 90) {
    x = pw - (ly + h);
    y = lx;
    t = w;
    w = h;
    h = t;
  } else if (rot == 270) {
    x = ly;
    y = ph - (lx + w);
    t = w;
    w = h;
    h = t;
  }

  dirty_add (x, y, w, h);
  video_clear_image_by_color ((unsigned int)argb, (unsigned int)x,
                              (unsigned int)y, (unsigned int)w,
                              (unsigned int)h);
}

const char *
UiPortTranslate (const char *str)
{
  return lk_translate (str);
}

uint32_t
UiPortTextWidth (const char *str, int px)
{
  const struct bm_font *f = bm_font_pick (lk_px (px));
  int                   x = 0;

  if (!str)
    return 0;

  str = lk_translate (str);

  while (*str) {
    const struct bm_glyph *g;
    unsigned int           cp;

    ui_utf8 (&str, &cp);
    g = bm_font_glyph (f, cp, 0);
    x += g ? (int)g->adv : (f->px / 2);
  }
  return (uint32_t)x;
}

void
UiPortDrawText (int x, int ytop, int px, uint32_t argb, const char *str)
{
  const struct bm_font *f = bm_font_pick (lk_px (px));
  int                   y;

  if (!str)
    return;

  str = lk_translate (str);

  {
    /* 整行文字的字框（逻辑坐标）→ 物理脏矩形 */
    int tw = (int)UiPortTextWidth (str, px);
    int lh = f->ascent + f->descent;
    int pw = (int)DISP_GetScreenWidth ();
    int ph = (int)DISP_GetScreenHeight ();
    int rot = mt_disp_get_lk_rotation ();

    if (rot == 90)
      dirty_add (pw - (ytop + lh), x, lh, tw);
    else if (rot == 270)
      dirty_add (ytop, ph - (x + tw), lh, tw);
    else
      dirty_add (x, ytop, tw, lh);
  }

  y = ytop + f->ascent; /* 契约给的是字格顶部，字体按基线画 */

  while (*str) {
    const unsigned char   *bits = 0;
    const struct bm_glyph *g;
    unsigned int           cp;

    ui_utf8 (&str, &cp);
    g = bm_font_glyph (f, cp, &bits);
    if (!g) {
      /* 子集字库缺字时画一个小方块，别留无声的空洞。 */
      int box = f->px / 2;

      UiPortFillRect (x + 2, y - box + 2, box - 4, box - 4, argb);
      x += box;
      continue;
    }
    if (g->w && g->h)
      video_blend_glyph ((unsigned int)(x + g->xo),
                         (unsigned int)(y + g->yo), g->w, g->h, bits,
                         (unsigned int)argb);
    x += g->adv;
  }
}

/* 逐字格"先填底色再画字"：用于不整片清屏地擦掉旧文字。 */
void
UiPortDrawTextBg (int x, int ytop, int px, uint32_t fg, uint32_t bg,
                  const char *str)
{
  const struct bm_font *f = bm_font_pick (lk_px (px));
  int                   y;
  int                   lh;

  if (!str)
    return;

  str = lk_translate (str);

  y  = ytop + f->ascent;
  lh = f->ascent + f->descent;

  while (*str) {
    const unsigned char   *bits = 0;
    const struct bm_glyph *g;
    unsigned int           cp;
    int                    adv;

    ui_utf8 (&str, &cp);
    g   = bm_font_glyph (f, cp, &bits);
    adv = g ? (int)g->adv : (f->px / 2);

    UiPortFillRect (x, ytop, adv, lh, bg);
    if (g && g->w && g->h)
      video_blend_glyph ((unsigned int)(x + g->xo),
                         (unsigned int)(y + g->yo), g->w, g->h, bits,
                         (unsigned int)fg);
    x += adv;
  }
}

void
UiPortFlush (void)
{
  /* 页面用 UiPortFrameBegin/End 提交整帧。 */
}

void
UiPortBlit (int x, int y, int w, int h, const uint32_t *pixels, int stride)
{
  (void)x;
  (void)y;
  (void)w;
  (void)h;
  (void)pixels;
  (void)stride;
}
