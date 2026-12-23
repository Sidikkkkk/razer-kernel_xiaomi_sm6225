// SPDX-License-Identifier: GPL-2.0-only
/*
 * Oplus procfs & oplus_chg sysfs compatibility layer for ColorOS/OOS ports
 * Based on Danda420's oplus_stub_nodes.c, adapted for Redmi 10C (fog / SM6225).
 */
#include <linux/module.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/uaccess.h>
#include <linux/sysfs.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/delay.h>
#include <linux/uidgid.h>
#include <linux/user_namespace.h>
#include <linux/power_supply.h>
#include <linux/seq_file.h>
#include <linux/version.h>
#include <linux/wait.h>
#include <linux/math64.h>
#include <linux/jiffies.h>
#include <linux/sched.h>
#ifdef CONFIG_TP_COMMON
#include <linux/input/tp_common.h>
#endif

static char ufs_read_mb[32] = "0\n";
static char ufs_write_mb[32] = "0\n";
static char lcd_info[64] = "fog_ips_60hz\n";

static bool smart_chg_enable = true;
static bool input_suspended;
static int cool_down_level;
static int bcc_current_ma;
static int chg_up_limit_value;
static int otg_switch;

static struct class *oplus_chg_class;
static struct device *oplus_chg_battery_dev;
static struct device *oplus_chg_usb_dev;
static struct device *oplus_chg_common_dev;
static struct device *oplus_chg_ac_dev;
static int dt2w_proc_state;

static ssize_t dt2w_proc_read(struct file *file, char __user *buf,
			      size_t count, loff_t *ppos)
{
	char out[4];
	int state = dt2w_proc_state;

#ifdef CONFIG_TP_COMMON
	state = tp_common_get_double_tap();
#endif
	scnprintf(out, sizeof(out), "%d\n", state ? 1 : 0);
	return simple_read_from_buffer(buf, count, ppos, out, strlen(out));
}

static ssize_t dt2w_proc_write(struct file *file, const char __user *buf,
			       size_t count, loff_t *ppos)
{
	char kbuf[8] = { 0 };
	size_t len = min(count, sizeof(kbuf) - 1);
	bool enable;

	if (copy_from_user(kbuf, buf, len))
		return -EFAULT;

	enable = (kbuf[0] != '0' && kbuf[0] != '\0' && kbuf[0] != '\n');
	dt2w_proc_state = enable ? 1 : 0;
#ifdef CONFIG_TP_COMMON
	tp_common_set_double_tap(enable);
#endif
	return count;
}

static const struct file_operations dt2w_proc_fops = {
	.owner = THIS_MODULE,
	.read = dt2w_proc_read,
	.write = dt2w_proc_write,
	.llseek = default_llseek,
};

#define QUICK_CHARGE_NORMAL	0
#define QUICK_CHARGE_FAST	1
#define QUICK_CHARGE_FLASH	2
#define QUICK_CHARGE_TURBO	3
#define QUICK_CHARGE_SUPER	4

#define PROTOCOL_NORMAL		0
#define PROTOCOL_PD		4
#define PROTOCOL_PD_PPS		5

/* Redmi 10C (fog) nominal design capacity in uAh */
#define FOG_DESIGN_CAP_UAH	5000000

static void set_proc_owner(struct proc_dir_entry *entry)
{
	if (entry)
		proc_set_user(entry, make_kuid(&init_user_ns, 0),
			      make_kgid(&init_user_ns, 1000));
}

static int get_psy_prop_fallback(const char *primary, const char *fallback,
				 enum power_supply_property prop, int *out)
{
	struct power_supply *psy;
	union power_supply_propval val = { 0 };
	int rc = -ENODEV;

	psy = power_supply_get_by_name(primary);
	if (psy) {
		rc = power_supply_get_property(psy, prop, &val);
		power_supply_put(psy);
		if (!rc) {
			*out = val.intval;
			return 0;
		}
	}

	if (fallback) {
		psy = power_supply_get_by_name(fallback);
		if (psy) {
			rc = power_supply_get_property(psy, prop, &val);
			power_supply_put(psy);
			if (!rc) {
				*out = val.intval;
				return 0;
			}
		}
	}

	return rc;
}

