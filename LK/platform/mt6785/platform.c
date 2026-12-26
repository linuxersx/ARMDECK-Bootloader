/* Copyright Statement:
*
* This software/firmware and related documentation ("MediaTek Software") are
* protected under relevant copyright laws. The information contained herein
* is confidential and proprietary to MediaTek Inc. and/or its licensors.
* Without the prior written permission of MediaTek inc. and/or its licensors,
* any reproduction, modification, use or disclosure of MediaTek Software,
* and information contained herein, in whole or in part, shall be strictly prohibited.
*/
/* MediaTek Inc. (C) 2015. All rights reserved.
*
* BY OPENING THIS FILE, RECEIVER HEREBY UNEQUIVOCALLY ACKNOWLEDGES AND AGREES
* THAT THE SOFTWARE/FIRMWARE AND ITS DOCUMENTATIONS ("MEDIATEK SOFTWARE")
* RECEIVED FROM MEDIATEK AND/OR ITS REPRESENTATIVES ARE PROVIDED TO RECEIVER ON
* AN "AS-IS" BASIS ONLY. MEDIATEK EXPRESSLY DISCLAIMS ANY AND ALL WARRANTIES,
* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE IMPLIED WARRANTIES OF
* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE OR NONINFRINGEMENT.
* NEITHER DOES MEDIATEK PROVIDE ANY WARRANTY WHATSOEVER WITH RESPECT TO THE
* SOFTWARE OF ANY THIRD PARTY WHICH MAY BE USED BY, INCORPORATED IN, OR
* SUPPLIED WITH THE MEDIATEK SOFTWARE, AND RECEIVER AGREES TO LOOK ONLY TO SUCH
* THIRD PARTY FOR ANY WARRANTY CLAIM RELATING THERETO. RECEIVER EXPRESSLY ACKNOWLEDGES
* THAT IT IS RECEIVER'S SOLE RESPONSIBILITY TO OBTAIN FROM ANY THIRD PARTY ALL PROPER LICENSES
* CONTAINED IN MEDIATEK SOFTWARE. MEDIATEK SHALL ALSO NOT BE RESPONSIBLE FOR ANY MEDIATEK
* SOFTWARE RELEASES MADE TO RECEIVER'S SPECIFICATION OR TO CONFORM TO A PARTICULAR
* STANDARD OR OPEN FORUM. RECEIVER'S SOLE AND EXCLUSIVE REMEDY AND MEDIATEK'S ENTIRE AND
* CUMULATIVE LIABILITY WITH RESPECT TO THE MEDIATEK SOFTWARE RELEASED HEREUNDER WILL BE,
* AT MEDIATEK'S OPTION, TO REVISE OR REPLACE THE MEDIATEK SOFTWARE AT ISSUE,
* OR REFUND ANY SOFTWARE LICENSE FEES OR SERVICE CHARGE PAID BY RECEIVER TO
* MEDIATEK FOR SUCH MEDIATEK SOFTWARE AT ISSUE.
*/

#include <debug.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <lk_board.h>
#include <lk_bootlog.h>
#include <video.h>
#include <dev/uart.h>
#include <arch/arm.h>
#include <arch/arm/mmu.h>
#include <arch/ops.h>
#include <target/board.h>
#include <platform/mt_reg_base.h>
#include <platform/mt_disp_drv.h>
#include <platform/disp_drv.h>
#include <platform/boot_mode.h>
#include <platform/mt_logo.h>
#include <platform/partition.h>
#include <env.h>
#include <platform/mt_gpio.h>
#include <platform/mt_pmic.h>
#include <platform/mt_pmic_dlpt.h>
#include <platform/mt_pmic_wrap_init.h>
#include <platform/mt_i2c.h>
#include <platform/mtk_key.h>
#include <platform/mtk_smi.h>
#include <platform/mt_rtc.h>
#include <platform/mt_leds.h>
#include <part_interface.h>
#include <part_status.h>
#include <platform/upmu_common.h>
#include <platform/mtk_wdt.h>
#include <platform/disp_drv_platform.h>
#include <platform/verified_boot.h>
#include <platform/sec_devinfo.h>
#include <plinfo.h>                 // for plinfo_get_brom_header_block_size()
#include <libfdt.h>
#include <mt_gic.h>                 // for platform_init_interrupts()
#include <mt_boot.h>                // for bldr_load_dtb()
#include <mtk_dcm.h>                // for mt_dcm_init()
#include <fpga_boot_argument.h>
#include <profiling.h>
#include <assert.h>
#include <platform/mt_gpt.h>		// for get_timer()
#include <sec_export.h>
#include "memory_layout.h"
#include "load_vfy_boot.h"
#include <fdt_op.h>
#include <verified_boot_common.h>
#include <platform/mtk_charger_intf.h>
#include <rsc.h>
#include <platform/gpio_init.h>
#ifdef MTK_SMC_ID_MGMT
#include "mtk_secure_api.h"
#endif
#include "mtk_dcm.h"		//for mt_dcm_init()
#ifdef MTK_EMMC_SUPPORT
#include "mmc_rpmb.h"
#endif

#define DEVAPC_TURN_ON 1

#include <platform/mt_ildo.h>


#if defined(MTK_VPU_SUPPORT)
#include <platform/mt_vpu.h>
#endif

#ifdef MTK_AB_OTA_UPDATER
#include "bootctrl.h"
#endif

#if defined(MTK_SECURITY_SW_SUPPORT)
#include "oemkey.h"
#endif
#if (defined(MTK_EMMC_SUPPORT) || defined(MTK_UFS_SUPPORT))
#include "ufs_aio_interface.h"
#endif

#ifdef MTK_CHARGER_NEW_ARCH
#include <mtk_charger.h>
#include <mtk_battery.h>
#endif

#ifdef MTK_MT6360_PMIC_SUPPORT
#include <mt6360_pmic.h>
#endif /* MTK_MT6360_PMIC_SUPPORT */

#ifdef MTK_MT6360_LDO_SUPPORT
#include <mt6360_ldo.h>
#endif /* MTK_MT6360_LDO_SUPPORT */

#ifdef MTK_SECURITY_SW_SUPPORT
extern u8 g_oemkey[OEM_PUBK_SZ];
#endif

#ifdef LK_DL_CHECK
/*block if check dl fail*/
#undef LK_DL_CHECK_BLOCK_LEVEL
#endif

extern void platform_early_init_timer();
extern void jump_da(u32 addr, u32 arg1, u32 arg2);
extern int i2c_hw_init(void);
extern int mboot_common_load_logo(unsigned long logo_addr, char* filename);
extern int sec_func_init(u64 pl_start_addr);
extern int sec_usbdl_enabled (void);
extern unsigned int crypto_hw_engine_disable(void);
extern void mtk_wdt_disable(void);
extern void boot_mode_menu_select(void);
extern int bm_sd_boot_last(void);
extern bool g_boot_menu_shown;
extern void platform_deinit_interrupts(void);
extern int mmc_get_dl_info(void);
extern int mmc_legacy_init(int);
extern void platform_clear_all_on_mux(void);
extern unsigned int crypto_hw_engine_disable(void);
extern void msdc_spm_hw_res_req_en(void);
extern void msdc_gpio_set_nc(void);
#ifdef MTK_AEE_PLATFORM_DEBUG_SUPPORT
extern void latch_lastbus_init(void);
#endif

#ifdef MTK_BATLOWV_NO_PANEL_ON_EARLY
extern kal_bool is_low_battery(kal_int32 val);
extern int hw_charging_get_charger_type(void);
#endif

