CC      = arm-none-eabi-gcc
OBJCOPY = arm-none-eabi-objcopy
SIZE    = arm-none-eabi-size

TARGET  = Demo
BUILD_DIR = build

ARCH_FLAGS = -mcpu=cortex-m4 -mthumb -mfloat-abi=softfp -mfpu=fpv4-sp-d16

ifdef P_DROP
  ifdef TOUT
    DEFS_SINGLE = -DP_DROP_SINGLE=$(P_DROP) -DTOUT_SINGLE=$(TOUT)
  endif
endif

DEFS = \
	-DSTM32F407xx \
	-DUSE_HAL_DRIVER \
	-DHSE_VALUE=8000000 \
	-DOS_USE_SEMIHOSTING \
	-DTRACE \
	-DOS_USE_TRACE_SEMIHOSTING_DEBUG \
	-DDEBUG \
	-DUSE_FULL_ASSERT \
	-DQEMU_RUN $(DEFS_SINGLE)

CFLAGS = $(ARCH_FLAGS) $(DEFS) \
	-Og -g3 \
	-Wall -Wextra \
	-ffunction-sections -fdata-sections \
	-fmessage-length=0 -fsigned-char \
	-std=gnu11 \
	-MMD -MP

INCLUDES = \
	-Iinclude \
	-IFreeRTOS_Source/include \
	-IFreeRTOS_Source/portable/GCC/ARM_CM4F \
	-Isystem/include \
	-Isystem/include/cmsis \
	-Isystem/include/stm32f4-hal

LDFLAGS = $(ARCH_FLAGS) \
	-specs=nano.specs -nostartfiles \
	-Wl,--gc-sections \
	-Tldscripts/mem.ld -Tldscripts/libs.ld -Tldscripts/sections.ld \
	-Wl,-Map=$(BUILD_DIR)/$(TARGET).map

SRC_C = \
	src/main.c \
	src/initialize-hardware.c \
	src/led.c \
	src/write.c \
	src/stm32f4xx_hal_msp.c \
	FreeRTOS_Source/croutine.c \
	FreeRTOS_Source/event_groups.c \
	FreeRTOS_Source/list.c \
	FreeRTOS_Source/queue.c \
	FreeRTOS_Source/tasks.c \
	FreeRTOS_Source/timers.c \
	FreeRTOS_Source/portable/GCC/ARM_CM4F/port.c \
	FreeRTOS_Source/portable/MemMang/heap_4.c \
	system/src/newlib/startup.c \
	system/src/newlib/syscalls.c \
	system/src/newlib/sbrk.c \
	system/src/newlib/exit.c \
	system/src/newlib/assert.c \
	system/src/diag/trace.c \
	system/src/diag/trace-impl.c \
	system/src/cortexm/exception-handlers.c \
	system/src/cortexm/initialize-hardware.c \
	system/src/cortexm/reset-hardware.c \
	system/src/cmsis/system_stm32f4xx.c \
	system/src/cmsis/vectors_stm32f407xx.c \
	system/src/stm32f4-hal/stm32f4xx_hal.c \
	system/src/stm32f4-hal/stm32f4xx_hal_cortex.c \
	system/src/stm32f4-hal/stm32f4xx_hal_gpio.c \
	system/src/stm32f4-hal/stm32f4xx_hal_rcc.c \
	system/src/stm32f4-hal/stm32f4xx_hal_rcc_ex.c \
	system/src/stm32f4-hal/stm32f4xx_hal_pwr.c \
	system/src/stm32f4-hal/stm32f4xx_hal_pwr_ex.c \
	system/src/stm32f4-hal/stm32f4xx_hal_flash.c \
	system/src/stm32f4-hal/stm32f4xx_hal_flash_ex.c \
	system/src/stm32f4-hal/stm32f4xx_hal_dma.c \
	system/src/stm32f4-hal/stm32f4xx_hal_exti.c

OBJS = $(SRC_C:%.c=$(BUILD_DIR)/%.o)
DEPS = $(OBJS:%.o=%.d)

.PHONY: all clean run

all: $(BUILD_DIR)/$(TARGET).elf

$(BUILD_DIR)/$(TARGET).elf: $(OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS) -o $@ $^
	$(SIZE) $@

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) -c -o $@ $<

clean:
	rm -rf $(BUILD_DIR)

run: $(BUILD_DIR)/$(TARGET).elf
	qemu-system-arm \
		-machine olimex-stm32-h405 \
		-nographic -monitor none \
		-semihosting \
		-semihosting-config enable=on,target=native \
		-kernel $<

run-one: clean
	$(MAKE) run P_DROP=$(P_DROP) TOUT=$(TOUT)

-include $(DEPS)
