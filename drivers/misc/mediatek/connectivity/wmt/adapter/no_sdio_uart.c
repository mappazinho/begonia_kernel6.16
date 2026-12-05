// SPDX-License-Identifier: GPL-2.0
/* The SDIO and UART combo-chip transports are not built: MT6785 consys talks over BTIF */
#include <linux/errno.h>
#include "hif_sdio.h"
#include "stp_sdio.h"
#include "wmt_dev.h"

MTK_WCN_STP_SDIO_HIF_INFO g_stp_sdio_host_info;

int mtk_wcn_hif_sdio_drv_init(VOID) { return 0; }
int mtk_wcn_hif_sdio_driver_exit(VOID) { return 0; }
int mtk_wcn_stp_sdio_drv_init(VOID) { return 0; }
int mtk_wcn_stp_sdio_drv_exit(VOID) { return 0; }
int mtk_wcn_stp_uart_drv_init(VOID) { return 0; }
int mtk_wcn_stp_uart_drv_exit(VOID) { return 0; }

INT32 mtk_wcn_hif_sdio_update_cb_reg(INT32 (*ts_update)(VOID)) { return 0; }
INT32 mtk_wcn_hif_sdio_wmt_control(WMT_SDIO_FUNC_TYPE func_type, MTK_WCN_BOOL is_on) { return -ENODEV; }
INT32 mtk_wcn_hif_sdio_f0_readb(MTK_WCN_HIF_SDIO_CLTCTX ctx, UINT32 offset, PUINT8 pvb) { return -ENODEV; }

INT32 stp_sdio_rw_retry(ENUM_STP_SDIO_HIF_TYPE_T type, UINT32 retry_limit,
		MTK_WCN_HIF_SDIO_CLTCTX clt_ctx, UINT32 offset, PUINT32 pData, UINT32 len)
{
	return -ENODEV;
}

INT32 stp_sdio_wake_up_ctrl(MTK_WCN_HIF_SDIO_CLTCTX ctx) { return -ENODEV; }
VOID stp_sdio_retry_flag_ctrl(INT32 flag) { }
INT32 stp_sdio_retry_flag_get(VOID) { return 0; }
VOID stp_sdio_dump_register(VOID) { }
VOID stp_sdio_txdbg_dump(VOID) { }