#ifdef MTK_LK_REGISTER_WDT
extern void lk_register_wdt_callback(void);
#endif

void platform_uninit(void);
void config_shared_SRAM_size(void);
extern int dev_info_nr_cpu(void);
extern void mt_pll_turn_off(void);

struct mmu_initial_mapping mmu_initial_mappings[] = {

	{
		.phys = (uint64_t)0,
		.virt = (uint32_t)0,
		.size = 0x40000000,
		.flags = MMU_MEMORY_TYPE_STRONGLY_ORDERED | MMU_MEMORY_AP_P_RW_U_NA,
		.name = "mcusys"
	},
	{
		.phys = (uint64_t)MEMBASE,
		.virt = (uint32_t)MEMBASE,
		.size = ROUNDUP(MEMSIZE, SECTION_SIZE),
		.flags = MMU_MEMORY_TYPE_NORMAL_WRITE_BACK | MMU_MEMORY_AP_P_RW_U_NA,
		.name = "ram"
	},
	{
		.phys = (uint64_t)SCRATCH_ADDR,
		.virt = (uint32_t)SCRATCH_ADDR,
		.size = SCRATCH_SIZE,
		.flags = MMU_MEMORY_TYPE_NORMAL_WRITE_BACK | MMU_MEMORY_AP_P_RW_U_NA,
		.name = "download"
	},
	/* null entry to terminate the list */
	{ 0 }
};

BOOT_ARGUMENT *g_boot_arg;
BOOT_ARGUMENT boot_addr;
int g_nr_bank;
BI_DRAM bi_dram[MAX_NR_BANK];
unsigned int g_fb_base;
unsigned int g_fb_size;
#if (MTK_DUAL_DISPLAY_SUPPORT == 2)
unsigned int g_ext_fb_base;
unsigned int g_ext_fb_size;
#endif
static int g_dram_init_ret;
static unsigned int bootarg_addr;
static unsigned int bootarg_size;
extern unsigned int logo_lk_t;
extern unsigned int boot_time;

int dram_init(void)
{
	unsigned int i;
	struct boot_tag *tags;

	/* Get parameters from pre-loader. Get as early as possible
	 * The address of BOOT_ARGUMENT_LOCATION will be used by Linux later
	 * So copy the parameters from BOOT_ARGUMENT_LOCATION to LK's memory region
	 */
	g_boot_arg = &boot_addr;
	bootarg_addr = (unsigned int)((unsigned int *)BOOT_ARGUMENT_LOCATION);
	bootarg_size = 0;

	fpga_set_boot_argument((BOOT_ARGUMENT*)bootarg_addr);

	if (*(unsigned int *)BOOT_ARGUMENT_LOCATION == BOOT_ARGUMENT_MAGIC) {
		memcpy(g_boot_arg, (void*)BOOT_ARGUMENT_LOCATION, sizeof(BOOT_ARGUMENT));
		bootarg_size = sizeof(BOOT_ARGUMENT);
	} else {
		g_boot_arg->maggic_number = BOOT_ARGUMENT_MAGIC;
		for (tags = (void *)BOOT_ARGUMENT_LOCATION; tags->hdr.size; tags = boot_tag_next(tags)) {
			switch (tags->hdr.tag) {
				case BOOT_TAG_BOOT_REASON:
					g_boot_arg->boot_reason = tags->u.boot_reason.boot_reason;
					break;
				case BOOT_TAG_BOOT_MODE:
					g_boot_arg->boot_mode = tags->u.boot_mode.boot_mode;
					break;
				case BOOT_TAG_META_COM:
					g_boot_arg->meta_com_type = tags->u.meta_com.meta_com_type;
					g_boot_arg->meta_com_id = tags->u.meta_com.meta_com_id;
					g_boot_arg->meta_uart_port = tags->u.meta_com.meta_uart_port;
					g_boot_arg->meta_log_disable = tags->u.meta_com.meta_log_disable;
					g_boot_arg->fast_meta_gpio = tags->u.meta_com.fast_meta_gpio;
					break;
				case BOOT_TAG_LOG_COM:
					g_boot_arg->log_port = tags->u.log_com.log_port;
					g_boot_arg->log_baudrate = tags->u.log_com.log_baudrate;
					g_boot_arg->log_enable = tags->u.log_com.log_enable;
					g_boot_arg->log_dynamic_switch = tags->u.log_com.log_dynamic_switch;
					break;
				case BOOT_TAG_MEM:
					g_boot_arg->dram_rank_num = tags->u.mem.dram_rank_num;
					for (i = 0; i < tags->u.mem.dram_rank_num; i++) {
						g_boot_arg->dram_rank_size[i] = tags->u.mem.dram_rank_size[i];
					}
					g_boot_arg->mblock_info = tags->u.mem.mblock_info;
					g_boot_arg->orig_dram_info = tags->u.mem.orig_dram_info;
					g_boot_arg->lca_reserved_mem = tags->u.mem.lca_reserved_mem;
					g_boot_arg->tee_reserved_mem = tags->u.mem.tee_reserved_mem;
					break;
				case BOOT_TAG_MD_INFO:
					for (i = 0; i < 4; i++) {
						g_boot_arg->md_type[i] = tags->u.md_info.md_type[i];
					}
					break;
				case BOOT_TAG_BOOT_TIME:
					g_boot_arg->boot_time = tags->u.boot_time.boot_time;
					break;
				case BOOT_TAG_DA_INFO:
					memcpy(&g_boot_arg->da_info, &tags->u.da_info.da_info, sizeof(da_info_t));
					break;
				case BOOT_TAG_SEC_INFO:
					memcpy(&g_boot_arg->sec_limit, &tags->u.sec_info.sec_limit, sizeof(SEC_LIMIT));
					break;
				case BOOT_TAG_PART_NUM:
					g_boot_arg->part_num = tags->u.part_num.part_num;
					break;
				case BOOT_TAG_PART_INFO:
					g_boot_arg->part_info = tags->u.part_info.part_info;  /* only copy the pointer but the contains*/
					break;
				case BOOT_TAG_EFLAG:
					g_boot_arg->e_flag = tags->u.eflag.e_flag;
					break;
				case BOOT_TAG_DDR_RESERVE:
					g_boot_arg->ddr_reserve_enable = tags->u.ddr_reserve.ddr_reserve_enable;
					g_boot_arg->ddr_reserve_success = tags->u.ddr_reserve.ddr_reserve_success;
					g_boot_arg->ddr_reserve_ready = tags->u.ddr_reserve.ddr_reserve_ready;
					break;
				case BOOT_TAG_DRAM_BUF:
					g_boot_arg->dram_buf_size = tags->u.dram_buf.dram_buf_size;
					break;
				case BOOT_TAG_SRAM_INFO:
					g_boot_arg->non_secure_sram_addr = tags->u.sram_info.non_secure_sram_addr;
					g_boot_arg->non_secure_sram_size = tags->u.sram_info.non_secure_sram_size;
					break;
				case BOOT_TAG_PLAT_DBG_INFO:
					g_boot_arg->plat_dbg_info_max = tags->u.plat_dbg_info.info_max;
					if (g_boot_arg->plat_dbg_info_max > INFO_TYPE_MAX)
						g_boot_arg->plat_dbg_info_max = INFO_TYPE_MAX;
					for (i = 0; i < g_boot_arg->plat_dbg_info_max; i++) {
						g_boot_arg->plat_dbg_info[i].key = tags->u.plat_dbg_info.info[i].key;
						g_boot_arg->plat_dbg_info[i].base = tags->u.plat_dbg_info.info[i].base;
						g_boot_arg->plat_dbg_info[i].size = tags->u.plat_dbg_info.info[i].size;
					}
					break;
				case BOOT_TAG_PTP:
					memcpy(&g_boot_arg->ptp_volt_info, &tags->u.ptp_volt.ptp_volt_info, sizeof(ptp_info_t));
					break;
				case BOOT_TAG_EMI_INFO:
					memcpy(&(g_boot_arg->emi_info), &(tags->u.emi_info), sizeof(emi_info_t));
					break;
				case BOOT_TAG_IMGVER_INFO:
					g_boot_arg->pl_imgver_status = tags->u.imgver_info.pl_imgver_status;
					break;
				case BOOT_TAG_MAX_CPUS:
					g_boot_arg->max_cpus = tags->u.max_cpus.max_cpus;
					break;
				case BOOT_TAG_BAT_INFO:
					g_boot_arg->boot_voltage = tags->u.bat_info.boot_voltage;
					g_boot_arg->shutdown_time= tags->u.bat_info.shutdown_time;
					break;
				case BOOT_TAG_RAM_CONSOLE_INFO:
					g_boot_arg->ram_console_sram_addr = tags->u.ram_console_info.sram_addr;
					g_boot_arg->ram_console_sram_size = tags->u.ram_console_info.sram_size;
					g_boot_arg->ram_console_def_type = tags->u.ram_console_info.def_type;
					g_boot_arg->ram_console_memory_info_offset = tags->u.ram_console_info.memory_info_offset;
					break;
				case BOOT_TAG_CHR_INFO:
					g_boot_arg->charger_type = tags->u.chr_info.charger_type;
					break;
#if WITH_GZ_MD_SHAREMEM
				case BOOT_TAG_GZ_PARAM:
					g_boot_arg->gz_md_shm_pa = tags->u.gz_param.modemMteeShareMemPA;
					g_boot_arg->gz_md_shm_sz = tags->u.gz_param.modemMteeShareMemSize;
					break;
#endif
				case BOOT_TAG_SOC_ID:
					memcpy(g_boot_arg->socid, tags->u.socid.id, SOC_ID_LEN);
					break;
				default:
					break;
			}
			bootarg_size += tags->hdr.size;
		}
	}
	fpga_copy_boot_argument(g_boot_arg);

	g_nr_bank = g_boot_arg->dram_rank_num;

	if (g_nr_bank == 0 || g_nr_bank > MAX_NR_BANK) {
		g_dram_init_ret = -1;
		//dprintf(CRITICAL, "[LK ERROR] DRAM bank number is not correct!!!");
		//while (1) ;
		return -1;
	}

	return 0;
}

