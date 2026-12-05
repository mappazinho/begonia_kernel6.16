# SPDX-License-Identifier: GPL-2.0-only
C := $(srctree)/drivers/misc/mediatek/connectivity
ccflags-y += -I$(C)/include -I$(C)/wmt/common_main/include -I$(C)/wmt/common_main/linux/include
ccflags-y += -I$(C)/wmt/debug_utility
ccflags-y += -Wno-error -Werror=incompatible-pointer-types -Werror=incompatible-function-pointer-types
ccflags-y += -Werror=implicit-function-declaration -Werror=int-conversion -Werror=return-type
ccflags-y += -DMTK_WCN_BUILT_IN_DRIVER -DMTK_WCN_REMOVE_KERNEL_MODULE -DMTK_WCN_WMT_STP_EXP_SYMBOL_ABSTRACT
ccflags-y += -DWMT_IDC_SUPPORT=0 -DCREATE_NODE_DYNAMIC=1 -DPM_QOS_CONTROL=0
ccflags-y += -DCONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH
obj-y += bt_drv.o
bt_drv-y += stp_chrdev_bt.o dbg_bt.o fw_log_bt.o
