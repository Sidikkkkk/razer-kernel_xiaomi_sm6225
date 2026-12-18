### AnyKernel3 Ramdisk Mod Script
## razer kernel - Redmi 10C (fog/rain/wind)

### AnyKernel setup
properties() { '
kernel.string=razer kernel (Linux 4.19.325 | BakaSU)
do.devicecheck=1
do.modules=0
do.systemless=1
do.cleanup=1
do.cleanuponabort=0
device.name1=fog
device.name2=rain
device.name3=wind
supported.versions=
supported.patchlevels=
'; }

### AnyKernel install
BLOCK=boot;
IS_SLOT_DEVICE=1;
RAMDISK_COMPRESSION=auto;
PATCH_VBMETA_FLAG=auto;

. tools/ak3-core.sh;

ui_print " ";
ui_print "  razer kernel for Redmi 10C (fog/rain/wind)";
ui_print "  Linux 4.19.325 | BakaSU (manual hooks)";
ui_print " ";

split_boot;
flash_boot;