unsigned int platform_get_bootarg_addr(void)
{
	return bootarg_addr;
}

unsigned int platform_get_bootarg_size(void)
{
	return bootarg_size;
}

/*******************************************************
 * Routine: memory_size
 * Description: return DRAM size to LCM driver
 ******************************************************/
u32 ddr_enable_4gb(void)
{
	u32 status;
#define INFRA_MISC      (INFRACFG_AO_BASE + 0x0F00)
#define INFRA_4GB_EN    (1 << 13)
#define PERI_MISC       (PERICFG_BASE + 0x0208)
#define PERI_4GB_EN     (1 << 15)

	status = ((DRV_Reg32(INFRA_MISC) & INFRA_4GB_EN) && (DRV_Reg32(PERI_MISC) & PERI_4GB_EN)) ? 1 : 0;
	dprintf(CRITICAL, "%s() status=%u\n", __func__, status);

	return status;
}

u64 physical_memory_size(void)
{
	int i;
	unsigned long long size = 0;

	for (i = 0; i < (int)(g_boot_arg->orig_dram_info.rank_num); i++) {
		size += g_boot_arg->orig_dram_info.rank_info[i].size;
	}

	return size;
}

u32 memory_size(void)
{
	unsigned long long size = physical_memory_size();

	while (((unsigned long long)DRAM_PHY_ADDR + size) > 0x100000000ULL) {
		size -= (unsigned long long)(1024*1024*1024);
	}

	return (unsigned int)size;
}

void sw_env()
{
#ifdef LK_DL_CHECK
#if defined(MTK_EMMC_SUPPORT) || defined(MTK_UFS_SUPPORT)
	int dl_status = 0;
	dl_status = mmc_get_dl_info();
	dprintf(INFO, "mt65xx_sw_env--dl_status: %d\n", dl_status);
	if (dl_status != 0) {
		video_printf("=> TOOL DL image Fail!\n");
		dprintf(CRITICAL, "TOOL DL image Fail\n");
#ifdef LK_DL_CHECK_BLOCK_LEVEL
		dprintf(CRITICAL, "uboot is blocking by dl info\n");
		while (1) ;
#endif
	}
#endif
#endif

#ifndef MACH_FPGA_NO_DISPLAY
#ifndef USER_BUILD
	switch (g_boot_mode) {
		case META_BOOT:
			video_printf(" => META MODE\n");
			break;
		case FACTORY_BOOT:
			video_printf(" => FACTORY MODE\n");
			break;
		case RECOVERY_BOOT:
			video_printf(" => RECOVERY MODE\n");
			break;
		case SW_REBOOT:
			//video_printf(" => SW RESET\n");
			break;
		case NORMAL_BOOT:
			//if(g_boot_arg->boot_reason != BR_RTC && get_env("hibboot") != NULL && atoi(get_env("hibboot")) == 1)
			if (get_env("hibboot") != NULL && atoi(get_env("hibboot")) == 1)
				video_printf(" => HIBERNATION BOOT\n");
			else
				video_printf(" => NORMAL BOOT\n");
			break;
		case ADVMETA_BOOT:
			video_printf(" => ADVANCED META MODE\n");
			break;
		case ATE_FACTORY_BOOT:
			video_printf(" => ATE FACTORY MODE\n");
			break;
#ifdef MTK_KERNEL_POWER_OFF_CHARGING
		case KERNEL_POWER_OFF_CHARGING_BOOT:
			video_printf(" => POWER OFF CHARGING MODE\n");
			break;
		case LOW_POWER_OFF_CHARGING_BOOT:
			video_printf(" => LOW POWER OFF CHARGING MODE\n");
			break;
#endif
		case ALARM_BOOT:
			video_printf(" => ALARM BOOT\n");
			break;
		case FASTBOOT:
			video_printf(" => FASTBOOT mode...\n");
			break;
		default:
			video_printf(" => UNKNOWN BOOT\n");
	}
	return;
#endif

#ifdef USER_BUILD
	/* it's ok to display META MODE since it already verfied by preloader */
	if (g_boot_mode == META_BOOT)
		video_printf(" => META MODE\n");
	if (g_boot_mode == FASTBOOT)
		video_printf(" => FASTBOOT mode...\n");
	return;
#endif
#endif /* MACH_FPGA_NO_DISPLAY */
}

extern uint64_t ld_tt_l1[4];
void platform_init_mmu(void)
{
	/* configure available RAM banks */
	dram_init();
	/* Long-descriptor translation with lpae enable */
	arm_mmu_lpae_init();

	struct mmu_initial_mapping *m = mmu_initial_mappings;

	for (uint i = 0; i < countof(mmu_initial_mappings); i++, m++) {
		arch_mmu_map(m->phys, m->virt, m->flags, m->size);
	}

	arch_enable_mmu();  //enable mmu after setup page table to avoid cpu prefetch which may bring on emi violation
}

