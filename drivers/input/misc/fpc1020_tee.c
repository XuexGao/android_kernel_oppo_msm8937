// SPDX-License-Identifier: GPL-2.0
/*
 * FPC1020 Fingerprint sensor device driver
 *
 * This driver will control the platform resources that the FPC fingerprint
 * sensor needs to operate.
 *
 * 本文件是 OPPO/vendor 版 drivers/input/misc/fpc1020_tee.c（lineage-22.1-k4.19
 * 分支，即 4.9 的 origin/lineage-22.1 版本打过 wakeup_source 补丁后的形态）
 * 移植到 ACK 7.3（本树 7.3-test）的版本。
 *
 * 硬件事实（OPPO A57 16061 / R9s）：传感器只连了一根 IRQ GPIO 和 vdd_io 供电，
 * 内核侧根本不走 SPI。驱动只负责：
 *   - 取 IRQ GPIO 并注册中断，把中断当成“指纹有数据 / 手指按下”的唤醒事件；
 *   - 通过 sysfs 向 FPC fingerprint HAL 暴露 irq / irq_enable /
 *     regulator_enable / wakelock_enable 四个节点（HAL 依赖这些文件名，以及
 *     中断里 sysfs_notify(&dev->kobj, NULL, "irq") 的唤醒机制）；
 *   - 用 input_handler 挂到用户态 uinput 创建的 "uinput-fpc" 设备上；
 *   - 管理 vdd_io regulator 和三个 wakeup_source。
 * 物理 Home 键与传感器共用同一路信号，因此这个驱动不正常工作时 Home 键也没有
 * 反应。
 *
 * 相对 vendor 版的主要改动：
 *   1. 彻底去掉 legacy GPIO API（of_get_named_gpio / gpio_request /
 *      gpio_direction_input / gpio_to_irq / gpio_get_value / gpio_set_value）。
 *      本树 include/linux/gpio.h 只在 CONFIG_GPIOLIB_LEGACY=y 时才提供这些
 *      函数，arm64 配置并不保证。现在改用
 *          devm_gpiod_get(dev, "irq", GPIOD_IN)
 *      拿到 struct gpio_desc *，中断号用 gpiod_to_irq()，读电平用
 *      gpiod_get_value_cansleep()。对应的 DTS 属性是 "irq-gpios"
 *      （gpiolib-of 的 for_each_gpio_property_name 会先试 <name>-gpios 再试
 *      <name>-gpio，所以老的 "irq-gpio" 写法也能认，但新 DTS 请写
 *      irq-gpios）。
 *   2. 删掉 <soc/qcom/scm.h>（vendor 文件里从未调用过 SCM，只是多余的
 *      include），以及 <linux/clk.h>、<linux/pinctrl/consumer.h>、
 *      <linux/of_gpio.h>、<linux/gpio.h>：本驱动不用时钟，pinctrl 由驱动核心
 *      自动应用 DTS 的 default 状态。
 *   3. wakeup_source 沿用 4.19 起的那套：wakeup_source_register() /
 *      wakeup_source_unregister() + 指针形态，__pm_stay_awake() /
 *      __pm_relax() / __pm_wakeup_event() 全部传指针。
 *   4. 修掉 vendor 的 probe 错误路径：原版在 fpc1020->dev 还是 NULL 时就调用
 *      dev_err(fpc1020->dev, ...)，而且失败时只 devm_kfree() 了 data，泄漏了
 *      input_handler / wakeup_source / sysfs group。现在所有失败与卸载动作
 *      都通过 devm_add_action_or_reset() 注册，并按“后注册先释放”的顺序，
 *      让 IRQ 先于 wakeup_source 被拆掉，中断不会回头打到已释放对象上。
 *   5. regulator 改成 devm_regulator_get_optional(dev, "vdd_io")，DTS 没有
 *      vdd_io-supply 时不再让 probe 失败；sysfs 的 regulator_enable 仍然真的
 *      开关它（HAL 要求这个节点能省电）。
 *   6. input_handler 的 filter 不再引用 vendor 私有触摸驱动导出的
 *      touchkey_enabled（7.3 上触摸走 mainline goodix.c，树里没有该符号），
 *      详见 fpc1020_input_filter() 处的注释。
 *   7. 补上 remove()；同时删掉 vendor 里从未使用的东西：FPC1020_RESET_* 时序
 *      宏、pinctrl 相关字段、IRQ 里与 smp_rmb() 配套的“wakeup_enabled”注释
 *      （根本没有这个被 publish 的变量）、全局 spinlock（改用 per-device
 *      mutex）。中断注册加 IRQF_NO_AUTOEN，替代 vendor “先 request 再
 *      disable_irq_nosync()” 的写法。
 *
 * Copyright (c) 2015 Fingerprint Cards AB <tech@fingerprints.com>
 * Copyright (C) 2016, OPPO Mobile Comm Corp., Ltd
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License Version 2
 * as published by the Free Software Foundation.
 */

