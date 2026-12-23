// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2018-2020 Oplus. All rights reserved.
 * Adapted for Xiaomi SM6225 (fog) ColorOS/OOS ports (safe, no SM8250 QFPROM MMIO).
 */
#include <linux/uaccess.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/kernel.h>
#include <linux/proc_fs.h>
#include <linux/fs.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <linux/uidgid.h>
#include <linux/user_namespace.h>

#include <oplus/system/oplus_project.h>

#define UINT2Ptr(n)	((void *)(uintptr_t)(n))
#define Ptr2UINT32(p)	((u32)(uintptr_t)(p))

/* OnePlus 8T (KB2000) ColorOS 13.1 donor project id */
#define FOG_OPLUS_PROJECT	20806
#define FOG_OPLUS_MODEM_TYPE	11

#define PROJECT_VERSION		(0x1)
#define PCB_VERSION		(0x2)
#define RF_INFO			(0x3)
#define MODEM_TYPE		(0x4)
#define OPLUS_BOOTMODE		(0x5)
#define SECURE_TYPE		(0x6)
#define SECURE_STAGE		(0x7)
#define OCP_NUMBER		(0x8)
#define SERIAL_NUMBER		(0x9)
#define ENG_VERSION		(0xA)
#define CONFIDENTIAL_STATUS	(0xB)
#define CDT_INTEGRITY		(0xC)
#define OPLUS_FEATURE		(0xD)
#define OPERATOR_NAME		(0xE)
#define PROJECT_TEST		(0x1F)

static struct proc_dir_entry *oplus_info;
static bool cdt_integrity = true;

static void set_proc_owner(struct proc_dir_entry *entry)
{
	if (entry)
		proc_set_user(entry, make_kuid(&init_user_ns, 0),
			      make_kgid(&init_user_ns, 1000));
}

static int __init cdt_setup(char *str)
{
	if (str && str[0] == '0')
		cdt_integrity = false;
	return 1;
}
__setup("cdt_integrity=", cdt_setup);

unsigned int get_project(void)
{
	return FOG_OPLUS_PROJECT;
}
EXPORT_SYMBOL(get_project);

unsigned int get_prj(void)
{
	return FOG_OPLUS_PROJECT;
}
EXPORT_SYMBOL(get_prj);

unsigned int is_project(int project)
{
	return (get_project() == (unsigned int)project) ? 1 : 0;
}
EXPORT_SYMBOL(is_project);

unsigned int is_new_cdt(void)
{
	return 1;
}
EXPORT_SYMBOL(is_new_cdt);

unsigned int get_PCB_Version(void)
{
	return T6;
}
EXPORT_SYMBOL(get_PCB_Version);

unsigned int get_Oplus_Boot_Mode(void)
{
	return NORMAL_MODE;
}
EXPORT_SYMBOL(get_Oplus_Boot_Mode);

int32_t get_Modem_Version(void)
{
	return FOG_OPLUS_MODEM_TYPE;
}
EXPORT_SYMBOL(get_Modem_Version);

int32_t get_Operator_Version(void)
{
	return 0;
}
EXPORT_SYMBOL(get_Operator_Version);

unsigned int get_dtsiNo(void)
{
	return 0;
}
EXPORT_SYMBOL(get_dtsiNo);

unsigned int get_audio(void)
{
	return 0;
}
EXPORT_SYMBOL(get_audio);

unsigned int get_cdt_version(void)
{
	return 2;
}
EXPORT_SYMBOL(get_cdt_version);

unsigned int get_eng_version(void)
{
	return OEM_RELEASE;
}
EXPORT_SYMBOL(get_eng_version);

bool oplus_daily_build(void)
{
	return false;
}
EXPORT_SYMBOL(oplus_daily_build);

bool is_confidential(void)
{
	return false;
}
EXPORT_SYMBOL(is_confidential);

uint32_t get_oplus_feature(enum F_INDEX index)
{
	return 0;
}
EXPORT_SYMBOL(get_oplus_feature);

