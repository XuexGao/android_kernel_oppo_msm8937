#include <linux/uaccess.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/proc_fs.h> 
#include <linux/fs.h>
#include <linux/soc/qcom/smem.h>
#include <soc/oppo/oppo_smem_ids.h>
#include <soc/oppo/oppo_project.h>
#include <linux/io.h>

static struct proc_dir_entry *oppoVersion = NULL;
static ProjectInfoCDTType *format = NULL;

unsigned int init_project_version(void)
{
	/*
	 * 4.9 用 smem_alloc(SMEM_ID_VENDOR1, len, ...) 自行按 len 分配；
	 * 4.19 的 qcom_smem_get() 只按 item 号取已存在的条目，不再需要 len。
	 */
	format = (ProjectInfoCDTType *)qcom_smem_get(QCOM_SMEM_HOST_ANY, SMEM_ID_VENDOR1, NULL);
	/* 7.3 的 qcom_smem_get 在条目不存在时返回 ERR_PTR(-ENOENT)，不是 NULL。
	 * 直接 if (format) 会解引用 0xfffffffffffffdfb 并在 devinfo_probe 时 panic。 */
	if (IS_ERR_OR_NULL(format)) {
		format = NULL;
		return 0;
	}
	return format->nProject;
}

unsigned int get_project(void)
{
	if (format)
		return format->nProject;
	else
		return init_project_version();	
	return 0;
}

unsigned int is_project(OPPO_PROJECT project )
{
	return (get_project() == project ? 1 : 0);
}

unsigned char get_PCB_Version(void)
{
	if (format)
		return format->nPCBVersion;
	return 0;
}

unsigned char get_Modem_Version(void)
{
	if (format)
		return format->nModem;
	return 0;
}

unsigned char get_Operator_Version(void)
{
	if (format)
		return format->nOperator;
	return 0;
}

static ssize_t prjVersion_read_proc(struct file *file, char __user *buf, 
		size_t count,loff_t *off)
{
	char page[256] = {0};
	int len = 0;

	len = sprintf(page, "%d", get_project());
	if (len > *off)
		len -= *off;
	else
		len = 0;

	if (copy_to_user(buf, page, (len < count ? len : count))){
		return -EFAULT;
	}

	*off += len < count ? len : count;
	return (len < count ? len : count);
}

struct proc_ops prjVersion_proc_fops = {
	.proc_read = prjVersion_read_proc,
};

static ssize_t pcbVersion_read_proc(struct file *file, char __user *buf, 
		size_t count,loff_t *off)
{
	char page[256] = {0};
	int len = 0;

	len = sprintf(page, "%d", get_PCB_Version());
	if (len > *off)
		len -= *off;
	else
		len = 0;

	if (copy_to_user(buf,page,(len < count ? len : count)))
		return -EFAULT;

	*off += len < count ? len : count;
	return (len < count ? len : count);
}

struct proc_ops pcbVersion_proc_fops = {
	.proc_read = pcbVersion_read_proc,
};

static ssize_t operatorName_read_proc(struct file *file, char __user *buf, 
		size_t count,loff_t *off)
{
	char page[256] = {0};
	int len = 0;

	len = sprintf(page, "%d", get_Operator_Version());
	if (len > *off)
		len -= *off;
	else
		len = 0;

	if (copy_to_user(buf, page, (len < count ? len : count)))
		return -EFAULT;

	*off += len < count ? len : count;
	return (len < count ? len : count);
}

struct proc_ops operatorName_proc_fops = {
	.proc_read = operatorName_read_proc,
};

static ssize_t modemType_read_proc(struct file *file, char __user *buf, 
		size_t count,loff_t *off)
{
	char page[256] = {0};
	int len = 0;

	len = sprintf(page, "%d", get_Modem_Version());

	if (len > *off)
		len -= *off;
	else
		len = 0;

	if (copy_to_user(buf, page, (len < count ? len : count)))
		return -EFAULT;

	*off += len < count ? len : count;
	return (len < count ? len : count);

}

struct proc_ops modemType_proc_fops = {
	.proc_read = modemType_read_proc,
};

static ssize_t secureType_read_proc(struct file *file, char __user *buf, 
		size_t count,loff_t *off)
{
	char page[256] = {0};
	int len = 0;
	void __iomem *oem_config_base;
	uint32_t secure_oem_config = 0;

	oem_config_base = ioremap(0xA0154, 10);
	secure_oem_config = __raw_readl(oem_config_base);
	iounmap(oem_config_base); 
	pr_info("lycan test secure_oem_config 0x%x\n", secure_oem_config);

	len = sprintf(page,"%d", secure_oem_config);
	if (len > *off)
		len -= *off;
	else
		len = 0;

	if (copy_to_user(buf, page, (len < count ? len : count)))
		return -EFAULT;

	*off += len < count ? len : count;
	return (len < count ? len : count);

}


struct proc_ops secureType_proc_fops = {
	.proc_read = secureType_read_proc,
};

#define QFPROM_RAW_SERIAL_NUM 0x000a0128

static unsigned int g_SerialID = 0x00;