#include <linux/device.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeup.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>

#define FPC1020_NAME			"fpc1020"

/* wakelock_enable=2 时 ttw_wl 的保持时间，vendor 原意是 1000ms。
 * 注意：vendor 调用点写的是 __pm_wakeup_event(ws, msecs_to_jiffies(T))，而该
 * API 的第 2 个参数单位本来就是 ms，msecs_to_jiffies(1000) 只是算出 jiffies
 * 数（HZ=250 时是 250），于是实际只保持 T*HZ/1000 毫秒。这是 vendor 的既有
 * 行为，本移植按要求原样保留；若要修正，把调用点的 msecs_to_jiffies() 去掉
 * 即可。 */
#define FPC_TTW_HOLD_TIME		1000
/* 同上，中断里 fpc_irq_wl 的保持时间，vendor 原意是 500ms */
#define FPC_IRQ_WAKELOCK_TIMEOUT	500

/* vdd_io：OPPO A57/A57t 上由 PM8937 L6 提供，1.8V，6mA 负载 */
#define FPC_VDD_IO_MIN_UV		1800000
#define FPC_VDD_IO_MAX_UV		1800000
#define FPC_VDD_IO_LOAD_UA		6000

#define FPC_VDD_IO_NAME			"vdd_io"

/* wakelock_enable 节点的 4 种操作，与 HAL 约定，不可改 */
#define WAKELOCK_DISABLE		0
#define WAKELOCK_ENABLE			1
#define WAKELOCK_TIMEOUT_ENABLE		2
#define WAKELOCK_TIMEOUT_DISABLE	3

/* HAL 打开输入设备时匹配的名字（uinput 侧创建的 input_dev 名字） */
#define FPC1020_INPUT_NAME		"uinput-fpc"

struct fpc1020_data {
	struct device *dev;
	/* IRQ GPIO 描述符，来自 DTS 的 irq-gpios */
	struct gpio_desc *irq_gpio;
	unsigned int irq_num;
	/* 保护 irq_enabled / vreg_enabled 这两个开关状态；只用 mutex，
	 * 因为 enable_irq()/regulator_enable() 都可能睡眠，不能用 spinlock。 */
	struct mutex lock;
	int irq_enabled;
	/* enable_irq_wake() 是否成功过；只有成功过才配对调用
	 * disable_irq_wake()，否则内核会报 "Unbalanced IRQ wake disable"。 */
	bool irq_wake_enabled;
	bool vreg_enabled;
	/* 供电，缺 DTS 属性时为 NULL */
	struct regulator *vdd_io;
	/* 4.19 起 wakeup_source 只有 _register/_unregister 一套 API，
	 * 内嵌结构体 + wakeup_source_init() 已移除，因此改为指针。 */
	struct wakeup_source *ttw_wl;
	struct wakeup_source *fpc_wl;
	struct wakeup_source *fpc_irq_wl;
	struct input_handler input_handler;
};

/* ------------------------------------------------------------------ */
/* vdd_io 供电                                                         */
/* ------------------------------------------------------------------ */

/**
 * fpc1020_vreg_setup() - 打开/关闭 vdd_io
 * @fpc1020: driver data
 * @enable: true 打开，false 关闭
 *
 * DTS 没有 vdd_io-supply 时 devm_regulator_get_optional() 返回 -ENODEV，
 * probe 里把 fpc1020->vdd_io 置 NULL；这里认为供电常开，直接成功，这样即使
 * 板上没配 regulator，HAL 写 regulator_enable 也不会报错。
 */