static int get_usb_type(void)
{
	int usb_type = POWER_SUPPLY_USB_TYPE_UNKNOWN;

	if (get_psy_prop_fallback("usb", NULL, POWER_SUPPLY_PROP_USB_TYPE,
				  &usb_type))
		usb_type = POWER_SUPPLY_USB_TYPE_UNKNOWN;
	return usb_type;
}

static int get_adapter_power_mw(void)
{
	int v_uv = 0, i_ua = 0, qct = 0, online = 0;

	if (get_psy_prop_fallback("usb", NULL, POWER_SUPPLY_PROP_ONLINE, &online) ||
	    !online)
		return 0;

	if (!get_psy_prop_fallback("usb", NULL, POWER_SUPPLY_PROP_VOLTAGE_NOW, &v_uv) &&
	    !get_psy_prop_fallback("usb", NULL, POWER_SUPPLY_PROP_CURRENT_MAX, &i_ua) &&
	    v_uv > 0 && i_ua > 0) {
		s64 mw = div_s64((s64)v_uv * (s64)i_ua, 1000000000LL);
		if (mw > 0)
			return (int)mw;
	}

	if (!get_psy_prop_fallback("usb", NULL, POWER_SUPPLY_PROP_QUICK_CHARGE_TYPE, &qct) &&
	    qct >= QUICK_CHARGE_FAST)
		return 18000;

	return 10000;
}

static u8 get_quick_charge_type(void)
{
	int qct = 0;
	int power_mw;

	if (!get_psy_prop_fallback("usb", NULL, POWER_SUPPLY_PROP_QUICK_CHARGE_TYPE, &qct) &&
	    qct > 0)
		return (u8)min(qct, QUICK_CHARGE_SUPER);

	power_mw = get_adapter_power_mw();
	if (power_mw >= 15000 || get_usb_type() == POWER_SUPPLY_USB_TYPE_PD_PPS)
		return QUICK_CHARGE_FAST;

	return QUICK_CHARGE_NORMAL;
}

static int get_protocol_code(void)
{
	switch (get_usb_type()) {
	case POWER_SUPPLY_USB_TYPE_PD_PPS:
		return PROTOCOL_PD_PPS;
	case POWER_SUPPLY_USB_TYPE_PD:
	case POWER_SUPPLY_USB_TYPE_PD_DRP:
		return PROTOCOL_PD;
	default:
		return PROTOCOL_NORMAL;
	}
}

static int get_charge_full_design_uah(void)
{
	int design = 0;

	if (!get_psy_prop_fallback("battery", "bms",
				   POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN, &design) &&
	    design > 0)
		return design;

	return FOG_DESIGN_CAP_UAH;
}

static int get_charge_full_uah(void)
{
	int full = 0;

	if (!get_psy_prop_fallback("battery", "bms",
				   POWER_SUPPLY_PROP_CHARGE_FULL, &full) &&
	    full > 0)
		return full;

	return get_charge_full_design_uah();
}

static int get_soh(void)
{
	int full = get_charge_full_uah();
	int design = get_charge_full_design_uah();

	if (full > 0 && design > 0) {
		int soh = (int)div_s64((s64)full * 100LL, design);
		return clamp(soh, 1, 100);
	}
	return 100;
}

static const char *health_str(int h)
{
	switch (h) {
	case POWER_SUPPLY_HEALTH_GOOD:        return "Good";
	case POWER_SUPPLY_HEALTH_OVERHEAT:    return "Overheat";
	case POWER_SUPPLY_HEALTH_DEAD:        return "Dead";
	case POWER_SUPPLY_HEALTH_OVERVOLTAGE: return "Overvoltage";
	case POWER_SUPPLY_HEALTH_COLD:        return "Cold";
	case POWER_SUPPLY_HEALTH_WARM:        return "Warm";
	case POWER_SUPPLY_HEALTH_COOL:        return "Cool";
	default:                              return "Unknown";
	}
}

static ssize_t ufs_read_mb_read(struct file *file, char __user *buf,
				size_t count, loff_t *ppos)
{
	return simple_read_from_buffer(buf, count, ppos, ufs_read_mb,
				       strlen(ufs_read_mb));
}

static ssize_t ufs_read_mb_write(struct file *file, const char __user *buf,
				 size_t count, loff_t *ppos)
{
	if (count >= sizeof(ufs_read_mb))
		return -EINVAL;
	if (copy_from_user(ufs_read_mb, buf, count))
		return -EFAULT;
	ufs_read_mb[count] = '\0';
	return count;
}

