// SPDX-License-Identifier: GPL-2.0-only
/*
 * Boeffla generic wakelock blocker driver v1.1.0
 * Author: andip71, 01.09.2017
 */

#include <linux/module.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/device.h>
#include <linux/miscdevice.h>
#include <linux/printk.h>
#include <linux/string.h>
#include "boeffla_wl_blocker.h"

static char list_wl[LENGTH_LIST_WL];
static char list_wl_default[LENGTH_LIST_WL_DEFAULT];

extern char list_wl_search[LENGTH_LIST_WL_SEARCH];
extern bool wl_blocker_active;
extern bool wl_blocker_debug;

static void build_search_string(const char *list1, const char *list2)
{
	scnprintf(list_wl_search, sizeof(list_wl_search), ";%s;%s;", list1, list2);
	wl_blocker_active = strlen(list_wl_search) > 5;
}

static ssize_t wakelock_blocker_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%s\n", list_wl);
}

static ssize_t wakelock_blocker_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t n)
{
	if (n >= LENGTH_LIST_WL)
		return -EINVAL;

	if (sscanf(buf, "%254s", list_wl) != 1)
		list_wl[0] = '\0';

	build_search_string(list_wl_default, list_wl);
	return n;
}

static ssize_t wakelock_blocker_default_show(struct device *dev,
					     struct device_attribute *attr,
					     char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%s\n", list_wl_default);
}

static ssize_t wakelock_blocker_default_store(struct device *dev,
					      struct device_attribute *attr,
					      const char *buf, size_t n)
{
	if (n >= LENGTH_LIST_WL_DEFAULT)
		return -EINVAL;

	if (sscanf(buf, "%127s", list_wl_default) != 1)
		list_wl_default[0] = '\0';

	build_search_string(list_wl_default, list_wl);
	return n;
}

static ssize_t debug_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	return scnprintf(buf, PAGE_SIZE,
			 "Debug status: %d\n\nUser list: %s\nDefault list: %s\nSearch list: %s\nActive: %d\n",
			 wl_blocker_debug, list_wl, list_wl_default,
			 list_wl_search, wl_blocker_active);
}

static ssize_t debug_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	int val;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	wl_blocker_debug = (val == 1);
	return count;
}

static ssize_t version_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%s\n", BOEFFLA_WL_BLOCKER_VERSION);
}

static DEVICE_ATTR(wakelock_blocker, 0644, wakelock_blocker_show, wakelock_blocker_store);
static DEVICE_ATTR(wakelock_blocker_default, 0644, wakelock_blocker_default_show, wakelock_blocker_default_store);
static DEVICE_ATTR(debug, 0664, debug_show, debug_store);
static DEVICE_ATTR(version, 0664, version_show, NULL);

static struct attribute *boeffla_wl_blocker_attributes[] = {
	&dev_attr_wakelock_blocker.attr,
	&dev_attr_wakelock_blocker_default.attr,
	&dev_attr_debug.attr,
	&dev_attr_version.attr,
	NULL
};

static struct attribute_group boeffla_wl_blocker_control_group = {
	.attrs = boeffla_wl_blocker_attributes,
};

static struct miscdevice boeffla_wl_blocker_control_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "boeffla_wakelock_blocker",
};

static int __init boeffla_wl_blocker_init(void)
{
	int ret;

	ret = misc_register(&boeffla_wl_blocker_control_device);
	if (ret)
		return ret;

	if (sysfs_create_group(&boeffla_wl_blocker_control_device.this_device->kobj,
			       &boeffla_wl_blocker_control_group) < 0) {
		pr_err("Boeffla WL blocker: failed to create sysfs group\n");
		misc_deregister(&boeffla_wl_blocker_control_device);
		return -EINVAL;
	}

	strscpy(list_wl_default, LIST_WL_DEFAULT, sizeof(list_wl_default));
	build_search_string(list_wl_default, list_wl);
	pr_info("Boeffla WL blocker: driver version %s started\n",
		BOEFFLA_WL_BLOCKER_VERSION);

	return 0;
}

static void __exit boeffla_wl_blocker_exit(void)
{
	sysfs_remove_group(&boeffla_wl_blocker_control_device.this_device->kobj,
			   &boeffla_wl_blocker_control_group);
	misc_deregister(&boeffla_wl_blocker_control_device);
}

module_init(boeffla_wl_blocker_init);
module_exit(boeffla_wl_blocker_exit);
MODULE_LICENSE("GPL v2");
