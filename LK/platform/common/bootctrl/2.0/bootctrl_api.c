/* Copyright Statement:
 *
 * This software/firmware and related documentation ("MediaTek Software") are
 * protected under relevant copyright laws. The information contained herein is
 * confidential and proprietary to MediaTek Inc. and/or its licensors. Without
 * the prior written permission of MediaTek inc. and/or its licensors, any
 * reproduction, modification, use or disclosure of MediaTek Software, and
 * information contained herein, in whole or in part, shall be strictly
 * prohibited.
 *
 * MediaTek Inc. (C) 2016. All rights reserved.
 *
 * BY OPENING THIS FILE, RECEIVER HEREBY UNEQUIVOCALLY ACKNOWLEDGES AND AGREES
 * THAT THE SOFTWARE/FIRMWARE AND ITS DOCUMENTATIONS ("MEDIATEK SOFTWARE")
 * RECEIVED FROM MEDIATEK AND/OR ITS REPRESENTATIVES ARE PROVIDED TO RECEIVER
 * ON AN "AS-IS" BASIS ONLY. MEDIATEK EXPRESSLY DISCLAIMS ANY AND ALL
 * WARRANTIES, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE OR
 * NONINFRINGEMENT. NEITHER DOES MEDIATEK PROVIDE ANY WARRANTY WHATSOEVER WITH
 * RESPECT TO THE SOFTWARE OF ANY THIRD PARTY WHICH MAY BE USED BY,
 * INCORPORATED IN, OR SUPPLIED WITH THE MEDIATEK SOFTWARE, AND RECEIVER AGREES
 * TO LOOK ONLY TO SUCH THIRD PARTY FOR ANY WARRANTY CLAIM RELATING THERETO.
 * RECEIVER EXPRESSLY ACKNOWLEDGES THAT IT IS RECEIVER'S SOLE RESPONSIBILITY TO
 * OBTAIN FROM ANY THIRD PARTY ALL PROPER LICENSES CONTAINED IN MEDIATEK
 * SOFTWARE. MEDIATEK SHALL ALSO NOT BE RESPONSIBLE FOR ANY MEDIATEK SOFTWARE
 * RELEASES MADE TO RECEIVER'S SPECIFICATION OR TO CONFORM TO A PARTICULAR
 * STANDARD OR OPEN FORUM. RECEIVER'S SOLE AND EXCLUSIVE REMEDY AND MEDIATEK'S
 * ENTIRE AND CUMULATIVE LIABILITY WITH RESPECT TO THE MEDIATEK SOFTWARE
 * RELEASED HEREUNDER WILL BE, AT MEDIATEK'S OPTION, TO REVISE OR REPLACE THE
 * MEDIATEK SOFTWARE AT ISSUE, OR REFUND ANY SOFTWARE LICENSE FEES OR SERVICE
 * CHARGE PAID BY RECEIVER TO MEDIATEK FOR SUCH MEDIATEK SOFTWARE AT ISSUE.
 *
 * The following software/firmware and/or related documentation ("MediaTek
 * Software") have been modified by MediaTek Inc. All revisions are subject to
 * any receiver's applicable license agreements with MediaTek Inc.
 */
#include <stdint.h>
#include <pal_typedefs.h>
#include <pal_log.h>
#include <libavb/libavb.h>
#include <part_interface.h>
#include <string.h>
#include <platform/mt_typedefs.h>
#include <block_generic_interface.h>
#include "part_dev.h"
#include "bootctrl.h"
#include "debug.h"
#include "mmc_core.h"
#include "mmc_common_inter.h"
#include "ufs_aio_hcd.h"

#define BOOTCTR_PARTITION "misc"

static const char *suffix[2] = {BOOTCTRL_SUFFIX_A, BOOTCTRL_SUFFIX_B};
static AvbABData metadata_saved;
static int metadata_read = 0;

/* Scratch block used to read-modify-write the misc A/B metadata. */
static u8 ab_write_buf[4096] __attribute__((aligned(64)));

