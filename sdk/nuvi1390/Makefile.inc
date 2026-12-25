# Shared build rules for nuvi 1390 loadable ELFs and dlopen() LVGL plugins.
#
# Set either:
#   TARGET = myapp      (standalone ELF executable for /mnt/garmin/bin/)
# or:
#   PLUGIN = myapp.so   (dlopen() LVGL plugin for /mnt/garmin/apps/)

SDK_DIR   := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
REPO_ROOT ?= $(abspath $(SDK_DIR)/../..)
NUTTX_DIR ?= $(REPO_ROOT)/nuttx
APPS_DIR  ?= $(REPO_ROOT)/apps

CC := arm-none-eabi-gcc
LD := arm-none-eabi-ld

CFLAGS := -mcpu=arm926ej-s -marm -mfloat-abi=soft -Os \
          -fno-builtin -fno-common -fvisibility=hidden -mlong-calls \
          -Wall -Wextra -Wno-unused-parameter \
          -D__NuttX__ -DLV_LVGL_H_INCLUDE_SIMPLE \
          -I$(SDK_DIR)/include \
          -I$(NUTTX_DIR)/include \
          -I$(APPS_DIR)/include \
          -I$(APPS_DIR)/graphics/lvgl \
          -I$(APPS_DIR)/graphics/lvgl/lvgl \
          $(EXTRA_CFLAGS)

OBJS := $(SRCS:.c=.o)

ifdef TARGET
all: $(TARGET)

$(SDK_DIR)/crt0.o: $(SDK_DIR)/crt0.c
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(SDK_DIR)/crt0.o $(OBJS)
	$(LD) -r -e _start -T $(SDK_DIR)/gnu-elf.ld $(SDK_DIR)/crt0.o $(OBJS) -o $@
	@echo "Built standalone ELF: $@"

clean:
	rm -f $(OBJS) $(SDK_DIR)/crt0.o $(TARGET)
else ifdef PLUGIN
all: $(PLUGIN)

$(PLUGIN): $(OBJS)
	$(LD) -r -T $(SDK_DIR)/gnu-elf.ld $(OBJS) -o $@
	@echo "Built LVGL plugin: $@"

clean:
	rm -f $(OBJS) $(PLUGIN)
endif

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

.PHONY: all clean
