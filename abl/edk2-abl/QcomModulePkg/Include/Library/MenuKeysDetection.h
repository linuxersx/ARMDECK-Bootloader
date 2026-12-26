/* Copyright (c) 2016-2017, The Linux Foundation. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 * * Redistributions of source code must retain the above copyright
 *  notice, this list of conditions and the following disclaimer.
 *  * Redistributions in binary form must reproduce the above
 * copyright notice, this list of conditions and the following
 * disclaimer in the documentation and/or other materials provided
 *  with the distribution.
 *   * Neither the name of The Linux Foundation nor the names of its
 * contributors may be used to endorse or promote products derived
 * from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED "AS IS" AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
 * BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE
 * OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
 * IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#ifndef __PLATFORM_MENU_KEYS_DETECTION_H
#define __PLATFORM_MENU_KEYS_DETECTION_H

#include <Uefi.h>

#define KEY_HOLD_TIME_MS 250

EFI_STATUS EFIAPI
MenuKeysDetectionInit (IN void *mMsgInfo);
VOID ExitMenuKeysDetection (VOID);
VOID WaitForExitKeysDetection (VOID);


/* b405 bisect：说明卡延迟重画。按键通知（TPL_CALLBACK）里只 Request；
 * 真正的整卡重画在 WaitForExitKeysDetection() 的应用上下文轮询里 Consume。
 * 仅 ARMDECK_DESC_BISECT>0 时实现（默认 0 不参与，无可执行代码）。 */
VOID
ArmdeckMenuRequestDescRepaint (VOID);

BOOLEAN
ArmdeckMenuConsumeDescRepaint (VOID);
#endif /* __PLATFORM_MENU_KEYS_DETECTION_H */
