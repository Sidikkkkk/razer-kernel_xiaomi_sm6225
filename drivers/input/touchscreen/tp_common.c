#include <linux/export.h>
#include <linux/errno.h>
#include <linux/input/tp_common.h>

bool capacitive_keys_enabled;
struct kobject *touchpanel_kobj;
static struct tp_common_ops *double_tap_ops_ptr;
static struct kobj_attribute double_tap_kattr =
	__ATTR(double_tap, (S_IWUSR | S_IRUGO), NULL, NULL);

#define TS_ENABLE_FOPS(type)                                                   \
	int tp_common_set_##type##_ops(struct tp_common_ops *ops)              \
	{                                                                      \
		static struct kobj_attribute kattr =                           \
			__ATTR(type, (S_IWUSR | S_IRUGO), NULL, NULL);         \
		kattr.show = ops->show;                                        \
		kattr.store = ops->store;                                      \
		return sysfs_create_file(touchpanel_kobj, &kattr.attr);        \
	}

TS_ENABLE_FOPS(capacitive_keys)
TS_ENABLE_FOPS(reversed_keys)

int tp_common_set_double_tap_ops(struct tp_common_ops *ops)
{
	if (!ops || !touchpanel_kobj)
		return -EINVAL;

	double_tap_ops_ptr = ops;
	double_tap_kattr.show = ops->show;
	double_tap_kattr.store = ops->store;
	return sysfs_create_file(touchpanel_kobj, &double_tap_kattr.attr);
}
EXPORT_SYMBOL_GPL(tp_common_set_double_tap_ops);

int tp_common_set_double_tap(bool enable)
{
	const char *val = enable ? "1\n" : "0\n";

	if (!double_tap_ops_ptr || !double_tap_ops_ptr->store)
		return -ENODEV;

	return double_tap_ops_ptr->store(touchpanel_kobj, &double_tap_kattr,
					 val, 2) < 0 ? -EIO : 0;
}
EXPORT_SYMBOL_GPL(tp_common_set_double_tap);

int tp_common_get_double_tap(void)
{
	char buf[16] = { 0 };
	ssize_t ret;

	if (!double_tap_ops_ptr || !double_tap_ops_ptr->show)
		return 0;

	ret = double_tap_ops_ptr->show(touchpanel_kobj, &double_tap_kattr, buf);
	if (ret <= 0)
		return 0;

	return buf[0] == '1' ? 1 : 0;
}
EXPORT_SYMBOL_GPL(tp_common_get_double_tap);

static int __init tp_common_init(void)
{
	touchpanel_kobj = kobject_create_and_add("touchpanel", NULL);
	if (!touchpanel_kobj)
		return -ENOMEM;

	return 0;
}

core_initcall(tp_common_init);
