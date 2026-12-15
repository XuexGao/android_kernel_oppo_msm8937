// SPDX-License-Identifier: GPL-2.0-only
/*
 * OPPO bring-up 诊断：启动 N 秒后强制 panic。
 *
 * 为什么需要它：
 *   这台设备没有可用串口，tty0 也没有实际输出，ramoops 是唯一的日志通道。
 *   而 ramoops 的 record 区只在 panic/oops 时写入 —— "正常启动但黑屏"
 *   这种状态不会有任何转储；进了 TWRP，console 区又会被 TWRP 自己的
 *   4.9 内核覆盖。结果就是「黑屏 + /sys/fs/pstore 全空」，无法定位。
 *
 *   本驱动在启动后 N 秒主动 panic，把整段 dmesg（含 initcall_debug 的
 *   逐 initcall 记录）写进 record 区。record 区不会被 TWRP 覆盖，
 *   所以强制重启进 TWRP 就能读出来。
 *
 * 用法（内核 cmdline）：
 *   oppo_diag_panic.seconds=45
 *   0 = 关闭（默认）
 *
 * 注意：这是诊断工具，不要用于日常内核。
 */

#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/panic.h>
#include <linux/timer.h>

static unsigned int seconds;
module_param(seconds, uint, 0644);
MODULE_PARM_DESC(seconds, "Force a panic N seconds after boot (0 = disabled)");

static struct timer_list oppo_diag_timer;

static void oppo_diag_panic_fn(struct timer_list *t)
{
	/*
	 * 用 panic() 而不是 BUG()：panic 会走 kmsg_dump(KMSG_DUMP_PANIC)，
	 * 那一步把 log_buf 写进 pstore record 区。
	 */
	panic("oppo_diag_panic: forced panic %u s after boot, dumping dmesg\n",
	      seconds);
}

static int __init oppo_diag_panic_init(void)
{
	if (!seconds)
		return 0;

	timer_setup(&oppo_diag_timer, oppo_diag_panic_fn, 0);
	mod_timer(&oppo_diag_timer, jiffies + (unsigned long)seconds * HZ);

	pr_info("oppo_diag_panic: armed, will panic in %u s\n", seconds);
	return 0;
}
/*
 * 用 subsys_initcall 而不是 late_initcall：initcall 阶段挂死是最常见的情形，
 * 若等到 late_initcall 才装定时器，前面挂住就永远不会 panic（也就永远没有
 * ramoops 转储）。subsys_initcall 时 jiffies/定时器已可用，而 ramoops 自己
 * 是 postcore_initcall（更早），所以 panic 时一定能把 log_buf 写进 record 区。
 */
subsys_initcall(oppo_diag_panic_init);