static const struct file_operations ufs_read_mb_fops = {
	.read = ufs_read_mb_read,
	.write = ufs_read_mb_write,
};

static ssize_t ufs_write_mb_read(struct file *file, char __user *buf,
				 size_t count, loff_t *ppos)
{
	return simple_read_from_buffer(buf, count, ppos, ufs_write_mb,
				       strlen(ufs_write_mb));
}

static ssize_t ufs_write_mb_write(struct file *file, const char __user *buf,
				  size_t count, loff_t *ppos)
{
	if (count >= sizeof(ufs_write_mb))
		return -EINVAL;
	if (copy_from_user(ufs_write_mb, buf, count))
		return -EFAULT;
	ufs_write_mb[count] = '\0';
	return count;
}

static const struct file_operations ufs_write_mb_fops = {
	.read = ufs_write_mb_read,
	.write = ufs_write_mb_write,
};

static ssize_t dummy_sink_write(struct file *file, const char __user *buf,
				size_t count, loff_t *ppos)
{
	return count;
}

static ssize_t dummy_zero_read(struct file *file, char __user *buf,
			       size_t count, loff_t *ppos)
{
	return simple_read_from_buffer(buf, count, ppos, "0\n", 2);
}

static const struct file_operations dummy_sink_fops = {
	.read = dummy_zero_read,
	.write = dummy_sink_write,
};

static ssize_t devinfo_lcd_read(struct file *file, char __user *buf,
				size_t count, loff_t *ppos)
{
	return simple_read_from_buffer(buf, count, ppos, lcd_info,
				       strlen(lcd_info));
}

static ssize_t devinfo_lcd_write(struct file *file, const char __user *buf,
				 size_t count, loff_t *ppos)
{
	if (count >= sizeof(lcd_info))
		return -EINVAL;
	if (copy_from_user(lcd_info, buf, count))
		return -EFAULT;
	lcd_info[count] = '\0';
	return count;
}

static const struct file_operations devinfo_lcd_fops = {
	.read = devinfo_lcd_read,
	.write = devinfo_lcd_write,
};

static ssize_t devinfo_lcd_s_read(struct file *file, char __user *buf,
				  size_t count, loff_t *ppos)
{
	return simple_read_from_buffer(buf, count, ppos, "none\n", 5);
}

static const struct file_operations devinfo_lcd_s_fops = {
	.read = devinfo_lcd_s_read,
	.write = dummy_sink_write,
};

static int batt_health_show(struct seq_file *m, void *v)
{
	int soc = -1, health = -1, cycles = 0;
	int charge_full = get_charge_full_uah();
	int charge_full_design = get_charge_full_design_uah();
	int soh = get_soh();

	get_psy_prop_fallback("battery", "bms", POWER_SUPPLY_PROP_CAPACITY, &soc);
	get_psy_prop_fallback("battery", "bms", POWER_SUPPLY_PROP_HEALTH, &health);
	get_psy_prop_fallback("battery", "bms", POWER_SUPPLY_PROP_CYCLE_COUNT, &cycles);

	seq_printf(m, "soc:                %d%%\n", soc);
	seq_printf(m, "health:             %s\n", health >= 0 ? health_str(health) : "Good");
	seq_printf(m, "cycle_count:        %d\n", cycles);
	seq_printf(m, "charge_full:        %d mAh\n", charge_full / 1000);
	seq_printf(m, "charge_full_design: %d mAh\n", charge_full_design / 1000);
	seq_printf(m, "soh:                %d%%\n", soh);
	seq_printf(m, "smart_charge:       %s\n", smart_chg_enable ? "enabled" : "disabled");
	seq_puts(m,   "charge_limit:       100%\n");
	seq_printf(m, "input_suspended:    %s\n", input_suspended ? "yes" : "no");
	return 0;
}

static int batt_health_open(struct inode *inode, struct file *file)
{
	return single_open(file, batt_health_show, NULL);
}

static const struct file_operations batt_health_ops = {
	.open = batt_health_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static ssize_t fast_charge_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n",
			 get_quick_charge_type() >= QUICK_CHARGE_FAST ? 1 : 0);
}
static DEVICE_ATTR_RO(fast_charge);