/*
 * MediaTek/Android bootloader_control A/B metadata, stored at misc + 2048.
 *
 * This device does NOT use the AVB AvbABData layout here: the preloader
 * and the Android boot_control HAL expect magic "BCAB" (0x42414342) with
 * a 4-byte slot suffix at offset 0. Writing AVB metadata leaves an invalid
 * slot_suffix, the preloader treats the record as corrupt and falls back
 * to slot _a, which is why switching to _b appeared to do nothing.
 */
#define MTK_BOOT_CTRL_MAGIC   0x42414342u	/* "BCAB", Bootloader Control AB */
#define MTK_BOOT_CTRL_VERSION 1
#define MTK_BOOT_CTRL_SLOTS   2

struct mtk_slot_metadata {
	uint8_t priority : 4;
	uint8_t tries_remaining : 3;
	uint8_t successful_boot : 1;
	uint8_t verity_corrupted : 1;
	uint8_t reserved : 7;
} __attribute__((packed));

struct mtk_bootloader_control {
	char slot_suffix[4];
	uint32_t magic;
	uint8_t version;
	uint8_t nb_slot : 3;
	uint8_t recovery_tries_remaining : 3;
	uint8_t reserved0[2];
	struct mtk_slot_metadata slot_info[4];
	uint8_t reserved1[8];
	uint32_t crc32_le;
} __attribute__((packed));

int check_suffix_with_slot(const char *suffix)
{
	int slot = -1;

	if (suffix == NULL) {
		pal_log_err("[LK] input suffix is NULL\n");
		return -1;
	}

	if (!strcmp(suffix, BOOTCTRL_SUFFIX_A))
		slot = 0;
	else if (!strcmp(suffix, BOOTCTRL_SUFFIX_B))
		slot = 1;
	else
		pal_log_err("[LK] unknow slot suffix\n");

	return slot;
}

static int read_write_partition_info_backup_restore_bootctrlv1(boot_ctrl_t *bctrl ,int mode,int offset)
{
	ssize_t boot_ctrl_size;
	int ret = -1;
	boot_ctrl_size = sizeof(boot_ctrl_t);

	if (bctrl == NULL) {
		pal_log_err("[LK] read_write_partition_info failed, bctrl is NULL\n");
		return ret;
	}

	if (mode == READ_PARTITION) {

			ret = partition_read(BOOTCTR_PARTITION, (off_t)OFFSETOF_SLOT_SUFFIX + offset,
					     (u8 *)bctrl, (size_t)boot_ctrl_size);
			if (ret < 0) {
				pal_log_err("[LK] partition_read failed, ret: 0x%x\n", ret);
				return ret;
			}
	} else if (mode == WRITE_PARTITION) {

		ret = partition_write(BOOTCTR_PARTITION, (off_t)OFFSETOF_SLOT_SUFFIX + offset,
				      (u8 *)bctrl, (size_t)boot_ctrl_size);
		if (ret < 0) {
			pal_log_err("[LK] read_write_partition_info partition_write failed, unknown mode\n");
			return ret;
		}
	} else {
		pal_log_err("[LK] unknown mode, ret: 0x%x\n", ret);
		return ret;
	}

	return 0;
}


static int mtk_ab_read(struct mtk_bootloader_control *bc)
{
	int ret;

	memset(bc, 0, sizeof(*bc));
	ret = partition_read(BOOTCTR_PARTITION, (off_t)OFFSETOF_SLOT_SUFFIX,
			     (u8 *)bc, sizeof(*bc));
	if (ret < 0) {
		pal_log_err("[LK] mtk_ab_read failed, ret: 0x%x\n", ret);
		return ret;
	}
	if (bc->magic != MTK_BOOT_CTRL_MAGIC)
		return -1;
	return 0;
}

