/** @file ArmdeckUiPort.h

  Armdeck 菜单核心（QcomModulePkg/Library/ArmdeckMenuCore）的 ABL 移植层入口。

  这里不新增任何菜单逻辑，只把 ui_port.h 的 6 个平台接口声明给 BootLib 使用；
  实现见 Library/BootLib/ArmdeckUiPort.c：

    UiPortGetScreen  -> ArmdeckGetDisplayResolution()（旋转后的逻辑分辨率）
    UiPortFillRect   -> ArmdeckUiFillRect()
    UiPortTextWidth  -> ArmdeckUiTextWidth()
    UiPortDrawText   -> ArmdeckUiText()（内部按 30/36/42px 选 armdeck 字库）
    UiPortFlush      -> 空实现（GOP Blt 即时生效）
    UiPortBlit       -> 空实现（核心不调用；保留符号，避免链接缺失）

  纯逻辑核心 ui_core.c 不调用这些函数，因此它们只服务于后续把绘制也搬到
  核心的页面；当前渲染编排仍在 ArmdeckUiRender.c。
**/

#ifndef __ARMDECK_UI_PORT_H__
#define __ARMDECK_UI_PORT_H__

#include "ui_port.h"

#endif /* __ARMDECK_UI_PORT_H__ */