static ssize_t fast_chg_type_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	int power_mw = get_adapter_power_mw();
	int usb_type = get_usb_type();
	int type = 0;

	if (power_mw >= 15000 || get_quick_charge_type() >= QUICK_CHARGE_FAST)
		type = 1;
	else if (usb_type == POWER_SUPPLY_USB_TYPE_PD ||
		 usb_type == POWER_SUPPLY_USB_TYPE_PD_DRP)
		type = 3;

	return scnprintf(buf, PAGE_SIZE, "%d\n", type);
}
static DEVICE_ATTR_RO(fast_chg_type);

static ssize_t ppschg_ing_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n",
			 get_usb_type() == POWER_SUPPLY_USB_TYPE_PD_PPS ? 1 : 0);
}
static DEVICE_ATTR_RO(ppschg_ing);

static ssize_t ppschg_power_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	if (get_usb_type() != POWER_SUPPLY_USB_TYPE_PD_PPS)
		return scnprintf(buf, PAGE_SIZE, "0\n");
	return scnprintf(buf, PAGE_SIZE, "%d\n", get_adapter_power_mw());
}
static DEVICE_ATTR_RO(ppschg_power);

static ssize_t battery_fcc_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", get_charge_full_uah() / 1000);
}
static DEVICE_ATTR_RO(battery_fcc);

static ssize_t battery_rm_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	int soc = 0;
	int fcc = get_charge_full_uah() / 1000;

	get_psy_prop_fallback("battery", "bms", POWER_SUPPLY_PROP_CAPACITY, &soc);
	return scnprintf(buf, PAGE_SIZE, "%d\n", (fcc * clamp(soc, 0, 100)) / 100);
}
static DEVICE_ATTR_RO(battery_rm);

static ssize_t soh_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", get_soh());
}
static DEVICE_ATTR_RO(soh);

static ssize_t gauge_car_c_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return soh_show(dev, attr, buf);
}
static DEVICE_ATTR_RO(gauge_car_c);

static ssize_t battery_notify_code_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "0\n");
}
static DEVICE_ATTR_RO(battery_notify_code);

static ssize_t smart_charging_enable_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", smart_chg_enable ? 1 : 0);
}

static ssize_t smart_charging_enable_store(struct device *dev, struct device_attribute *attr,
					   const char *buf, size_t count)
{
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	smart_chg_enable = !!val;
	return count;
}
static DEVICE_ATTR(smart_charging_enable, 0664, smart_charging_enable_show,
		   smart_charging_enable_store);

static ssize_t charging_protect_level_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "100\n");
}

static ssize_t charging_protect_level_store(struct device *dev, struct device_attribute *attr,
					    const char *buf, size_t count)
{
	return count;
}
static DEVICE_ATTR(charging_protect_level, 0664, charging_protect_level_show,
		   charging_protect_level_store);

static int set_battery_input_suspend(bool suspend)
{
	struct power_supply *psy;
	union power_supply_propval val = { .intval = suspend ? 1 : 0 };
	int rc;

	psy = power_supply_get_by_name("battery");
	if (!psy)
		return -ENODEV;

	rc = power_supply_set_property(psy, POWER_SUPPLY_PROP_INPUT_SUSPEND, &val);
	power_supply_put(psy);
	if (!rc)
		input_suspended = suspend;
	return rc;
}

static int get_battery_input_suspend(void)
{
	int val = input_suspended ? 1 : 0;

	get_psy_prop_fallback("battery", NULL, POWER_SUPPLY_PROP_INPUT_SUSPEND, &val);
	return val ? 1 : 0;
}

static ssize_t mmi_charging_enable_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", !get_battery_input_suspend());
}

static ssize_t mmi_charging_enable_store(struct device *dev, struct device_attribute *attr,
					 const char *buf, size_t count)
{
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	set_battery_input_suspend(!val);
	return count;
}
static DEVICE_ATTR(mmi_charging_enable, 0664, mmi_charging_enable_show,
		   mmi_charging_enable_store);

static ssize_t input_suspend_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", get_battery_input_suspend());
}

static ssize_t input_suspend_store(struct device *dev, struct device_attribute *attr,
				   const char *buf, size_t count)
{
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	set_battery_input_suspend(!!val);
	return count;
}
static DEVICE_ATTR(input_suspend, 0664, input_suspend_show, input_suspend_store);

static ssize_t cool_down_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", cool_down_level);
}

