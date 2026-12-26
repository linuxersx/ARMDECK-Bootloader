/**
  @file ui_types.h

  最小 stdint 桥。菜单核心只用到 uint8_t / uint32_t / int64_t 三个定宽类型：

    - 宿主机（clang + libc）：走 <stdint.h>，与 armdeck/menu 原目录完全一致；
    - EDK2（aarch64 freestanding）：EDK2 不提供 <stdint.h>，AutoGen.h 已经
      -include 了 <Base.h>，这里直接把三个类型 typedef 到 UINT8/UINT32/INT64。

  这样 ui_core.c / ui_spec.h / ui_page.h 可以保持"零 EDK2 依赖"的写法，
  只在 EDK2 构建时经过这一层薄桥；核心源文件本身不改。
**/

#ifndef UI_TYPES_H
#define UI_TYPES_H

#if defined (__BASE_H__) || defined (__PI_UEFI_H__)
/* EDK2 构建：Base.h / Uefi.h 一定先于本文件（AutoGen.h 用 -include 注入）。 */
typedef UINT8 uint8_t;
typedef UINT32 uint32_t;
typedef INT64 int64_t;
#else
#include <stdint.h>
#endif

#endif /* UI_TYPES_H */
