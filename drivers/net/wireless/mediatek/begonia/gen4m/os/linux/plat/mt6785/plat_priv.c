// SPDX-License-Identifier: GPL-2.0
/* begonia: replaces the vendor plat_priv.c, whose CPU boost and EMI MPU services do not exist here */
#include "precomp.h"

uint32_t kalGetCpuBoostThreshold(void)
{
	/* 3 stands for 100Mbps, as in the vendor file */
	return 3;
}

int32_t kalBoostCpu(IN struct ADAPTER *prAdapter, IN uint32_t u4TarPerfLevel, IN uint32_t u4BoostCpuTh)
{
	return 0;
}

int32_t kalGetFwFlavor(uint8_t *flavor)
{
	*flavor = 'a';
	return 1;
}