static int fpc1020_vreg_setup(struct fpc1020_data *fpc1020, bool enable)
{
	struct device *dev = fpc1020->dev;
	struct regulator *vreg = fpc1020->vdd_io;
	int rc;

	if (!vreg) {
		dev_dbg(dev, "no %s supply, nothing to %s\n", FPC_VDD_IO_NAME,
			enable ? "enable" : "disable");
		return 0;
	}

	mutex_lock(&fpc1020->lock);

	if (!enable) {
		if (fpc1020->vreg_enabled) {
			rc = regulator_disable(vreg);
			if (rc) {
				dev_err(dev, "error disabling %s: %d\n",
					FPC_VDD_IO_NAME, rc);
				goto out;
			}
			fpc1020->vreg_enabled = false;
			dev_dbg(dev, "disabled %s\n", FPC_VDD_IO_NAME);
		}
		rc = 0;
		goto out;
	}

	if (fpc1020->vreg_enabled) {
		rc = 0;
		goto out;
	}

	if (regulator_count_voltages(vreg) > 0) {
		rc = regulator_set_voltage(vreg, FPC_VDD_IO_MIN_UV,
					   FPC_VDD_IO_MAX_UV);
		if (rc)
			dev_warn(dev, "unable to set voltage on %s: %d\n",
				 FPC_VDD_IO_NAME, rc);
	}

	rc = regulator_set_load(vreg, FPC_VDD_IO_LOAD_UA);
	if (rc < 0)
		dev_warn(dev, "unable to set current on %s: %d\n",
			 FPC_VDD_IO_NAME, rc);

	rc = regulator_enable(vreg);
	if (rc) {
		dev_err(dev, "error enabling %s: %d\n", FPC_VDD_IO_NAME, rc);
		goto out;
	}

	fpc1020->vreg_enabled = true;
	dev_dbg(dev, "enabled %s\n", FPC_VDD_IO_NAME);

out:
	mutex_unlock(&fpc1020->lock);
	return rc;
}

/* ------------------------------------------------------------------ */
/* 中断使能                                                            */
/* ------------------------------------------------------------------ */

/**
 * fpc1020_irq_set_enabled() - 打开/关闭指纹中断
 * @fpc1020: driver data
 * @enable: true 打开，false 关闭
 * @sync: 关闭时是否等待正在执行的线程化 handler 结束
 *
 * HAL 的 irq_enable 节点用 sync=false（与 vendor 一样用 disable_irq_nosync，
 * 避免在 HAL 自己的上下文里、中断线程还没跑完时阻塞），remove() 里用
 * sync=true 保证拆除时不再有中断在飞。
 */
static void fpc1020_irq_set_enabled(struct fpc1020_data *fpc1020, bool enable,
				    bool sync)
{
	mutex_lock(&fpc1020->lock);

	if (enable) {
		if (!fpc1020->irq_enabled) {
			fpc1020->irq_enabled = 1;
			enable_irq(fpc1020->irq_num);
			if (enable_irq_wake(fpc1020->irq_num)) {
				dev_warn(fpc1020->dev,
					 "irq %u cannot wake the system\n",
					 fpc1020->irq_num);
			} else {
				fpc1020->irq_wake_enabled = true;
			}
			dev_info(fpc1020->dev, "%s: enable\n", __func__);
		}
	} else {
		if (fpc1020->irq_enabled) {
			if (fpc1020->irq_wake_enabled) {
				disable_irq_wake(fpc1020->irq_num);
				fpc1020->irq_wake_enabled = false;
			}
			if (sync)
				disable_irq(fpc1020->irq_num);
			else
				disable_irq_nosync(fpc1020->irq_num);
			fpc1020->irq_enabled = 0;
			dev_info(fpc1020->dev, "%s: disable\n", __func__);
		}
	}

	mutex_unlock(&fpc1020->lock);
}

/* ------------------------------------------------------------------ */
/* sysfs：FPC HAL 依赖的 4 个节点                                      */
/* ------------------------------------------------------------------ */

/**
 * sysf node to check the interrupt status of the sensor, the interrupt
 * handler should perform sysf_notify to allow userland to poll the node.
 *
 * 读取的是 IRQ 线的电平（已经过 DTS 极性换算，DTS 写
 * GPIO_ACTIVE_HIGH 时就是物理电平），与 vendor 的 gpio_get_value() 一致。
 */
