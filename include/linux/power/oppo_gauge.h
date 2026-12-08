// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2008-2012, OPPO Mobile Comm Corp., Ltd
 * Copyright (c) 2025 Ricky Cheung <rcheung844@gmail.com>
 */

#ifndef _OPPO_GAUGE_H_
#define _OPPO_GAUGE_H_

extern int bq27541_device_type;

/**
 * struct oppo_gauge_driver - represent an OPPO fuel gauge device driver
 * @capacity: Function returning battery capacity
 * @temp: Function returning battery temperature
 * @charge_now: Function returning battery charge in uAh
 * @current_now: Function returning battery current in uA
 * @voltage_now: Function returning battery voltage in uV
 */
struct oppo_gauge_driver {
	int (*capacity)(void);
	int (*temp)(void);
	int (*charge_now)(void);
	int (*current_now)(void);
	int (*voltage_now)(void);
};

/*
 * 电量计后端注册接口：由 qpnp-fg.c 实现（CONFIG_QPNP_FG）。
 * 外置电量计驱动（oppo_bq27541）在 probe 时调用它把自己挂上去，
 * 让 FG 驱动统一对外报告容量/电压/电流。
 *
 * 声明必须放在公共头里：各自在 .c 里写 extern 会触发
 * -Werror=missing-prototypes（7.3 比 6.12 严格）。
 * 未启用 QPNP_FG 时给空实现，避免 bq27541 链接失败。
 */
#if IS_ENABLED(CONFIG_QPNP_FG)
int fg_oppo_register(struct oppo_gauge_driver *gauge);
int fg_oppo_unregister(void);
#else
static inline int fg_oppo_register(struct oppo_gauge_driver *gauge)
{
	return 0;
}

static inline int fg_oppo_unregister(void)
{
	return 0;
}
#endif

#endif /* _OPPO_GAUGE_H_ */
