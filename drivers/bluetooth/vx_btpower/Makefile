# El módulo en C queda como alternativa: CONFIG_VORTEX_BTPOWER_RUST=n
ifeq ($(CONFIG_VORTEX_BTPOWER_RUST),y)
obj-$(CONFIG_VORTEX_BTPOWER) += vx_btpower_rust.o
else
obj-$(CONFIG_VORTEX_BTPOWER) += vx_btpower.o
endif