/******************************************************************************
******************************************************************************/
#define GPIO_BANK       (GPIO_BASE + 0x6F0)
#define TRAP_UFS_FIRST  (1U << 11) /* bit 11 0: UFS, bit 11 1: eMMC */
void init_storage(void)
{
	PROFILING_START("NAND/EMMC/UFS init");

#if (defined(MTK_EMMC_SUPPORT) || defined(MTK_UFS_SUPPORT))
    #ifdef MACH_FPGA
	#if defined(MTK_UFS_SUPPORT)
	if (ufs_lk_init())
	#endif
	#if defined(MTK_EMMC_SUPPORT)
		mmc_legacy_init(1);
	#else
		dprintf(CRITICAL, "[LK ERROR] eMMC not support!!!\n");
	#endif
    #else
	if ((DRV_Reg32(GPIO_BANK) & TRAP_UFS_FIRST) == 0){
		ufs_lk_init();
		msdc_gpio_set_nc();
	} else
		mmc_legacy_init(1);
   #endif
	/* Always enable MSDC SPM REQ bits, otherwise SPM will see msdc signal forever busy */
	msdc_spm_hw_res_req_en();
#else
#ifndef MACH_FPGA
	nand_init();
	nand_driver_test();
#endif  // MACH_FPGA
#endif  // MTK_EMMC_SUPPORT || MTK_UFS_SUPPORT

#if (defined(MTK_EMMC_SUPPORT) || defined(MTK_UFS_SUPPORT))
	if ((DRV_Reg32(GPIO_BANK) & TRAP_UFS_FIRST) == 0)
		init_rpmb_sharemem();
#endif

	PROFILING_END(); /* NAND/EMMC/UFS init */
}


/******************************************************************************
******************************************************************************/
void platform_early_init(void)
{
	PROFILING_START("platform_early_init");
#if 0	/* AYANEO: skip AEE WDT debug registration. It does an SMC and then
	 * arch_mmu_maps the returned address, which hangs this early on this
	 * device (watchdog reset before the console is up). Non-essential: it only
	 * maps an ATF crash-dump region. */
#ifdef MTK_LK_REGISTER_WDT
	lk_register_wdt_callback();
#endif
#endif

	/* initialize the uart */
	uart_init_early();

	PROFILING_START("Devinfo Init");
	init_devinfo_data();
	PROFILING_END();

	platform_init_interrupts();
	platform_early_init_timer();

#if !defined(USE_DTB_NO_DWS) && !defined(MACH_FPGA)
	mt_gpio_set_default();
#endif  // !defined(USE_DTB_NO_DWS) && !defined(MACH_FPGA)

	dprintf(SPEW, "bootarg_addr: 0x%x, bootarg_size: 0x%x\n", platform_get_bootarg_addr(), platform_get_bootarg_size());

	if (g_dram_init_ret < 0) {
		dprintf(CRITICAL, "[LK ERROR] DRAM bank number is not correct!!!\n");
		while (1) ;
	}

	//i2c_v1_init();
	PROFILING_START("WDT Init");
	mtk_wdt_init();
	PROFILING_END();

	//i2c init
	i2c_hw_init();

#ifdef MACH_FPGA
	mtk_timer_init();  // GPT4 will be initialized at PL after
	mtk_wdt_disable();  // WDT will be triggered when uncompressing linux image on FPGA
#endif
	pwrap_init_lk();

#if !defined(MACH_FPGA) && !defined(NO_PMIC)
	PROFILING_START("pmic_init");
	pmic_init();
	PROFILING_END();
#endif  // !defined(MACH_FPGA) && !defined(NO_PMIC)
	PROFILING_END(); /* platform_early_init */

#ifdef MTK_MT6360_PMIC_SUPPORT
    PROFILING_START("mt6360_pmic");
	mt6360_pmic_i2c_probe();
	PROFILING_END();
#endif /* MTK_MT6360_PMIC_SUPPORT */

#ifdef MTK_MT6360_LDO_SUPPORT
	PROFILING_START("mt6360_ldo");
	mt6360_ldo_i2c_probe();
	PROFILING_END();
#endif /* MTK_MT6360_LDO_SUPPORT */

}

extern void mt65xx_bat_init(void);
extern bool mtk_bat_allow_backlight_enable(void);
#if defined (MTK_KERNEL_POWER_OFF_CHARGING)

int kernel_charging_boot(void)
{
	if ((g_boot_mode == KERNEL_POWER_OFF_CHARGING_BOOT || g_boot_mode == LOW_POWER_OFF_CHARGING_BOOT) && upmu_is_chr_det() == KAL_TRUE) {
		dprintf(INFO,"[%s] Kernel Power Off Charging with Charger/Usb \n", __func__);
		return  1;
	} else if ((g_boot_mode == KERNEL_POWER_OFF_CHARGING_BOOT || g_boot_mode == LOW_POWER_OFF_CHARGING_BOOT) && upmu_is_chr_det() == KAL_FALSE) {
		dprintf(INFO,"[%s] Kernel Power Off Charging without Charger/Usb \n", __func__);
		return -1;
	} else
		return 0;
}
#endif

static void lk_vb_init(void)
{
#ifdef MTK_SECURITY_SW_SUPPORT
	u64 pl_start_addr = 0;
#ifdef MTK_VER_SIMPLE_TEST
	u32 ret = 0;
	ret = sec_mtk_internal_ver_test(MTK_VER_SIMPLE_TEST);
	if (ret)
		assert(0);
#endif

#ifdef MTK_OTP_FRAMEWORK_V2
	enable_anti_rollback_v2_framework();
#endif

	plinfo_get_brom_header_block_size(&pl_start_addr);

	PROFILING_START("Security init");
	/* initialize security library */
	sec_func_init(pl_start_addr);
	seclib_set_oemkey(g_oemkey, OEM_PUBK_SZ);
	PROFILING_END();
#endif
}

static void lk_vb_vfy_logo(void)
{
#ifdef MTK_SECURITY_SW_SUPPORT
	/*  bypass logo vfy in fast meta mode */
	if(g_boot_mode == META_BOOT)
		return;

	PROFILING_START("logo verify");
	/*Verify logo before use it*/
	if (0 != img_auth_stor("logo", "logo", 0x0)) {
		extern int g_force_fastboot;

		dprintf(CRITICAL, "logo verify failed, skip display and enter fastboot\n");
		g_force_fastboot = 1;
		g_boot_mode = FASTBOOT;
		return;
	}

	PROFILING_END();
#endif
}

/* ---------------- boot failure guard ----------------
 * 在显示初始化前把“正在启动”写入 misc 最后 4KB；显示初始化成功后清除。
 * 如果下一次启动发现上一次没清掉，说明显示/面板初始化把 LK 搞崩了，
 * 这次就跳过显示初始化，直接进 fastboot（不再回 preloader 循环）。
 * 同时把驱动读到的面板 ID 存在这里，崩溃后还能在 fastboot 里读出来。
 */
struct lk_bg_rec {
	u32 magic;
	u32 count;
	u32 panel_id;
	u32 valid;
};

#define LK_BG_MAGIC	0x4C4B4247u	/* "LKGB" */

static int lk_bg_prev_failed;
static u32 lk_bg_saved_panel_id;
int g_force_fastboot;
extern int g_disp_init_failed;

