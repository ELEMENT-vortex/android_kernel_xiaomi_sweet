# sweet: downstream qseecom (msm-4.14) ported to 6.18 as a separate module.
ccflags-y += -I$(src)/include -include $(src)/include/vortex_compat.h -ferror-limit=0 -Wno-missing-prototypes -Wno-macro-redefined -Wno-implicit-fallthrough -Wno-unused-function -Wno-error
obj-m += qseecom_dn.o
qseecom_dn-y := qseecom.o