static ssize_t fpc1020_irq_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);
	int value = gpiod_get_value_cansleep(fpc1020->irq_gpio);

	return sysfs_emit(buf, "%d\n", value);
}

/**
 * writing to the irq node will just drop a printk message
 * and return success, used for latency measurement.
 */
static ssize_t fpc1020_irq_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);

	dev_dbg(fpc1020->dev, "%s\n", __func__);
	return count;
}

static ssize_t fpc1020_irq_enable_show(struct device *dev,
				       struct device_attribute *attr, char *buf)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", fpc1020->irq_enabled);
}

static ssize_t fpc1020_irq_enable_store(struct device *dev,
					struct device_attribute *attr,
					const char *buf, size_t count)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);
	int op = 0;

	if (sscanf(buf, "%d", &op) != 1 || (op != 0 && op != 1)) {
		dev_err(dev, "invalid content: '%s', length = %zu\n", buf, count);
		return -EINVAL;
	}

	/* 与 vendor 一致：HAL 关闭中断时用 disable_irq_nosync，不等待 */
	fpc1020_irq_set_enabled(fpc1020, op == 1, false);
	return count;
}

static ssize_t fpc1020_regulator_enable_store(struct device *dev,
					      struct device_attribute *attr,
					      const char *buf, size_t count)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);
	int op = 0;
	int rc;

	if (sscanf(buf, "%d", &op) != 1 || (op != 0 && op != 1)) {
		dev_err(dev, "invalid content: '%s', length = %zu\n", buf, count);
		return -EINVAL;
	}

	rc = fpc1020_vreg_setup(fpc1020, op == 1);
	return rc ? rc : count;
}

static ssize_t fpc1020_wakelock_enable_store(struct device *dev,
					     struct device_attribute *attr,
					     const char *buf, size_t count)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(dev);
	int op = 0;

	if (sscanf(buf, "%d", &op) != 1) {
		dev_err(dev, "invalid content: '%s', length = %zu\n", buf, count);
		return -EINVAL;
	}

	switch (op) {
	case WAKELOCK_ENABLE:
		__pm_stay_awake(fpc1020->fpc_wl);
		break;
	case WAKELOCK_DISABLE:
		__pm_relax(fpc1020->fpc_wl);
		break;
	case WAKELOCK_TIMEOUT_ENABLE:
		/* 注意：__pm_wakeup_event() 的超时单位是 ms，而 msecs_to_jiffies()
		 * 返回的是 jiffies 数，所以真实保持时间比 FPC_TTW_HOLD_TIME 短
		 * （见文件头的宏注释）。为不改变 vendor 行为，这里原样保留。 */
		__pm_wakeup_event(fpc1020->ttw_wl,
				  msecs_to_jiffies(FPC_TTW_HOLD_TIME));
		break;
	case WAKELOCK_TIMEOUT_DISABLE:
		__pm_relax(fpc1020->ttw_wl);
		break;
	default:
		/* vendor 对 0~3 以外的值也是静默返回 count，这里保持一致 */
		dev_warn(dev, "unknown wakelock op %d\n", op);
		break;
	}

	return count;
}

/* 节点名字、权限位与 vendor 完全一致（HAL 与 SEPolicy 依赖路径）。 */
static DEVICE_ATTR(irq, S_IRUSR | S_IWUSR, fpc1020_irq_show, fpc1020_irq_store);
static DEVICE_ATTR(irq_enable, S_IWUSR, fpc1020_irq_enable_show,
		   fpc1020_irq_enable_store);
static DEVICE_ATTR(regulator_enable, S_IWUSR, NULL,
		   fpc1020_regulator_enable_store);
static DEVICE_ATTR(wakelock_enable, S_IWUSR, NULL,
		   fpc1020_wakelock_enable_store);

static struct attribute *fpc1020_attributes[] = {
	&dev_attr_irq.attr,
	&dev_attr_regulator_enable.attr,
	&dev_attr_irq_enable.attr,
	&dev_attr_wakelock_enable.attr,
	NULL
};

static const struct attribute_group fpc1020_attribute_group = {
	.attrs = fpc1020_attributes,
};

/* ------------------------------------------------------------------ */
/* 中断处理                                                            */
/* ------------------------------------------------------------------ */

