# Makefile - Builds ARM Root Kernel (Option 1B) inside rp2350-unix-mixt/root-arm
#            without modifying rp2350-unix-lite/.

SYS_KHZ     ?= 250000
SD_SPI_MHZ  ?= 42
SD_PIO_SDIO ?= 0
INTERACTIVE ?= 0
BUILD       ?= $(CURDIR)/build-arm-$(if $(filter 1,$(INTERACTIVE)),interactive-,)$(SYS_KHZ)

.PHONY: all clean
all:
	$(MAKE) -C ../../rp2350-unix-lite SYS_KHZ=$(SYS_KHZ) SD_SPI_MHZ=$(SD_SPI_MHZ) \
	  SD_PIO_SDIO=$(SD_PIO_SDIO) INTERACTIVE=$(INTERACTIVE) BUILD=$(BUILD) \
	  EXTRA_DEFS="$(EXTRA_DEFS)" all

clean:
	rm -rf build-arm-*