static int lk_bg_read(struct lk_bg_rec *r)
{
	u64 sz;

	if (partition_exists("misc") != PART_OK)
		return -1;
	sz = partition_get_size_by_name("misc");
	if (sz < 0x2000)
		return -1;
	if (partition_read("misc", sz - 0x1000, (u8 *)r, sizeof(*r)) != (ssize_t)sizeof(*r))
		return -1;
	return 0;
}

static int lk_bg_write(struct lk_bg_rec *r)
{
	u64 sz;

	if (partition_exists("misc") != PART_OK)
		return -1;
	sz = partition_get_size_by_name("misc");
	if (sz < 0x2000)
		return -1;
	if (partition_write("misc", sz - 0x1000, (u8 *)r, sizeof(*r)) != (ssize_t)sizeof(*r))
		return -1;
	return 0;
}

void lk_boot_guard_begin(void)
{
	struct lk_bg_rec r;
	u32 next = 1;
	int had = 0;

	memset(&r, 0, sizeof(r));
	if (lk_bg_read(&r) == 0) {
		had = (r.magic == LK_BG_MAGIC && r.valid) ? 1 : 0;
		if (had && r.count > 0) {
			lk_bg_prev_failed = 1;
			lk_bg_saved_panel_id = r.panel_id;
		}
		next = had ? r.count + 1 : 1;
	}

	memset(&r, 0, sizeof(r));
	r.magic = LK_BG_MAGIC;
	r.count = next;
	r.valid = 1;
	lk_bg_write(&r);
}

int lk_boot_guard_failed(void)
{
	return lk_bg_prev_failed;
}

void lk_boot_guard_success(void)
{
	struct lk_bg_rec r;

	memset(&r, 0, sizeof(r));
	lk_bg_write(&r);
}

void lk_boot_guard_set_panel_id(u32 id)
{
	struct lk_bg_rec r;

	if (lk_bg_read(&r) == 0 && r.magic == LK_BG_MAGIC) {
		r.panel_id = id;
		r.valid = 1;
		lk_bg_write(&r);
	}
}

u32 lk_boot_guard_get_panel_id(void)
{
	return lk_bg_saved_panel_id;
}

/* 上一次启动留下的失败计数（0 = 干净）。仅用于 fastboot 诊断。 */
u32 lk_boot_guard_peek_count(void)
{
	struct lk_bg_rec r;

	if (lk_bg_read(&r) != 0 || r.magic != LK_BG_MAGIC)
		return 0;
	return r.valid ? r.count : 0;
}


/* 首选 LCM 驱动名：在第一次 disp_lcm_probe 之前就要确定，否则双驱动
 * 会走“逐个候选初始化 DSI 路径”的探测，在不匹配的面板上崩溃。 */
const char *g_preferred_lcm_name;
/* 面板锁定记录里读出的驱动名（g_preferred_lcm_name 指向这里） */
static char lk_panel_locked_name[LK_PANEL_NAME];

static void *lk_memmem(const void *hay, size_t hlen, const void *needle, size_t nlen)
{
	const u8 *h = hay;
	size_t i;

	if (nlen == 0 || hlen < nlen)
		return NULL;
	for (i = 0; i + nlen <= hlen; i++)
		if (!memcmp(h + i, needle, nlen))
			return (void *)(h + i);
	return NULL;
}

/*
 * proinfo 序列号前缀 → 面板驱动
 * 新增机型/面板：在这里加一行即可（前缀区分大小写）。
 */
struct lk_proinfo_panel {
	const char *prefix;
	const char *lcm_name;
};

static const struct lk_proinfo_panel lk_proinfo_panel_table[] = {
	{ "BW02", "st7703_hd720_lcm_drv" },      /* AYANEO Pocket Air Mini */
	{ "BW03", "st7123p_hd640_boe_lcm_drv" }, /* Konkr Pocket Advance */
};

/*
 * dtbo 里 panel compatible 关键字 → 面板驱动
 * 按表顺序匹配，所以有包含关系时把更具体的放前面。
 */
struct lk_dtbo_panel {
	const char *match;
	const char *lcm_name;
};

static const struct lk_dtbo_panel lk_dtbo_panel_table[] = {
	{ "st7123", "st7123p_hd640_boe_lcm_drv" },
	{ "st7703", "st7703_hd720_lcm_drv" },
};

#define LK_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define LK_DEFAULT_LCM   "st7123p_hd640_boe_lcm_drv"

static const char *lk_proinfo_lookup_panel(const char *sn)
{
	size_t i;

	for (i = 0; i < LK_ARRAY_SIZE(lk_proinfo_panel_table); i++) {
		const char *prefix = lk_proinfo_panel_table[i].prefix;

		if (!strncmp(sn, prefix, strlen(prefix)))
			return lk_proinfo_panel_table[i].lcm_name;
	}
	return NULL;
}

static const char *lk_dtbo_lookup_panel(const u8 *buf, size_t len)
{
	size_t i;

	for (i = 0; i < LK_ARRAY_SIZE(lk_dtbo_panel_table); i++) {
		const char *match = lk_dtbo_panel_table[i].match;

		if (lk_memmem(buf, len, match, strlen(match)))
			return lk_dtbo_panel_table[i].lcm_name;
	}
	return NULL;
}

static const char *lk_detect_panel_name(void)
{
	char sn[64];
	static u8 dtbo[0x4000];	/* 16KB，dtbo 的 panel 节点在很前面 */
	const char *parts[] = { "dtbo_a", "dtbo_b" };
	const char *name;
	size_t i;

	/* 1) proinfo 序列号前缀 */
	memset(sn, 0, sizeof(sn));
	if (partition_exists("proinfo") == PART_OK &&
	    partition_read("proinfo", 0, (u8 *)sn, sizeof(sn) - 1) > 0) {
		name = lk_proinfo_lookup_panel(sn);
		if (name)
			return name;
	}

	/* 2) dtbo 里的 panel compatible */
	for (i = 0; i < LK_ARRAY_SIZE(parts); i++) {
		u64 sz;
		ssize_t n;

		if (partition_exists(parts[i]) != PART_OK)
			continue;
		sz = partition_get_size_by_name(parts[i]);
		if (sz == 0 || sz == (u64)-1)
			continue;
		if (sz > sizeof(dtbo))
			sz = sizeof(dtbo);
		n = partition_read(parts[i], 0, dtbo, sz);
		if (n <= 0)
			continue;
		name = lk_dtbo_lookup_panel(dtbo, n);
		if (name)
			return name;
	}

	/* 3) 默认 */
	return LK_DEFAULT_LCM;
}