static int mtk_ab_write(struct mtk_bootloader_control *bc)
{
	int ret;

	bc->crc32_le = avb_crc32((const uint8_t *)bc,
				 sizeof(*bc) - sizeof(uint32_t));

	/*
	 * Read-modify-write the whole first 4 KiB instead of issuing a
	 * 32-byte write: this eMMC can leave a tiny write in its cache when
	 * the SoC resets right after a slot switch.
	 */
	ret = partition_read(BOOTCTR_PARTITION, 0,
			     ab_write_buf, sizeof(ab_write_buf));
	if (ret < 0) {
		pal_log_err("[LK] mtk_ab_write read failed, ret: 0x%x\n", ret);
		return ret;
	}
	memcpy(ab_write_buf + OFFSETOF_SLOT_SUFFIX, bc, sizeof(*bc));
	/* Clear the legacy boot_ctrl_t backup so set_boot_region() cannot
	 * restore it over the record we just wrote. */
	memset(ab_write_buf + OFFSETOF_SLOT_SUFFIX + sizeof(*bc), 0, 32);
	ret = partition_write(BOOTCTR_PARTITION, 0,
			      ab_write_buf, sizeof(ab_write_buf));
	if (ret < 0) {
		pal_log_err("[LK] mtk_ab_write failed, ret: 0x%x\n", ret);
		return ret;
	}
	return 0;
}

const char *get_suffix(void)
{
	struct mtk_bootloader_control bc;

	if (mtk_ab_read(&bc) == 0) {
		if (bc.slot_suffix[0] == '_' &&
		    (bc.slot_suffix[1] == 'a' || bc.slot_suffix[1] == 'b'))
			return suffix[bc.slot_suffix[1] == 'a' ? 0 : 1];
		return suffix[bc.slot_info[0].priority >=
			      bc.slot_info[1].priority ? 0 : 1];
	}

	/*
	 * No valid MTK A/B record. Keep the old AYANEO fallback: the
	 * preloader already loaded slot _a, and NULL would make LK look for
	 * unsuffixed partitions which do not exist.
	 */
	return suffix[0];
}

static int set_boot_region(int slot)
{
    int ret = -1;
    u32 boot_part = 0;
    boot_ctrl_t metadatabootctrlv1;    
	slot_metadata_t *slotp;

    part_dev_t *dev;

    dev = mt_part_get_device();
	if(slot == 1)
	{
		// restore bootctrv1
		read_write_partition_info_backup_restore_bootctrlv1(&metadatabootctrlv1,READ_PARTITION,32);
		if(metadatabootctrlv1.magic == BOOTCTRL_MAGIC){
			slotp = &metadatabootctrlv1.slot_info[1];
			slotp->successful_boot = 0;
			slotp->priority = 7;
			slotp->retry_count = 3;
			slotp->normal_boot = 1;

			slotp = &metadatabootctrlv1.slot_info[0];
            slotp->successful_boot = 0;
			slotp->priority = 0;
			slotp->retry_count = 0;
			slotp->normal_boot = 0;
			read_write_partition_info_backup_restore_bootctrlv1(&metadatabootctrlv1,WRITE_PARTITION,0);
		}
    }

    if(slot == 0) {
#if defined(MTK_EMMC_SUPPORT)
        if (dev->blkdev->type == BOOTDEV_SDMMC)
            boot_part = EMMC_PART_BOOT1;
#endif
#if defined(MTK_UFS_SUPPORT)
        if (dev->blkdev->type == BOOTDEV_UFS)
            boot_part = ATTR_B_BOOT_LUN_EN_BOOT_LU_A;
#endif
    } else if(slot == 1) {
#if defined(MTK_EMMC_SUPPORT)
        if (dev->blkdev->type == BOOTDEV_SDMMC)
            boot_part = EMMC_PART_BOOT2;
#endif
#if defined(MTK_UFS_SUPPORT)
        if (dev->blkdev->type == BOOTDEV_UFS)
            boot_part = ATTR_B_BOOT_LUN_EN_BOOT_LU_B;
#endif
    }

#if defined(MTK_EMMC_SUPPORT)
        if (dev->blkdev->type == BOOTDEV_SDMMC) {
            ret = mmc_set_boot_part(boot_part);
            return ret;
        }
#endif

#if defined(MTK_UFS_SUPPORT)
         extern struct ufs_hba g_ufs_hba;
         struct ufs_hba *hba = &g_ufs_hba;
         ret = ufs_aio_set_boot_lu(hba, boot_part);
#endif

    return ret;
}

