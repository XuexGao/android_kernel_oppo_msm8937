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
#include <linux/reboot.h>
#include <linux/kmsg_dump.h>
#include <linux/workqueue.h>

static unsigned int seconds;
module_param(seconds, uint, 0644);
MODULE_PARM_DESC(seconds, "Force a panic N seconds after boot (0 = disabled)");

static struct timer_list oppo_diag_timer;
static void oppo_diag_panic_work_fn(struct work_struct *work);
static DECLARE_WORK(oppo_diag_work, oppo_diag_panic_work_fn);

/*
 * 定时器回调运行在 softirq 上下文，而 kernel_restart() 会睡眠（blocking
 * notifier、syscore_shutdown、kmsg_dump(SHUTDOWN) 等），不能直接在里面调。
 * 定时器只负责把实际工作排到系统工作队列，在进程上下文里完成。
 */
static void oppo_diag_panic_fn(struct timer_list *t)
{
	schedule_work(&oppo_diag_work);
}

static void oppo_diag_panic_work_fn(struct work_struct *work)
{
	/*
	 * N 秒后先把整段 log_buf 以 PANIC 理由写进 ramoops 的 record 区
	 * （dmesg-ramoops-N，TWRP 启动不会覆盖它），再重启到 recovery，
	 * 让设备自动进 TWRP 读转储。
	 *
	 * ⚠ 必须显式 kmsg_dump(KMSG_DUMP_PANIC)：ramoops 的 record 区只在
	 *   kmsg dump 时写入。只调 kernel_restart() 走的是 KMSG_DUMP_SHUTDOWN
	 *   且不会主动触发 dump，下游实测在 TWRP 里看不到 dmesg-ramoops
	 *   文件。之前这里有过这一行，后来被回滚链丢了，补回来。
	 *   这里不能用 panic()：PANIC_TIMEOUT=0 时会停住不重启，需要人工
	 *   长按重启；直接 dump + kernel_restart("recovery") 能自动进 TWRP。
	 */
	pr_emerg("oppo_diag_panic: %u s elapsed, dumping dmesg and rebooting to recovery\n",
		 seconds);
	kmsg_dump(KMSG_DUMP_PANIC);
	kernel_restart("recovery");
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