void platform_init(void)
{
	bool bearly_backlight_on = false;
	bool bPanelLocked = false;
	int logo_size;

	PROFILING_START("platform_init");
	dprintf(CRITICAL, "platform_init()\n");

	init_storage();
	lk_vb_init();

	/* 读取上一次启动留下的标记：只有"显示初始化过程中崩掉"才会留下它。
	 * 这里只读不写 —— 写标记挪到 mt_disp_init() 之前（见下面），
	 * 这样正常关机/刷写/在菜单里断电都不会被误判成显示失败。 */
	g_force_fastboot = lk_boot_guard_failed();
	if (g_force_fastboot) {
		/* 保护只拦截这一次：立刻清掉标记，让下一次启动重新尝试显示初始化，
		 * 避免一次中断就把机器永久卡在 fastboot（旧逻辑会一路累积 count）。 */
		lk_boot_guard_success();
		/* 后续所有 g_boot_mode 判断都按 fastboot 走，避免 usb2jtag 等分支 */
		g_boot_mode = FASTBOOT;
		g_preferred_lcm_name = NULL;
		dprintf(CRITICAL, "boot guard: previous display init failed, one-shot fastboot (guard cleared for next boot)\n");
	} else {
		/* 面板锁定：首次成功初始化后记住命中的 LCM 驱动，之后直接复用，
		 * 跳过逐个候选探测（多候选探测本身可能在不匹配的面板上崩溃）。 */
		char locked_name[LK_PANEL_NAME];

		if (lk_panel_rec_read(locked_name, sizeof(locked_name), NULL) == 0) {
			snprintf(lk_panel_locked_name, sizeof(lk_panel_locked_name),
				 "%s", locked_name);
			g_preferred_lcm_name = lk_panel_locked_name;
			bPanelLocked = true;
			dprintf(CRITICAL, "panel lock: using recorded lcm '%s'\n",
				g_preferred_lcm_name);
		} else {
			/* 在第一次 disp_lcm_probe 之前确定面板驱动 */
			g_preferred_lcm_name = lk_detect_panel_name();
			dprintf(CRITICAL, "panel detect: %s\n", g_preferred_lcm_name);
		}
	}

	extern void dummy_ap_entry(void)__attribute__((weak)); /* This is empty function for normal load */
	if (dummy_ap_entry)
		dummy_ap_entry();

#ifdef MTK_AB_OTA_UPDATER
	/* get A/B system parameter before load dtb from boot image */
	get_AB_OTA_param();
#endif
	/*
	 * RSC initialize. It must be done before load device tree.
	 * rsc_init will ectract DTBO index, which will be used in device
	 * tree overlay, from PARA partition
	 */
	rsc_init();

	/* The device tree should be loaded as early as possible. */
	load_device_tree();

	/* check doe settings to see if wdt needs to be disabled */
	mtk_wdt_doe_setup();

#if defined(USE_DTB_NO_DWS) && !defined(MACH_FPGA)
	mt_gpio_set_default();
#endif  // defined(USE_DTB_NO_DWS) && !defined(MACH_FPGA)

#ifndef MACH_FPGA
	PROFILING_START("led init");
	leds_init();
	PROFILING_END();
#endif // MACH_FPGA

#ifdef MTK_KERNEL_POWER_OFF_CHARGING
	if ((g_boot_arg->boot_reason == BR_USB) && (upmu_is_chr_det() == KAL_FALSE)) {
		dprintf(INFO, "[%s] Unplugged Charger/Usb between Pre-loader and Uboot in Kernel Charging Mode, Power Off \n", __func__);
		mt_power_off();
	}
#endif // MTK_KERNEL_POWER_OFF_CHARGING

	PROFILING_START("ENV init");
	env_init();
	print_env();
	PROFILING_END();


	if (!g_force_fastboot) {
		/* initialize the frame buffer information */
		g_fb_size = mt_disp_get_vram_size();
#if (MTK_DUAL_DISPLAY_SUPPORT == 2)
		g_ext_fb_size = mt_disp_get_ext_vram_size();
#endif
		g_fb_base = mblock_reserve_ext(&g_boot_arg->mblock_info, g_fb_size, 0x10000, (u64)0x7ed90000 + g_fb_size, 0, "framebuffer");
#if (MTK_DUAL_DISPLAY_SUPPORT == 2)
		g_ext_fb_base = mblock_reserve_ext(&g_boot_arg->mblock_info, g_ext_fb_size, 0x10000, 0x80000000, 0, "framebuffer_ext");

		if (!g_fb_base) {
			dprintf(CRITICAL, "reserve framebuffer failed\n");
		}
#if (MTK_DUAL_DISPLAY_SUPPORT == 2)
		if (!g_ext_fb_base) {
			dprintf(CRITICAL, "reserve framebuffer_ext failed\n");
		}
#endif
#endif

		dprintf(CRITICAL, "FB base = 0x%x, FB size = 0x%x (%d)\n", g_fb_base, g_fb_size, g_fb_size);
#if (MTK_DUAL_DISPLAY_SUPPORT == 2)
		dprintf(CRITICAL, "EXT_FB base = 0x%x, EXT_FB size = 0x%x (%d)\n", g_ext_fb_base, g_ext_fb_size, g_ext_fb_size);
#endif
	} else {
		/* 上次启动失败：不要 probe LCM / 预留 framebuffer，fastboot 不需要显示 */
		g_fb_size = 0;
		g_fb_base = 0;
#if (MTK_DUAL_DISPLAY_SUPPORT == 2)
		g_ext_fb_size = 0;
		g_ext_fb_base = 0;
#endif
		dprintf(CRITICAL, "boot guard: skip framebuffer reservation (fastboot)\n");
	}

#ifndef MACH_FPGA
#ifdef MTK_SMI_SUPPORT
	/* write SMI non on-the-fly register before DISP init */
	smi_apply_register_setting();
#endif
#endif

#ifndef MACH_FPGA_NO_DISPLAY
	if (g_force_fastboot) {
		/* 上次显示初始化失败：跳过显示，直接进 fastboot */
	} else {
		PROFILING_START("disp init");
		/* 真正有风险的动作前才落标记：崩在这里才会被下一次启动发现，
		 * 正常关机/刷写在没走到这一步之前不会留下任何痕迹。 */
		lk_boot_guard_begin();
		mt_disp_init((void *)g_fb_base);
#if (MTK_DUAL_DISPLAY_SUPPORT == 2)
		mt_ext_disp_init((void *)g_ext_fb_base);
#endif
		PROFILING_END();

		if (g_disp_init_failed) {
			/* 初始化失败：清掉面板锁定记录，下次启动重新全量探测，
			 * 避免"记错面板 → 永久黑屏"。 */
			lk_panel_rec_clear();
			g_force_fastboot = 1;
			g_boot_mode = FASTBOOT;
			dprintf(CRITICAL, "disp init failed, panel lock cleared, enter fastboot\n");
		} else {
			PROFILING_START("vedio init");
			drv_video_init();
			PROFILING_END();

			/* 首次初始化成功：锁定当前面板驱动，之后启动直接复用 */
			if (!bPanelLocked && g_preferred_lcm_name && g_preferred_lcm_name[0]) {
				extern unsigned int g_lk_panel_id;

				if (lk_panel_rec_write(g_preferred_lcm_name, g_lk_panel_id) == 0)
					dprintf(CRITICAL, "panel lock: recorded lcm '%s' id %08x\n",
						g_preferred_lcm_name, g_lk_panel_id);
			}

			/* 显示初始化成功，清除启动失败标记 */
			lk_boot_guard_success();
		}
	}
#endif /* MACH_FPGA_NO_DISPLAY */

	/*for kpd pmic mode setting*/
	set_kpd_pmic_mode();

#ifndef MACH_FPGA
	PROFILING_START("boot mode select");

#if !defined(NO_BOOT_MODE_SEL)
	if (!g_force_fastboot)
		boot_mode_select();
#endif

#ifdef MTK_USB2JTAG_SUPPORT
	if (g_boot_mode != FASTBOOT) {
		extern void usb2jtag_init(void);
		usb2jtag_init();
	}
#endif

#ifdef MTK_AEE_PLATFORM_DEBUG_SUPPORT
	/* init lastbus: MUST call after kedump (in boot_mode_select) */
	latch_lastbus_init();
#endif

	PROFILING_END(); /* boot mode select */
#endif /*MACH_FPGA */

	if (!g_force_fastboot)
		lk_vb_vfy_logo();

#ifndef MACH_FPGA_NO_DISPLAY
	/*  fast meta mode */
	if(g_boot_mode != META_BOOT){
	if (!g_force_fastboot) {
		PROFILING_START("load_logo");
		logo_size = mboot_common_load_logo((unsigned long)mt_get_logo_db_addr_pa(), "logo");
		if (logo_size > LK_LOGO_MAX_SIZE) {
			dprintf(CRITICAL, "logo size %d exceeds %d, enter fastboot\n",
				logo_size, LK_LOGO_MAX_SIZE);
			g_force_fastboot = 1;
			g_boot_mode = FASTBOOT;
		}
		PROFILING_END();
	}
	} else {
		/* Indicate logo lib that logo partition is not loaded */
		enable_logo(0);
	}
#endif // MACH_FPGA_NO_DISPLAY

	/*Show download logo & message on screen */
	if (!g_force_fastboot && g_boot_arg->boot_mode == DOWNLOAD_BOOT) {
		dprintf(CRITICAL, "[LK] boot mode is DOWNLOAD_BOOT\n");

#ifndef MACH_FPGA_NO_DISPLAY
		PROFILING_START("show logo");
		mt_disp_show_boot_logo();
		PROFILING_END();
#endif
		video_printf(" => Downloading...\n");
		dprintf(CRITICAL, "enable backlight after show bootlogo! \n");
#ifndef MACH_FPGA
		PROFILING_START("backlight");
		mt65xx_backlight_on();
		PROFILING_END();
#endif
#ifndef MACH_FPGA_NO_DISPLAY
		/* pwm need display sof */
		PROFILING_START("disp update");
		mt_disp_update(0, 0, CFG_DISPLAY_WIDTH, CFG_DISPLAY_HEIGHT);
		PROFILING_END();
#endif
		logo_lk_t = ((unsigned int)get_timer(boot_time));
		PROFILING_START("disable wdt, l2, cache, mmu");
		mtk_wdt_disable(); //Disable wdt before jump to DA
		platform_uninit();
#ifdef HAVE_CACHE_PL310
		l2_disable();
#endif
		arch_disable_cache(UCACHE);
		arch_disable_mmu();
#ifdef ENABLE_L2_SHARING
		config_shared_SRAM_size();
#endif
		PROFILING_END();
		jump_da(g_boot_arg->da_info.addr, g_boot_arg->da_info.arg1, g_boot_arg->da_info.arg2);
	}
#ifdef MTK_KERNEL_POWER_OFF_CHARGING
	else if (!g_force_fastboot && g_boot_mode != ALARM_BOOT && g_boot_mode != FASTBOOT && g_boot_mode != KERNEL_POWER_OFF_CHARGING_BOOT && g_boot_mode != LOW_POWER_OFF_CHARGING_BOOT && mtk_bat_allow_backlight_enable()) {
#ifndef MACH_FPGA_NO_DISPLAY
		/*  fast meta mode */
		if(g_boot_mode != META_BOOT){
			PROFILING_START("show logo");
			mt_disp_show_boot_logo();
			PROFILING_END();
		}
#endif // MACH_FPGA_NO_DISPLAY

#ifndef MACH_FPGA
		PROFILING_START("backlight");
		mt65xx_backlight_on();
		PROFILING_END(); /* backlight */
#endif // MACH_FPGA

#ifndef MACH_FPGA_NO_DISPLAY
	/*  fast meta mode */
		if(g_boot_mode != META_BOOT){
			PROFILING_START("disp update");
			mt_disp_update(0, 0, CFG_DISPLAY_WIDTH, CFG_DISPLAY_HEIGHT);
			PROFILING_END();
		}
#endif // MACH_FPGA_NO_DISPLAY
		bearly_backlight_on = true;
		dprintf(INFO, "backlight enabled before battery init\n");
		logo_lk_t = ((unsigned int)get_timer(boot_time));
	}
#endif  // MTK_KERNEL_POWER_OFF_CHARGING

	PROFILING_START("battery init");
#ifndef MACH_FPGA
#if !defined(NO_PLL_TURN_OFF)
	mt_pll_turn_off();
#endif  // !defined(NO_PLL_TURN_OFF)
#if !defined(NO_DCM)
	if (mt_dcm_init())
		dprintf(CRITICAL, "mt_dcm_init fail\n");
#endif  // !defined(NO_DCM)

#if !defined(NO_BAT_INIT)
#ifdef MTK_CHARGER_NEW_ARCH
	PROFILING_START("charger init");
	mtk_charger_init();
	PROFILING_END(); /* charger init */

	PROFILING_START("DLPT init");
	pmic_dlpt_init();
	PROFILING_END(); /* dlpt init */

	PROFILING_START("check sw_ocv");
	check_sw_ocv();
	PROFILING_END(); /* battery check sw_ocv */

	PROFILING_START("charger start");
	mtk_charger_start();
	PROFILING_END(); /* charger start */

	PROFILING_START(" DLPT get imix");
	get_dlpt_imix_r();
	PROFILING_END(); /* DLPT get imix */

#else
	mt65xx_bat_init();
#endif  // MTK_CHARGER_NEW_ARCH
#endif  // !defined(NO_BAT_INIT)
#endif  // MACH_FPGA
	PROFILING_END(); /* battery init */

#ifndef CFG_POWER_CHARGING
	PROFILING_START("RTC boot check Init");
	/* NOTE: if define CFG_POWER_CHARGING, will rtc_boot_check() in mt65xx_bat_init() */
	rtc_boot_check(false);
	PROFILING_END();
#endif // CFG_POWER_CHARGING

	if (!g_force_fastboot) {
#ifdef MTK_KERNEL_POWER_OFF_CHARGING
	if (kernel_charging_boot() == 1) {
		PROFILING_START("show logo");
#ifdef MTK_BATLOWV_NO_PANEL_ON_EARLY
		CHARGER_TYPE CHR_Type_num = CHARGER_UNKNOWN;
		CHR_Type_num = hw_charging_get_charger_type();
		if ((g_boot_mode != LOW_POWER_OFF_CHARGING_BOOT) ||
		        ((CHR_Type_num != STANDARD_HOST) && (CHR_Type_num != NONSTANDARD_CHARGER))) {
#endif // MTK_BATLOWV_NO_PANEL_ON_EARLY
			mt_disp_power(TRUE);
#ifndef MACH_FPGA_NO_DISPLAY
			mt_disp_show_low_battery();
#endif
			mt65xx_leds_brightness_set(6, 110);
#ifdef MTK_BATLOWV_NO_PANEL_ON_EARLY
		}
#endif
		PROFILING_END();
	} else if (g_boot_mode != KERNEL_POWER_OFF_CHARGING_BOOT && g_boot_mode != LOW_POWER_OFF_CHARGING_BOOT) {
	/*  fast meta mode */
		if(g_boot_mode != META_BOOT)
			if (g_boot_mode != ALARM_BOOT && (g_boot_mode != FASTBOOT) && !bearly_backlight_on) {
#ifndef MACH_FPGA_NO_DISPLAY
				PROFILING_START("show logo");
				mt_disp_show_boot_logo();
				PROFILING_END();
#endif
			}
	}
#else // MTK_KERNEL_POWER_OFF_CHARGING
	/*  fast meta mode */
	if(g_boot_mode != META_BOOT)
		if (g_boot_mode != ALARM_BOOT && (g_boot_mode != FASTBOOT) && !bearly_backlight_on) {
#ifndef MACH_FPGA_NO_DISPLAY
			PROFILING_START("show logo");
			mt_disp_show_boot_logo();
			PROFILING_END(); /* show logo */
#endif
	}
#endif // MTK_KERNEL_POWER_OFF_CHARGING

#ifdef MTK_BATLOWV_NO_PANEL_ON_EARLY
	if (!is_low_battery(0)) {
#endif
#ifndef MACH_FPGA
		PROFILING_START("backlight");
		mt65xx_backlight_on();
		PROFILING_END(); /* backlight */
#endif
		//pwm need display sof
#ifndef MACH_FPGA_NO_DISPLAY
		PROFILING_START("display update");
		mt_disp_update(0, 0, CFG_DISPLAY_WIDTH, CFG_DISPLAY_HEIGHT);
		PROFILING_END();
		if (!bearly_backlight_on)
			logo_lk_t = ((unsigned int)get_timer(boot_time));
#endif
#ifdef MTK_BATLOWV_NO_PANEL_ON_EARLY
	}
#endif
	} else {
		dprintf(CRITICAL, "boot guard: skip low-battery/backlight/display update (fastboot)\n");
	}

#if ILDO_ENABLE
	ildo_init();
#endif

#ifndef MACH_FPGA
	if (!g_force_fastboot) {
		PROFILING_START("sw_env");
		sw_env();
		PROFILING_END();
	}

	/*
	 * 自动启动「上次启动」：放在正常 Android 平台初始化完成之后，
	 * 复用启动选项的 sd_prepare()/sd_boot()。成功不返回；失败时
	 * bm_sd_boot_last() 已弹窗，这里进 LK 菜单兜底。
	 */
	{
		struct lk_settings s;

		lk_settings_read(&s);
		lk_bootlog_set_enabled(s.debug_log);

		if (!g_force_fastboot && g_boot_mode == NORMAL_BOOT &&
		    !g_boot_menu_shown && s.auto_boot == LK_AUTO_LAST_SD) {
			dprintf(CRITICAL, "[BOOT] auto boot: last entry\n");
			mtk_wdt_disable();
			mt65xx_backlight_on();
			lk_board_read();
			(void)bm_sd_boot_last();

			dprintf(CRITICAL, "[BOOT] last entry unavailable, entering menu\n");
			mt65xx_backlight_on();
			boot_mode_menu_select();
			mtk_wdt_init();
		}

		if (!g_force_fastboot && g_boot_mode == NORMAL_BOOT &&
		    s.debug_log)
			lk_bootlog_enable();
	}
#endif
	PROFILING_END(); /* platform_init */
}