static irqreturn_t fpc1020_irq_handler(int irq, void *handle)
{
	struct fpc1020_data *fpc1020 = handle;

	dev_info(fpc1020->dev, "%s\n", __func__);

	/* 同 wakelock 处：参数单位是 ms，vendor 传的却是 msecs_to_jiffies() 的
	 * jiffies 数，保持原行为 */
	__pm_wakeup_event(fpc1020->fpc_irq_wl,
			  msecs_to_jiffies(FPC_IRQ_WAKELOCK_TIMEOUT));

	sysfs_notify(&fpc1020->dev->kobj, NULL, dev_attr_irq.attr.name);

	return IRQ_HANDLED;
}

/* ------------------------------------------------------------------ */
/* input_handler：把 uinput-fpc 的事件接管过来                          */
/* ------------------------------------------------------------------ */

static int fpc1020_input_connect(struct input_handler *handler,
				 struct input_dev *dev,
				 const struct input_device_id *id)
{
	struct fpc1020_data *fpc1020 =
		container_of(handler, struct fpc1020_data, input_handler);
	struct input_handle *handle;
	int rc;

	if (!dev->name || !strstr(dev->name, FPC1020_INPUT_NAME))
		return -ENODEV;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;

	handle->dev = dev;
	handle->handler = handler;
	handle->name = FPC1020_NAME;
	handle->private = fpc1020;

	rc = input_register_handle(handle);
	if (rc)
		goto err_free_handle;

	rc = input_open_device(handle);
	if (rc)
		goto err_unregister_handle;

	return 0;

err_unregister_handle:
	input_unregister_handle(handle);
err_free_handle:
	kfree(handle);
	return rc;
}

/*
 * vendor 版这里返回 !touchkey_enabled：touchkey_enabled 是 OPPO 私有触摸驱动
 * （drivers/input/touchscreen 下的 synaptics_oppo、oppo_touchscreen 两套
 * vendor 驱动）导出的全局变量，用来在触摸 IC 自己上报 Home/Back 键时屏蔽
 * uinput-fpc 的重复事件。
 *
 * 7.3 上触摸走 mainline goodix.c，整棵树里都没有这个符号：
 *   - 保留 extern 会在模块加载/vmlinux 链接时变成 undefined symbol；
 *   - 改成默认 false 的本地变量则 filter 恒为 true，会把 uinput-fpc 的
 *     Home 键事件全部过滤掉，Home 键彻底失效。
 * 因此这里恒返回 false（不过滤），事件交给输入子系统与 HAL 处理。
 */
static bool fpc1020_input_filter(struct input_handle *handle, unsigned int type,
				 unsigned int code, int value)
{
	return false;
}

static void fpc1020_input_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(handle);
}

static const struct input_device_id fpc1020_ids[] = {
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT,
		.evbit = { BIT_MASK(EV_KEY) },
	},
	{ },
};
MODULE_DEVICE_TABLE(input, fpc1020_ids);

/* ------------------------------------------------------------------ */
/* devm 卸载动作：按“后注册先释放”，保证 IRQ 先拆再拆 wakeup_source      */
/* ------------------------------------------------------------------ */

static void fpc1020_wakeup_sources_unregister(void *data)
{
	struct fpc1020_data *fpc1020 = data;

	wakeup_source_unregister(fpc1020->fpc_irq_wl);
	fpc1020->fpc_irq_wl = NULL;
	wakeup_source_unregister(fpc1020->fpc_wl);
	fpc1020->fpc_wl = NULL;
	wakeup_source_unregister(fpc1020->ttw_wl);
	fpc1020->ttw_wl = NULL;
}

static void fpc1020_wakeup_sources_register(struct device *dev,
					    struct fpc1020_data *fpc1020)
{
	fpc1020->ttw_wl = wakeup_source_register(dev, "fpc_ttw_wl");
	fpc1020->fpc_wl = wakeup_source_register(dev, "fpc_wl");
	fpc1020->fpc_irq_wl = wakeup_source_register(dev, "fpc_irq_wl");

