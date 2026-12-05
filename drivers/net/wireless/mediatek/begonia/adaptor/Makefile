# SPDX-License-Identifier: GPL-2.0-only
BEGONIA_WMT_DIR ?= $(srctree)/drivers/misc/mediatek/connectivity
ccflags-y += -I$(BEGONIA_WMT_DIR)/include
ccflags-y += -I$(BEGONIA_WMT_DIR)/wmt/common_main/include
ccflags-y += -I$(BEGONIA_WMT_DIR)/wmt/common_main/linux/include
ccflags-y += -I$(BEGONIA_WMT_DIR)/wmt/debug_utility
ccflags-y += -include $(src)/../include/begonia_wlan_compat.h
ccflags-y += -Wno-error
ccflags-y += -Werror=incompatible-pointer-types -Werror=incompatible-function-pointer-types
ccflags-y += -Werror=implicit-function-declaration -Werror=int-conversion -Werror=return-type
ccflags-y += -Wno-unused-value -Wno-unused-result -Wno-format -Wno-parentheses
ccflags-y += -DMTK_WCN_BUILT_IN_DRIVER
ccflags-y += -DMTK_WCN_REMOVE_KERNEL_MODULE
ccflags-y += -DMTK_WCN_WMT_STP_EXP_SYMBOL_ABSTRACT
ccflags-y += -DWMT_IDC_SUPPORT=0
ccflags-y += -DCFG_ANDORID_CONNINFRA_SUPPORT=0
ccflags-y += -DCONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH
ccflags-y += -DCREATE_NODE_DYNAMIC=1
ccflags-y += -DCFG_ANDORID_CONNINFRA_COREDUMP_SUPPORT=0
obj-y += wmt_chrdev_wifi.o
wmt_chrdev_wifi-y += wmt_cdev_wifi.o
wmt_chrdev_wifi-y += fw_log_wifi.o