void platform_uninit(void)
{
#ifndef MACH_FPGA
	leds_deinit();
	platform_clear_all_on_mux();
#endif
	platform_deinit_interrupts();
	return;
}

#ifdef ENABLE_L2_SHARING
#define ADDR_CA7L_CACHE_CONFIG_MP(x) (CA7MCUCFG_BASE + 0x200 * x)
#define L2C_SIZE_CFG_OFFSET  8
#define L2C_SHARE_EN_OFFSET  12
/* 4'b1111: 2048KB(not support)
 * 4'b0111: 1024KB(not support)
 * 4'b0011: 512KB
 * 4'b0001: 256KB
 * 4'b0000: 128KB (not support)
 */

int is_l2_need_config(void)
{
	volatile unsigned int cache_cfg, addr;

	addr = ADDR_CA7L_CACHE_CONFIG_MP(0);
	cache_cfg = DRV_Reg32(addr);
	cache_cfg = cache_cfg >> L2C_SIZE_CFG_OFFSET;

	/* only read 256KB need to be config.*/
	if ((cache_cfg &(0x7)) == 0x1) {
		return 1;
	}
	return 0;
}

void cluster_l2_share_enable(int cluster)
{
	volatile unsigned int cache_cfg, addr;

	addr = ADDR_CA7L_CACHE_CONFIG_MP(cluster);
	/* set L2C size to 256KB */
	cache_cfg = DRV_Reg32(addr);
	cache_cfg &= (~0x7) << L2C_SIZE_CFG_OFFSET;
	cache_cfg |= 0x1 << L2C_SIZE_CFG_OFFSET;

	/* enable L2C_share_en. Sram only for other to use*/
	cache_cfg |= (0x1 << L2C_SHARE_EN_OFFSET);
	DRV_WriteReg32(addr, cache_cfg);
}