static ssize_t cool_down_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	int val;

	if (kstrtoint(buf, 10, &val) || val < 0)
		return -EINVAL;
	cool_down_level = val;
	return count;
}
static DEVICE_ATTR(cool_down, 0664, cool_down_show, cool_down_store);

static ssize_t bcc_current_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", bcc_current_ma);
}

static ssize_t bcc_current_store(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	int val;

	if (kstrtoint(buf, 10, &val) || val < 0)
		return -EINVAL;
	bcc_current_ma = min(val, 4000);
	return count;
}
static DEVICE_ATTR(bcc_current, 0664, bcc_current_show, bcc_current_store);

static ssize_t design_capacity_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", get_charge_full_design_uah() / 1000);
}
static DEVICE_ATTR_RO(design_capacity);

static ssize_t battery_type_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "Li-poly\n");
}
static DEVICE_ATTR_RO(battery_type);

static ssize_t chip_soc_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	int soc = 0;

	get_psy_prop_fallback("battery", "bms", POWER_SUPPLY_PROP_CAPACITY, &soc);
	return scnprintf(buf, PAGE_SIZE, "%d\n", clamp(soc, 0, 100));
}
static DEVICE_ATTR_RO(chip_soc);

static ssize_t ui_soc_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return chip_soc_show(dev, attr, buf);
}
static DEVICE_ATTR_RO(ui_soc);

static ssize_t smooth_soc_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return chip_soc_show(dev, attr, buf);
}
static DEVICE_ATTR_RO(smooth_soc);

static ssize_t smartchg_soh_support_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", get_soh());
}
static DEVICE_ATTR_RO(smartchg_soh_support);

static struct attribute *oplus_chg_battery_attrs[] = {
	&dev_attr_fast_charge.attr,
	&dev_attr_fast_chg_type.attr,
	&dev_attr_ppschg_ing.attr,
	&dev_attr_ppschg_power.attr,
	&dev_attr_battery_fcc.attr,
	&dev_attr_battery_rm.attr,
	&dev_attr_soh.attr,
	&dev_attr_gauge_car_c.attr,
	&dev_attr_battery_notify_code.attr,
	&dev_attr_smart_charging_enable.attr,
	&dev_attr_charging_protect_level.attr,
	&dev_attr_mmi_charging_enable.attr,
	&dev_attr_input_suspend.attr,
	&dev_attr_cool_down.attr,
	&dev_attr_bcc_current.attr,
	&dev_attr_design_capacity.attr,
	&dev_attr_battery_type.attr,
	&dev_attr_chip_soc.attr,
	&dev_attr_ui_soc.attr,
	&dev_attr_smooth_soc.attr,
	&dev_attr_smartchg_soh_support.attr,
	NULL,
};
static const struct attribute_group oplus_chg_battery_group = {
	.attrs = oplus_chg_battery_attrs,
};

static ssize_t usb_status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "0\n");
}
static DEVICE_ATTR_RO(usb_status);

static ssize_t otg_online_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "0\n");
}
static DEVICE_ATTR_RO(otg_online);

static ssize_t otg_switch_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", otg_switch);
}

static ssize_t otg_switch_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	otg_switch = !!val;
	return count;
}
static DEVICE_ATTR(otg_switch, 0664, otg_switch_show, otg_switch_store);

static struct attribute *oplus_chg_usb_attrs[] = {
	&dev_attr_usb_status.attr,
	&dev_attr_otg_online.attr,
	&dev_attr_otg_switch.attr,
	NULL,
};
static const struct attribute_group oplus_chg_usb_group = {
	.attrs = oplus_chg_usb_attrs,
};

static ssize_t protocol_type_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", get_protocol_code());
}
static DEVICE_ATTR_RO(protocol_type);

static ssize_t ui_power_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", get_adapter_power_mw());
}
static DEVICE_ATTR_RO(ui_power);

static ssize_t cpa_power_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return ui_power_show(dev, attr, buf);
}
static DEVICE_ATTR_RO(cpa_power);

static ssize_t plc_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "0\n");
}
static DEVICE_ATTR_RO(plc);

static ssize_t adapter_power_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return ui_power_show(dev, attr, buf);
}
static DEVICE_ATTR_RO(adapter_power);

static ssize_t chg_up_limit_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", chg_up_limit_value);
}

static ssize_t chg_up_limit_store(struct device *dev, struct device_attribute *attr,
				  const char *buf, size_t count)
{
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;
	chg_up_limit_value = val;
	return count;
}
static DEVICE_ATTR(chg_up_limit, 0664, chg_up_limit_show, chg_up_limit_store);

