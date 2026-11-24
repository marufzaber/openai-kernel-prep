# Compile-check only. These modules illustrate patterns; don't load them.
obj-m := demo_sync.o demo_ioctl.o demo_plat.o demo_dma.o demo_wait.o review_fixes.o
ccflags-y := -Wno-missing-prototypes -Wno-missing-declarations

KDIR ?= /lib/modules/$(shell uname -r)/build

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