	if (!fpc1020->ttw_wl || !fpc1020->fpc_wl || !fpc1020->fpc_irq_wl) {
		/* !CONFIG_PM_SLEEP 时 wakeup_source_register() 恒返回 NULL，
		 * 内存不足时也可能失败。vendor 版在这里直接让 probe 失败，结果
		 * 是 Home 键/指纹整个不可用；__pm_stay_awake() / __pm_relax() /
		 * __pm_wakeup_event() 都能安全接受 NULL，所以这里只告警并降级为
		 * “没有 wakelock 能力”，驱动其余功能照常工作。 */
		dev_warn(dev,
			 "wakeup sources unavailable, wakelock sysfs becomes a no-op\n");
		fpc1020_wakeup_sources_unregister(fpc1020);
	}
}

static void fpc1020_input_handler_unregister(void *data)
{
	struct fpc1020_data *fpc1020 = data;

	input_unregister_handler(&fpc1020->input_handler);
}

static void fpc1020_sysfs_remove(void *data)
{
	struct fpc1020_data *fpc1020 = data;

	sysfs_remove_group(&fpc1020->dev->kobj, &fpc1020_attribute_group);
}

static void fpc1020_vreg_disable(void *data)
{
	struct fpc1020_data *fpc1020 = data;

	fpc1020_vreg_setup(fpc1020, false);
}

static void fpc1020_irq_disable(void *data)
{
	struct fpc1020_data *fpc1020 = data;

	/* 同步关中断：保证接下来拆 sysfs / wakeup_source 时不会再有 handler 在跑 */
	fpc1020_irq_set_enabled(fpc1020, false, true);
}

/* ------------------------------------------------------------------ */
/* probe / remove                                                      */
/* ------------------------------------------------------------------ */

static int fpc1020_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct fpc1020_data *fpc1020;
	unsigned long irqf;
	int rc;

	fpc1020 = devm_kzalloc(dev, sizeof(*fpc1020), GFP_KERNEL);
	if (!fpc1020)
		return -ENOMEM;

	/* 先把 dev 指针和私有数据挂好，之后所有日志都用 dev，避免 vendor 里
	 * “fpc1020->dev 还是 NULL 就 dev_err(fpc1020->dev, ...)” 的空指针。 */
	fpc1020->dev = dev;
	dev_set_drvdata(dev, fpc1020);
	mutex_init(&fpc1020->lock);

	dev_info(dev, "-->%s\n", __func__);

	if (!dev->of_node) {
		dev_err(dev, "no of node found\n");
		return -EINVAL;
	}

	/* 标准属性名是 "irq-gpios"，例如：
	 *     irq-gpios = <&tlmm 38 GPIO_ACTIVE_HIGH>;
	 * con_id "irq" 只会拼出 "irq-gpios" 和 "irq-gpio" 两种属性名
	 * （见 drivers/gpio/gpiolib-of.c:of_find_gpio() 里的
	 * for_each_gpio_property_name），vendor 的私有属性 "fpc,irq-gpio"
	 * 因为前缀不同不会被识别，DTS 必须改用标准名。 */
	fpc1020->irq_gpio = devm_gpiod_get(dev, "irq", GPIOD_IN);
	if (IS_ERR(fpc1020->irq_gpio)) {
		rc = PTR_ERR(fpc1020->irq_gpio);
		dev_err(dev, "failed to get irq-gpios: %d\n", rc);
		return rc;
	}

	rc = gpiod_to_irq(fpc1020->irq_gpio);
	if (rc < 0) {
		dev_err(dev, "failed to get irq number: %d\n", rc);
		return rc;
	}
	fpc1020->irq_num = rc;

	/* wakeup_source 先建，这样 devm 释放顺序（后注册先释放）是：
	 *   关供电 -> 关中断(动作) -> 删 sysfs -> 注销 input_handler
	 *   -> 释放 irq -> 注销 wakeup_source -> 放 GPIO -> 释放 data
	 * 中断动作与 irq 释放都在 wakeup_source 之前，因此不会出现“中断还在
	 * 跑、却打到已注销的 wakeup_source”或“sysfs 节点已被删除”的窗口。 */
	fpc1020_wakeup_sources_register(dev, fpc1020);
	rc = devm_add_action_or_reset(dev, fpc1020_wakeup_sources_unregister,
				      fpc1020);
	if (rc)
		return rc;

	/* IRQF_NO_AUTOEN：注册后中断保持关闭，等 HAL 写 irq_enable=1 再开，
	 * 取代 vendor “先 request 再 disable_irq_nosync()” 的写法。 */
	irqf = IRQF_TRIGGER_RISING | IRQF_ONESHOT | IRQF_NO_AUTOEN;
	rc = devm_request_threaded_irq(dev, fpc1020->irq_num, NULL,
				       fpc1020_irq_handler, irqf,
				       dev_name(dev), fpc1020);
	if (rc) {
		dev_err(dev, "could not request irq %u: %d\n",
			fpc1020->irq_num, rc);
		return rc;
	}

	fpc1020->input_handler.filter = fpc1020_input_filter;
	fpc1020->input_handler.connect = fpc1020_input_connect;
	fpc1020->input_handler.disconnect = fpc1020_input_disconnect;
	fpc1020->input_handler.name = FPC1020_NAME;
	fpc1020->input_handler.id_table = fpc1020_ids;

	rc = input_register_handler(&fpc1020->input_handler);
	if (rc) {
		dev_err(dev, "failed to register key handler: %d\n", rc);
		return rc;
	}

	rc = devm_add_action_or_reset(dev, fpc1020_input_handler_unregister,
				      fpc1020);
	if (rc)
		return rc;

	rc = sysfs_create_group(&dev->kobj, &fpc1020_attribute_group);
	if (rc) {
		dev_err(dev, "could not create sysfs: %d\n", rc);
		return rc;
	}

	rc = devm_add_action_or_reset(dev, fpc1020_sysfs_remove, fpc1020);
	if (rc)
		return rc;

	/* 这条动作在 sysfs 之后注册，按“后注册先释放”会先于 sysfs 拆除执行，
	 * 因此 remove() 之外的异常路径也不会出现“sysfs 已删、中断还在触发”。 */
	rc = devm_add_action_or_reset(dev, fpc1020_irq_disable, fpc1020);
	if (rc)
		return rc;

	/* vdd_io 可选：DTS 没写 vdd_io-supply 也能工作（认为常供电） */
	fpc1020->vdd_io = devm_regulator_get_optional(dev, FPC_VDD_IO_NAME);
	if (IS_ERR(fpc1020->vdd_io)) {
		rc = PTR_ERR(fpc1020->vdd_io);
		fpc1020->vdd_io = NULL;
		if (rc != -ENODEV) {
			dev_err(dev, "failed to get %s: %d\n",
				FPC_VDD_IO_NAME, rc);
			return rc;
		}
		dev_info(dev, "no %s supply, assume always on\n",
			 FPC_VDD_IO_NAME);
	}

	rc = fpc1020_vreg_setup(fpc1020, true);
	if (rc) {
		dev_err(dev, "%s: vreg setup failed: %d\n", __func__, rc);
		return rc;
	}

	/* probe 之后才打开的供电，用 devm 动作兜底，保证卸载/失败时一定会关掉 */
	rc = devm_add_action_or_reset(dev, fpc1020_vreg_disable, fpc1020);
	if (rc)
		return rc;

	dev_info(dev, "%s: ok\n", __func__);
	return 0;
}