static DECLARE_WAIT_QUEUE_HEAD(mutual_cmd_wq);
static int mutual_cmd_val;

static ssize_t mutual_cmd_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	wait_event_interruptible_timeout(mutual_cmd_wq, false, msecs_to_jiffies(30000));
	return scnprintf(buf, PAGE_SIZE, "%d\n", mutual_cmd_val);
}

static ssize_t mutual_cmd_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	if (sscanf(buf, "%d", &mutual_cmd_val) == 1)
		wake_up_interruptible(&mutual_cmd_wq);
	return count;
}
static DEVICE_ATTR_RW(mutual_cmd);

static ssize_t charger_wattage_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", get_adapter_power_mw() / 1000);
}
static DEVICE_ATTR_RO(charger_wattage);

static struct attribute *oplus_chg_common_attrs[] = {
	&dev_attr_protocol_type.attr,
	&dev_attr_ui_power.attr,
	&dev_attr_cpa_power.attr,
	&dev_attr_plc.attr,
	&dev_attr_adapter_power.attr,
	&dev_attr_chg_up_limit.attr,
	&dev_attr_mutual_cmd.attr,
	&dev_attr_charger_wattage.attr,
	NULL,
};
static const struct attribute_group oplus_chg_common_group = {
	.attrs = oplus_chg_common_attrs,
};

static ssize_t ac_online_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "0\n");
}
static DEVICE_ATTR_RO(ac_online);

static struct attribute *oplus_chg_ac_attrs[] = {
	&dev_attr_ac_online.attr,
	NULL,
};
static const struct attribute_group oplus_chg_ac_group = {
	.attrs = oplus_chg_ac_attrs,
};

static struct device *oplus_chg_create_dev(const char *name, int minor,
					   const struct attribute_group *grp)
{
	struct device *dev;
	int rc;

	dev = device_create(oplus_chg_class, NULL, MKDEV(0, minor), NULL, "%s", name);
	if (IS_ERR(dev))
		return dev;

	rc = sysfs_create_group(&dev->kobj, grp);
	if (rc) {
		device_destroy(oplus_chg_class, MKDEV(0, minor));
		return ERR_PTR(rc);
	}
	return dev;
}