#define SERIALNO_LEN 16
unsigned int get_serialID(void)
{
	unsigned int serial_id = 0xFFFFFFFF;
	char *ptr;
	char serialno[SERIALNO_LEN + 1] = { 0 };

	if (!saved_command_line)
		return serial_id;

	ptr = strstr(saved_command_line, "androidboot.serialno=");
	if (!ptr)
		return serial_id;

	ptr += strlen("androidboot.serialno=");
	strlcpy(serialno, ptr, sizeof(serialno));
	if (sscanf(serialno, "%x", &serial_id) != 1)
		serial_id = 0xFFFFFFFF;

	return serial_id;
}
EXPORT_SYMBOL(get_serialID);

static int project_read_func(struct seq_file *s, void *v)
{
	void *p = s->private;

	switch (Ptr2UINT32(p)) {
	case PROJECT_VERSION:
		if (get_project() > 0x20000)
			seq_printf(s, "%X", get_project());
		else
			seq_printf(s, "%d", get_project());
		break;
	case PCB_VERSION:
		seq_printf(s, "%d", get_PCB_Version());
		break;
	case OPLUS_BOOTMODE:
		seq_printf(s, "%d", get_Oplus_Boot_Mode());
		break;
	case MODEM_TYPE:
	case RF_INFO:
		seq_printf(s, "%d", get_Modem_Version());
		break;
	case SECURE_TYPE:
	case SECURE_STAGE:
		seq_puts(s, "0");
		break;
	case OCP_NUMBER:
		seq_puts(s, "ocp: 0 0x0 0 0x0 0 0");
		break;
	case SERIAL_NUMBER:
		seq_printf(s, "0x%x", get_serialID());
		break;
	case ENG_VERSION:
		seq_printf(s, "%d", get_eng_version());
		break;
	case CONFIDENTIAL_STATUS:
		seq_printf(s, "%d", is_confidential());
		break;
	case PROJECT_TEST:
		break;
	case CDT_INTEGRITY:
		seq_printf(s, "%d", cdt_integrity);
		break;
	case OPLUS_FEATURE:
		seq_puts(s, "0,0,0,0,0,0,0,0,0,0\n");
		break;
	case OPERATOR_NAME:
		seq_printf(s, "%d", get_Operator_Version());
		break;
	default:
		seq_puts(s, "not support\n");
		break;
	}

	return 0;
}

static int projects_open(struct inode *inode, struct file *file)
{
	return single_open(file, project_read_func, PDE_DATA(inode));
}

static const struct file_operations project_info_fops = {
	.owner = THIS_MODULE,
	.open = projects_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static int __init oplus_project_init(void)
{
	static const struct {
		const char *name;
		u32 id;
	} entries[] = {
		{ "prjName", PROJECT_VERSION },
		{ "pcbVersion", PCB_VERSION },
		{ "oplusBootmode", OPLUS_BOOTMODE },
		{ "RFType", RF_INFO },
		{ "modemType", MODEM_TYPE },
		{ "operatorName", OPERATOR_NAME },
		{ "secureType", SECURE_TYPE },
		{ "secureStage", SECURE_STAGE },
		{ "ocp", OCP_NUMBER },
		{ "serialID", SERIAL_NUMBER },
		{ "engVersion", ENG_VERSION },
		{ "isConfidential", CONFIDENTIAL_STATUS },
		{ "cdt", CDT_INTEGRITY },
		{ "feature", OPLUS_FEATURE },
		{ "test", PROJECT_TEST },
	};
	int i;

	oplus_info = proc_mkdir("oplusVersion", NULL);
	if (!oplus_info)
		return -ENOMEM;
	set_proc_owner(oplus_info);

	for (i = 0; i < ARRAY_SIZE(entries); i++) {
		struct proc_dir_entry *p_entry;

		p_entry = proc_create_data(entries[i].name, 0444, oplus_info,
					   &project_info_fops,
					   UINT2Ptr(entries[i].id));
		if (!p_entry) {
			remove_proc_subtree("oplusVersion", NULL);
			return -ENOENT;
		}
		set_proc_owner(p_entry);
	}

	return 0;
}

arch_initcall(oplus_project_init);

MODULE_DESCRIPTION("OPLUS project version");
MODULE_LICENSE("GPL v2");