static ssize_t serialID_read_proc(struct file *file, char __user *buf, 
		size_t count,loff_t *off)
{
	char page[256] = {0};
	int len = 0;

	len = sprintf(page,"0x%x", g_SerialID);

	if (len > *off)
		len -= *off;
	else
		len = 0;

	if (copy_to_user(buf, page, (len < count ? len : count)))
		return -EFAULT;

	*off += len < count ? len : count;
	return (len < count ? len : count);
}

struct proc_ops serialID_proc_fops = {
	.proc_read = serialID_read_proc,
};

char btb_cmdline[32] = {0};
static bool btb_lbc_sts = false;
static int __init btb_lbc_sts_init(void)
{
	int i = 0;
	char * substr = strstr(boot_command_line, "btb_low_bat_chg="); 
	if (NULL == substr) {
		btb_lbc_sts = false;
		pr_info("%s: OPPO_BTB: btb_flag not find in cmdline\n", __func__);
		return 0;
	}

	substr += strlen("btb_low_bat_chg=");
	/*
	 * 原厂实现没有检查结尾：如果 btb_low_bat_chg= 是 cmdline 最后一项
	 * （后面没有空格）或者值超过 31 字节，会越过字符串结尾继续读并写穿
	 * btb_cmdline[32]（arch_initcall 阶段的越界写）。这里按 NUL/空格/
	 * 缓冲区大小同时截断。
	 */
	for (i = 0; substr[i] && substr[i] != ' ' &&
		    i < (int)sizeof(btb_cmdline) - 1; i++)
		btb_cmdline[i] = substr[i];

	btb_cmdline[i] = '\0';

	if (btb_cmdline[0] == '1')
		btb_lbc_sts = true;

	pr_info("%s: OPPO_BTB: %s, lbc_sts = %d\n", __func__, btb_cmdline, btb_lbc_sts);
	return 1;
}

static ssize_t lbc_read_proc(struct file *file, char __user *buf,
		size_t count,loff_t *off)
{
	char page[16] = {0};
	int len = 0;
	unsigned int low_bat_chg = 0;

	if (!btb_lbc_sts)
		return -EFAULT;

	if (true == btb_lbc_sts)
		low_bat_chg = 1;

	pr_info("%s: OPPO_BTB: lbc_read_proc: %d\n", __func__, low_bat_chg);

	len = sprintf(page,"%d",low_bat_chg);

	if (len > *off)
		len -= *off;
	else
		len = 0;

	if (copy_to_user(buf, page, (len < count ? len : count)))
		return -EFAULT;

	*off += len < count ? len : count;
	return (len < count ? len : count);

}

struct proc_ops lbc_proc_fops = {
	.proc_read = lbc_read_proc,
};

static int __init oppo_project_init(void)
{
	int ret = 0;
	struct proc_dir_entry *pentry;
	void __iomem *serialID_addr = NULL;

	btb_lbc_sts_init();
	serialID_addr = ioremap(QFPROM_RAW_SERIAL_NUM, 4); 
	if (serialID_addr) {
		g_SerialID = __raw_readl(serialID_addr); 
		iounmap(serialID_addr); 
		printk(KERN_EMERG "serialID 0x%x\n", g_SerialID);
	} else {
		g_SerialID = 0xffffffff;
	}

	oppoVersion = proc_mkdir("oppoVersion", NULL);
	if (!oppoVersion) {
		pr_err("can't create oppoVersion proc\n");
		goto ERROR_INIT_VERSION;
	}

	pentry = proc_create("prjVersion", S_IRUGO, oppoVersion, &prjVersion_proc_fops);
	if (!pentry) {
		pr_err("create prjVersion proc failed.\n");
		goto ERROR_INIT_VERSION;
	}

	pentry = proc_create("pcbVersion", S_IRUGO, oppoVersion, &pcbVersion_proc_fops);
	if (!pentry) {
		pr_err("create pcbVersion proc failed.\n");
		goto ERROR_INIT_VERSION;
	}

	pentry = proc_create("operatorName", S_IRUGO, oppoVersion, &operatorName_proc_fops);
	if (!pentry) {
		pr_err("create operatorName proc failed.\n");
		goto ERROR_INIT_VERSION;
	}

	pentry = proc_create("modemType", S_IRUGO, oppoVersion, &modemType_proc_fops);
	if (!pentry) {
		pr_err("create modemType proc failed.\n");
		goto ERROR_INIT_VERSION;
	}

	pentry = proc_create("secureType", S_IRUGO, oppoVersion, &secureType_proc_fops);
	if (!pentry) {
		pr_err("create secureType proc failed.\n");
		goto ERROR_INIT_VERSION;
	}

	pentry = proc_create("serialID", S_IRUGO, oppoVersion, &serialID_proc_fops);
	if (!pentry) {
		pr_err("create serialID proc failed.\n");
		goto ERROR_INIT_VERSION;
	}

	pentry = proc_create("low_bat_chg", S_IRUGO, oppoVersion, &lbc_proc_fops);
	if (!pentry) {
		pr_err("create low_bat_chg proc failed.\n");
		goto ERROR_INIT_VERSION;
	}

	return ret;

ERROR_INIT_VERSION:
	remove_proc_entry("oppoVersion", NULL);
	return -ENOENT;
}
arch_initcall(oppo_project_init);

MODULE_DESCRIPTION("OPPO project version");
MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("Joshua <gyx@oppo.com>");