static int __init oplus_stub_nodes_init(void)
{
	struct proc_dir_entry *oplus_storage, *io_metrics, *forever;
	struct proc_dir_entry *oplus_scheduler, *sched_assist;
	struct proc_dir_entry *oplus_afs, *oplus_mem, *oplus_healthinfo;
	struct proc_dir_entry *devinfo, *proc_storage, *charger_dir;
	struct proc_dir_entry *touchpanel_dir;

	set_proc_owner(proc_create("bootprof", 0666, NULL, &dummy_sink_fops));
	set_proc_owner(proc_create("theiaPwkReport", 0666, NULL, &dummy_sink_fops));

	proc_storage = proc_mkdir("storage", NULL);
	if (proc_storage) {
		set_proc_owner(proc_storage);
		set_proc_owner(proc_create("buf_log", 0666, proc_storage, &dummy_sink_fops));
	}

	oplus_storage = proc_mkdir("oplus_storage", NULL);
	if (oplus_storage) {
		set_proc_owner(oplus_storage);
		io_metrics = proc_mkdir("io_metrics", oplus_storage);
		if (io_metrics) {
			set_proc_owner(io_metrics);
			forever = proc_mkdir("forever", io_metrics);
			if (forever) {
				set_proc_owner(forever);
				set_proc_owner(proc_create("ufs_total_read_size_mb", 0666,
							   forever, &ufs_read_mb_fops));
				set_proc_owner(proc_create("ufs_total_write_size_mb", 0666,
							   forever, &ufs_write_mb_fops));
			}
		}
	}

	oplus_scheduler = proc_mkdir("oplus_scheduler", NULL);
	if (oplus_scheduler) {
		set_proc_owner(oplus_scheduler);
		sched_assist = proc_mkdir("sched_assist", oplus_scheduler);
		if (sched_assist) {
			set_proc_owner(sched_assist);
			set_proc_owner(proc_create("sched_assist_scene", 0666,
						   sched_assist, &dummy_sink_fops));
			set_proc_owner(proc_create("sched_impt_task", 0666,
						   sched_assist, &dummy_sink_fops));
			set_proc_owner(proc_create("im_flag_app", 0666,
						   sched_assist, &dummy_sink_fops));
			set_proc_owner(proc_create("im_flag", 0666,
						   sched_assist, &dummy_sink_fops));
			set_proc_owner(proc_create("ux_task", 0666,
						   sched_assist, &dummy_sink_fops));
		}
	}

	oplus_afs = proc_mkdir("oplus_afs_config", NULL);
	if (oplus_afs) {
		set_proc_owner(oplus_afs);
		set_proc_owner(proc_create("afs_config", 0666, oplus_afs, &dummy_sink_fops));
	}

	oplus_mem = proc_mkdir("oplus_mem", NULL);
	if (oplus_mem) {
		set_proc_owner(oplus_mem);
		set_proc_owner(proc_create("memory_monitor", 0666, oplus_mem, &dummy_sink_fops));
		set_proc_owner(proc_create("swappiness_para", 0666, oplus_mem, &dummy_sink_fops));
	}

	oplus_healthinfo = proc_mkdir("oplus_healthinfo", NULL);
	if (oplus_healthinfo) {
		set_proc_owner(oplus_healthinfo);
		set_proc_owner(proc_create("swappiness_para", 0666,
					   oplus_healthinfo, &dummy_sink_fops));
	}

	devinfo = proc_mkdir("devinfo", NULL);
	if (devinfo) {
		set_proc_owner(devinfo);
		set_proc_owner(proc_create("lcd", 0666, devinfo, &devinfo_lcd_fops));
		set_proc_owner(proc_create("lcd_s", 0666, devinfo, &devinfo_lcd_s_fops));
	}

	charger_dir = proc_mkdir("oplus_charger", NULL);
	if (charger_dir) {
		set_proc_owner(charger_dir);
		set_proc_owner(proc_create("batt_health", 0444, charger_dir, &batt_health_ops));
	}

	touchpanel_dir = proc_mkdir("touchpanel", NULL);
	if (touchpanel_dir) {
		set_proc_owner(touchpanel_dir);
		set_proc_owner(proc_create("double_tap_enable", 0666,
					   touchpanel_dir, &dt2w_proc_fops));
		set_proc_owner(proc_create("gesture_enable", 0666,
					   touchpanel_dir, &dt2w_proc_fops));
	}

	oplus_chg_class = class_create(THIS_MODULE, "oplus_chg");
	if (!IS_ERR_OR_NULL(oplus_chg_class)) {
		oplus_chg_battery_dev = oplus_chg_create_dev("battery", 0, &oplus_chg_battery_group);
		oplus_chg_usb_dev = oplus_chg_create_dev("usb", 1, &oplus_chg_usb_group);
		oplus_chg_common_dev = oplus_chg_create_dev("common", 2, &oplus_chg_common_group);
		oplus_chg_ac_dev = oplus_chg_create_dev("ac", 3, &oplus_chg_ac_group);
	}

	return 0;
}

static void __exit oplus_stub_nodes_exit(void)
{
	if (!IS_ERR_OR_NULL(oplus_chg_class)) {
		if (!IS_ERR_OR_NULL(oplus_chg_ac_dev)) {
			sysfs_remove_group(&oplus_chg_ac_dev->kobj, &oplus_chg_ac_group);
			device_destroy(oplus_chg_class, MKDEV(0, 3));
		}
		if (!IS_ERR_OR_NULL(oplus_chg_common_dev)) {
			sysfs_remove_group(&oplus_chg_common_dev->kobj, &oplus_chg_common_group);
			device_destroy(oplus_chg_class, MKDEV(0, 2));
		}
		if (!IS_ERR_OR_NULL(oplus_chg_usb_dev)) {
			sysfs_remove_group(&oplus_chg_usb_dev->kobj, &oplus_chg_usb_group);
			device_destroy(oplus_chg_class, MKDEV(0, 1));
		}
		if (!IS_ERR_OR_NULL(oplus_chg_battery_dev)) {
			sysfs_remove_group(&oplus_chg_battery_dev->kobj, &oplus_chg_battery_group);
			device_destroy(oplus_chg_class, MKDEV(0, 0));
		}
		class_destroy(oplus_chg_class);
	}
}

module_init(oplus_stub_nodes_init);
module_exit(oplus_stub_nodes_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Danda");