void cluster_l2_share_disable(int cluster)
{
	volatile unsigned int cache_cfg, addr;

	addr = ADDR_CA7L_CACHE_CONFIG_MP(cluster);
	/* set L2C size to 512KB */
	cache_cfg = DRV_Reg32(addr);
	cache_cfg &= (~0x7) << L2C_SIZE_CFG_OFFSET;
	cache_cfg |= 0x3 << L2C_SIZE_CFG_OFFSET;
	DRV_WriteReg32(addr, cache_cfg);

	/* disable L2C_share_en. Sram only for cpu to use*/
	cache_cfg &= ~(0x1 << L2C_SHARE_EN_OFFSET);
	DRV_WriteReg32(addr, cache_cfg);
}

/* config L2 cache and sram to its size */
void config_L2_size(void)
{
	int cluster;

	if (is_l2_need_config()) {
		/*
		 * Becuase mcu config is protected.
		 * only can write in secutity mode
		 */

		if (dev_info_nr_cpu() == 6) {
			cluster_l2_share_disable(0);
			cluster_l2_share_enable(1);
		}

		else {
			for (cluster = 0; cluster < 2; cluster++) {
				cluster_l2_share_disable(cluster);
			}
		}
	}
}

/* config SRAM back from L2 cache for DA relocation */
void config_shared_SRAM_size(void)
{
	int cluster;

	if (is_l2_need_config()) {
		/*
		 * Becuase mcu config is protected.
		 * only can write in secutity mode
		 */

		for (cluster = 0; cluster < 2; cluster++) {
			cluster_l2_share_enable(cluster);
		}
	}
}
#endif


void platform_sec_post_init(void)
{
	unsigned int ret = 0;
	ret = crypto_hw_engine_disable();
	if (ret) {
		dprintf(CRITICAL, "[SEC] crypto engine HW disable fail\n");
	}
	/* Lock Device APC in LK */
	dprintf(CRITICAL, "[DEVAPC] sec_post_init\n");

#if DEVAPC_TURN_ON
	dprintf(CRITICAL, "[DEVAPC] platform_sec_post_init - SMC call to ATF from LK\n");
#ifdef MTK_SMC_ID_MGMT
	mt_secure_call(MTK_SIP_LK_DAPC_INIT, 0, 0, 0, 0);
#else
	mt_secure_call(0x82000101, 0, 0, 0);
#endif
#endif

}

u32 get_devinfo_with_index(u32 index)
{
	return internal_get_devinfo_with_index(index);
}

int platform_skip_hibernation(void)
{
	switch (g_boot_arg->boot_reason) {
#if 0 // let schedule power on to go hiberantion bootup process
		case BR_RTC:
#endif
		case BR_WDT:
		case BR_WDT_BY_PASS_PWK:
		case BR_WDT_SW:
		case BR_WDT_HW:
			return 1;
	}

	return 0;
}

int is_meta_log_disable(void)
{
	return g_boot_arg->meta_log_disable;
}