int set_active_slot(const char *suffix)
{
	struct mtk_bootloader_control bc;
	int slot, i, ret;

	slot = check_suffix_with_slot(suffix);
	if (slot == -1) {
		pal_log_err("[LK] set_active_slot failed, slot: 0x%x\n", slot);
		return -1;
	}

	memset(&bc, 0, sizeof(bc));
	bc.slot_suffix[0] = '_';
	bc.slot_suffix[1] = (slot == 0) ? 'a' : 'b';
	bc.magic = MTK_BOOT_CTRL_MAGIC;
	bc.version = MTK_BOOT_CTRL_VERSION;
	bc.nb_slot = MTK_BOOT_CTRL_SLOTS;
	bc.recovery_tries_remaining = 0;

	for (i = 0; i < MTK_BOOT_CTRL_SLOTS; i++) {
		bc.slot_info[i].priority = (i == slot) ? 15 : 14;
		bc.slot_info[i].tries_remaining = 7;
		bc.slot_info[i].successful_boot = 0;
		bc.slot_info[i].verity_corrupted = 0;
		bc.slot_info[i].reserved = 0;
	}

	ret = mtk_ab_write(&bc);
	if (ret < 0)
		return -1;

	/*
	 * Do not touch the eMMC boot region: both BOOT1/BOOT2 carry the same
	 * preloader and the slot is selected from the slot_suffix we just
	 * wrote. mmc_set_boot_part() leaves this eMMC in a state where Linux
	 * later fails to switch back to the user area (SWITCH errors).
	 */

	return 0;
}

uint8_t get_retry_count(const char *suffix)
{
	struct mtk_bootloader_control bc;
	int slot = check_suffix_with_slot(suffix);

	if (slot == -1) {
		pal_log_err("[LK] get_retry_count failed, slot: 0x%x\n", slot);
		return 0;
	}
	if (mtk_ab_read(&bc) != 0)
		return 0;
	return bc.slot_info[slot].tries_remaining;
}

/* Return value:
    0: phone does not boot to home screen yet
    1: phone already boots to home screen
   -1: read misc partition error
*/
int get_bootup_status(const char *suffix)
{
	struct mtk_bootloader_control bc;
	int slot = check_suffix_with_slot(suffix);

	if (slot == -1) {
		pal_log_err("[LK] get_bootup_status failed, slot: 0x%x\n", slot);
		return -1;
	}
	if (mtk_ab_read(&bc) != 0)
		return -1;
	return bc.slot_info[slot].successful_boot;
}

/* Return value:
    0: slot is unbootable
    1: slot is bootable
   -1: read misc partition error
*/
int get_bootable_status(const char *suffix)
{
	struct mtk_bootloader_control bc;
	int slot = check_suffix_with_slot(suffix);

	if (slot == -1) {
		pal_log_err("[LK] get_bootable_status failed, slot: 0x%x\n", slot);
		return -1;
	}
	if (mtk_ab_read(&bc) != 0)
		return -1;
	return bc.slot_info[slot].priority > 0;
}

int increase_tries_remaining(void)
{
	struct mtk_bootloader_control bc;
	const char *sfx = get_suffix();
	int slot = check_suffix_with_slot(sfx);

	if (slot == -1) {
		pal_log_err("[LK] increase_tries_remaining failed, slot: 0x%x\n",
			    slot);
		return -1;
	}
	if (mtk_ab_read(&bc) != 0)
		return -1;

	if (bc.slot_info[slot].tries_remaining < 7 &&
	    bc.slot_info[slot].tries_remaining > 0 &&
	    !bc.slot_info[slot].successful_boot)
		bc.slot_info[slot].tries_remaining++;

	return mtk_ab_write(&bc) < 0 ? -1 : 0;
}
