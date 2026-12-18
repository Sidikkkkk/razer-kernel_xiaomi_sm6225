# razer kernel — Redmi 10C (fog / rain / wind)

Custom Linux 4.19.325 kernel for the Redmi 10C / POCO C40 class devices (SM6225, Snapdragon 680).

Goals: cool, smooth and stable for daily use and gaming, with good RAM management.
Root: [BakaSU](https://github.com/Baka-SU/BakaSU) using manual hooks.

Built on top of the AOSPA vauxite / rystX work (GPL-2.0). See `COPYING`.

* `razer-scripts/apply.py` — patcher that turns the upstream snapshot into this tree
* `.github/workflows/build.yml` — builds `Image.gz` and an AnyKernel3 flashable zip