static void fpc1020_remove(struct platform_device *pdev)
{
	struct fpc1020_data *fpc1020 = dev_get_drvdata(&pdev->dev);

	/* 先同步关中断，确保不再有中断在飞；再断供电。
	 * 其余资源（sysfs group、input_handler、中断、wakeup_source、GPIO、
	 * data 内存）由 probe 里注册的 devm 动作按“后注册先释放”回收。
	 * 注意：这里不能 dev_set_drvdata(dev, NULL)，因为 sysfs 节点要等到
	 * devres_release_all() 才删除，中间若被访问会解引用 NULL。 */
	fpc1020_irq_set_enabled(fpc1020, false, true);
	fpc1020_vreg_setup(fpc1020, false);
}

static const struct of_device_id fpc1020_of_match[] = {
	{ .compatible = "fpc,fpc1020", },
	{}
};
MODULE_DEVICE_TABLE(of, fpc1020_of_match);

static struct platform_driver fpc1020_driver = {
	.driver = {
		.name = FPC1020_NAME,
		.of_match_table = fpc1020_of_match,
	},
	.probe = fpc1020_probe,
	.remove = fpc1020_remove,
};
module_platform_driver(fpc1020_driver);

MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("Aleksej Makarov");
MODULE_AUTHOR("Henrik Tillman <henrik.tillman@fingerprints.com>");
MODULE_DESCRIPTION("FPC1020 Fingerprint sensor device driver.");
