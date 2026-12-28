# libnor

libnor is a C11 library for parallel NOR flash.
It reads, programs, erases, locks and unlocks the flash.
It can do this while the system executes code from the same flash.

- The core does not wait and does not use a mutex. Your system starts an operation and polls it.
- The synchronous layer adds functions that return when the operation is complete.
- The library does not allocate memory.

## Supported flash

| Command set | CFI code | Examples |
|---|---|---|
| Intel | `0x0001`, `0x0003` | Intel L18, W18, K3 |
| Intel M18 | `0x0200` | Numonyx M18, ST M58PR |
| AMD | `0x0002` | Spansion S29WS-N |

libnor reads the size, the blocks, the times and the features from the CFI table of the flash.

The flash must obey these conditions:

- The data bus of the flash is 16 bits wide.
- The CPU sees the full die at one continuous, uncached address range.
- The die has a CFI table with a maximum of 8 erase regions.

The tests run in the [pmb887x-emu](https://github.com/siemens-mobile-hacks/pmb887x-emu) emulator.
The library is not tested on real hardware.

## Terms

| Term | Meaning |
|---|---|
| Die | One flash chip with its own commands and status. One package can contain more than one die. |
| Block | The smallest area that you can erase. |
| Partition | An area that you cannot read while the die programs or erases a part of it. You can read the other partitions. |
| Array | The primary memory of the die. |
| EFA | A small second array. Only some dies have it. |
| OTP | A small memory that you can program but not erase. |

## Add libnor to your build

1. Add the library to your CMake project:

   ```cmake
   add_subdirectory(third_party/libnor)
   target_link_libraries(firmware PRIVATE libnor::nor)
   ```

2. Write the five `nor_impl_*()` functions. See [Write the port](#write-the-port).
3. If the system executes code from the flash, put libnor into RAM. See [Execute code from the flash](#execute-code-from-the-flash).

If you use only the core, `nor.h`, the port is not necessary.

## Quick start

This example finds the die and writes one full block.

```c
#include <nor-block.h>

static nor_die_t die;
static nor_sync_t sync;

bool storage_init(volatile void *flash_base) {
	if (!nor_probe(&die, flash_base))
		return false;
	sync = (nor_sync_t) { .die = &die };
	return true;
}

bool storage_write_block(uint32_t offset, const uint8_t *data) {
	nor_block_t block;
	if (!nor_get_block(&die, offset, &block))
		return false;
	return nor_block_write(&sync, &block, data).status == NOR_STATUS_DONE;
}
```

`data` must contain `block.size` bytes.

Interrupts and threads must not use the flash during `nor_probe()` and `nor_reset()`.

## Write the port

The synchronous layer calls these functions. Your system must supply them.

| Function | Task |
|---|---|
| `nor_impl_get_time_us()` | Return a 32-bit microsecond clock. |
| `nor_impl_sleep_us()` | Wait. An early return is permitted. |
| `nor_impl_lock()` | Get exclusive access to the die. |
| `nor_impl_unlock()` | Release the die. |
| `nor_impl_wait_irq()` | Tell libnor if a masked interrupt waits. |

Obey these rules:

- The clock must count through all 32 bits and then start again at 0.
- The clock must continue to count while interrupts are masked.
- `hides_code` is true when the operation makes the code in the die unavailable. Then `nor_impl_lock()` must also mask each interrupt that has its handler in the die. This includes FIQ.
- `nor_impl_unlock()` must put the interrupt mask back to its previous state.
- `nor_impl_wait_irq()` can sleep for a maximum of `us` microseconds. When `us` is 0, it must return immediately.
- An interrupt handler must not call the synchronous functions.

libnor gives the `context` pointer from `nor_sync_t` to each function. Use it for the data of your port.

### System without an OS

`board_*()` are functions of your system.
This system has no threads, thus the lock only masks the interrupts.

```c
#include <nor-sync.h>

static uint32_t irq_state;

__nor_xip uint32_t nor_impl_get_time_us(void *_context) {
	return board_get_time_us();
}

__nor_xip void nor_impl_sleep_us(void *_context, uint32_t us) {
	uint32_t start_us = board_get_time_us();
	do {
		board_serve_watchdog();
	} while (board_get_time_us() - start_us < us);
}

__nor_xip void nor_impl_lock(void *_context, bool hides_code) {
	if (hides_code)
		irq_state = board_mask_irq();
}

__nor_xip void nor_impl_unlock(void *_context, bool hides_code) {
	if (hides_code)
		board_restore_irq(irq_state);
}

__nor_xip bool nor_impl_wait_irq(void *_context, uint32_t _us) {
	return board_is_irq_pending();
}
```

### FreeRTOS

Use one mutex for each die.
Do not use the tick counter as the clock. It stops while interrupts are masked.

```c
#include <FreeRTOS.h>
#include <semphr.h>
#include <task.h>

#include <nor-sync.h>

typedef struct flash_port_t flash_port_t;

struct flash_port_t {
	SemaphoreHandle_t mutex;
	uint32_t irq_state;
};

static nor_die_t die;
static flash_port_t port;
nor_sync_t flash_sync = { .die = &die, .context = &port };

__nor_xip uint32_t nor_impl_get_time_us(void *_context) {
	return board_get_time_us();
}

__nor_xip void nor_impl_sleep_us(void *_context, uint32_t us) {
	TickType_t ticks = pdMS_TO_TICKS(us / 1000);
	if (ticks > 0) {
		vTaskDelay(ticks);
	} else {
		taskYIELD();
	}
}

__nor_xip void nor_impl_lock(void *context, bool hides_code) {
	flash_port_t *flash_port = context;
	xSemaphoreTake(flash_port->mutex, portMAX_DELAY);
	if (hides_code)
		flash_port->irq_state = board_mask_irq();
}

__nor_xip void nor_impl_unlock(void *context, bool hides_code) {
	flash_port_t *flash_port = context;
	if (hides_code)
		board_restore_irq(flash_port->irq_state);
	xSemaphoreGive(flash_port->mutex);
}

__nor_xip bool nor_impl_wait_irq(void *_context, uint32_t _us) {
	return board_is_irq_pending();
}

bool flash_init(volatile void *flash_base) {
	port.mutex = xSemaphoreCreateMutex();
	return port.mutex != NULL && nor_probe(&die, flash_base);
}
```

A short wait calls `taskYIELD()`, because a delay of one tick is much longer than one program operation.

### Zephyr

This port is for a die that contains no code that the system executes. Keep `code_size` at 0.

```c
#include <zephyr/kernel.h>

#include <nor-sync.h>

K_MUTEX_DEFINE(flash_mutex);

uint32_t nor_impl_get_time_us(void *_context) {
	return (uint32_t) k_ticks_to_us_floor64(k_uptime_ticks());
}

void nor_impl_sleep_us(void *_context, uint32_t us) {
	k_usleep(us);
}

void nor_impl_lock(void *_context, bool _hides_code) {
	k_mutex_lock(&flash_mutex, K_FOREVER);
}

void nor_impl_unlock(void *_context, bool _hides_code) {
	k_mutex_unlock(&flash_mutex);
}

bool nor_impl_wait_irq(void *_context, uint32_t _us) {
	return false;
}
```

## Execute code from the flash

While a partition is busy, the CPU cannot execute code from it.
libnor masks the interrupts, does the operation, and examines `nor_impl_wait_irq()`.
If an interrupt waits, libnor suspends the operation, lets the interrupt run, and then continues the operation.

Some dies cannot suspend each operation. The interrupts then stay masked until the operation is complete.
The `can_suspend_*` fields of `nor_die_t` show what the die can do.

1. Write a configuration header, for example `nor-config.h`:

   ```c
   #pragma once

   #define __nor_xip		__attribute__((section(".ramtext.nor")))
   #define __nor_xip_data	__attribute__((section(".ramtext.nor_const")))
   ```

2. Give the header to libnor and to your port:

   ```cmake
   target_compile_definitions(nor PUBLIC NOR_CONFIG_FILE="nor-config.h")
   target_include_directories(nor PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/config)
   ```

3. Put the `.ramtext.*` sections into RAM in your linker script.
4. Put all functions that the port calls into RAM. This includes the functions of the compiler library, for example `memset`.
5. Tell the synchronous layer where the code is:

   ```c
   sync = (nor_sync_t) {
   	.die = &die,
   	.code_offset = FIRMWARE_OFFSET,
   	.code_size = FIRMWARE_SIZE,
   };
   ```

These items must also be in RAM: the stack, `nor_die_t`, `nor_sync_t`, the context and the data that you program.

Let the linker find errors. `NOCROSSREFS_TO` stops the link if code in RAM refers to code in the flash.
[tests/xip-image.ld](tests/xip-image.ld) is a full example.

CAUTION: This mode is only for a system with one CPU core. A second core can execute code from the busy partition.

## Synchronous API

Include `nor-sync.h`. For `nor_block_write()`, include `nor-block.h`.

| Function | Task |
|---|---|
| `nor_block_write()` | Make a block equal to the data. |
| `nor_sync_read()` | Read the array. |
| `nor_sync_program()` | Program the array. |
| `nor_sync_erase()` | Erase one block. |
| `nor_sync_set_lock()`, `nor_sync_get_lock()` | Lock or unlock a block, or read its lock. |
| `nor_sync_efa_read()`, `nor_sync_efa_program()` | Read or program the EFA. |
| `nor_sync_otp_read()`, `nor_sync_otp_program()` | Read or program the OTP. |

`nor_block_write()` erases the block only if this is necessary. It unlocks the block and does not lock it again.
If the power fails during `nor_block_write()`, the block can lose its data.

Use `nor_sync_read()` for data in a partition that can be busy.
A usual memory read from a busy partition gives the status of the die, not the data.

This example adds a record to a log:

```c
nor_status_t log_append(uint32_t offset, const void *record, uint32_t size) {
	nor_block_t block;
	if (!nor_get_block(&die, offset, &block))
		return NOR_STATUS_INVALID;

	nor_status_t status = nor_sync_set_lock(&sync, &block, false);
	if (status != NOR_STATUS_DONE && status != NOR_STATUS_UNSUPPORTED)
		return status;
	return nor_sync_program(&sync, offset, record, size).status;
}
```

## Core API

Include `nor.h`. These functions do not wait for the end of an operation.
Calls for one die must not occur at the same time.
Give the current microsecond clock in `now_us`.

| Function | Task |
|---|---|
| `nor_probe()` | Find the die and fill `nor_die_t`. |
| `nor_reset()` | Set all partitions to the read mode and clear the operations. |
| `nor_dump_cfi()` | Copy the identification and CFI words. Return the number of words. |
| `nor_get_block()`, `nor_efa_get_block()` | Find the block that contains an offset. |
| `nor_get_program_size()` | Get the maximum size of one program operation at an offset. |
| `nor_program_start()`, `nor_erase_start()` | Start an operation in the array. `nor_erase_start()` also erases an EFA block. |
| `nor_efa_program_start()`, `nor_otp_program_start()` | Start to program one 16-bit word. |
| `nor_efa_read()`, `nor_otp_read()` | Read the EFA or the OTP. |
| `nor_set_lock()`, `nor_get_lock()` | Set or read the lock of a block. |
| `nor_poll()` | Continue the operation and get its result. |
| `nor_get_access()` | Tell if an operation can start now. |
| `nor_get_read_access()` | Tell if a read from the array is possible now. |
| `nor_suspend_start()`, `nor_suspend_poll()`, `nor_resume()` | Suspend and continue an operation. |

`nor_poll()` gives the result of an operation one time. The next operation of the same type can start only after that.

### Erase from a timer interrupt

This example erases a block in the background. Other code can read the flash during the erase.
Call all these functions from the same timer interrupt, or mask this interrupt during the call.

```c
#include <string.h>

#include <nor.h>

static nor_die_t die;
static nor_status_t erase_status = NOR_STATUS_DONE;

bool flash_erase_start(uint32_t offset) {
	nor_block_t block;
	if (!nor_get_block(&die, offset, &block))
		return false;
	if (nor_erase_start(&die, &block) != NOR_STATUS_DONE)
		return false;
	erase_status = NOR_STATUS_BUSY;
	return true;
}

void flash_on_timer(void) {
	if (erase_status == NOR_STATUS_BUSY || erase_status == NOR_STATUS_SUSPENDED)
		erase_status = nor_poll(&die, NOR_OPERATION_ERASE, board_get_time_us()).status;
}

bool flash_try_read(uint32_t offset, void *data, uint32_t size) {
	uint32_t now_us = board_get_time_us();
	nor_access_t access = nor_get_read_access(&die, offset, size, now_us);
	if (access == NOR_ACCESS_NEEDS_SUSPEND)
		nor_suspend_start(&die, now_us);
	if (access != NOR_ACCESS_READY)
		return false;

	memcpy(data, (const void *) (die.base + offset), size);
	nor_resume(&die, NOR_OPERATION_ERASE, now_us);
	return true;
}
```

If `flash_try_read()` returns false, call it again after the next timer interrupt.
Do this until it returns true. If you stop before that, the erase can stay suspended.

The code of this example must not be in the partition that you erase.

## Results

| Status | Meaning |
|---|---|
| `NOR_STATUS_DONE` | The operation is complete. |
| `NOR_STATUS_BUSY` | An operation is not complete. Try again later. |
| `NOR_STATUS_SUSPENDED` | The operation is suspended. |
| `NOR_STATUS_INVALID` | The range or the alignment is incorrect, or there is no operation to poll. |
| `NOR_STATUS_LOCKED` | The block is locked. |
| `NOR_STATUS_VPP_LOW` | The program voltage is too low. |
| `NOR_STATUS_PROGRAM_FAILED` | The die did not program the data. |
| `NOR_STATUS_ERASE_FAILED` | The die did not erase the block. |
| `NOR_STATUS_SEQUENCE_ERROR` | The die did not accept the command sequence. |
| `NOR_STATUS_REGION_REWRITE` | Command set `0x0200`: the area already contains data. Erase the block first. |
| `NOR_STATUS_TIMEOUT` | The operation was longer than the maximum time. |
| `NOR_STATUS_NOT_BLANK` | `nor_block_write()`: the block is not blank after the erase. |
| `NOR_STATUS_MISMATCH` | `nor_block_write()`: the data in the block is incorrect. |
| `NOR_STATUS_UNSUPPORTED` | libnor cannot control the locks of this die. |

`nor_result_t` also contains the offset of the failure and the status word of the die.

## Limits of the flash

- A program operation can only change bits from 1 to 0. Erase the block to set the bits to 1.
- Many Intel dies lock all blocks when the power comes on. Unlock a block before you change it.
- If the power fails during an erase, the block can read as blank but not accept data. Erase the block again.
- An offset in the array, the EFA or the OTP starts at 0. The three offsets are independent.
- To program the EFA or the OTP, use an even offset and an even size.
- On a die with command set `0x0200`, program full units of `program_unit` bytes. As an alternative, program parts of `append_size` bytes. Count the parts from 0 and use only the even parts. Do not use the two methods in one unit.

CAUTION: You cannot erase the OTP. A program operation in the OTP is permanent. libnor does not program the words that lock the OTP.

## Tests

The tests need a built copy of pmb887x-emu in `../pmb887x-emu`. To use a different directory, set `PMB887X_EMU`.
Install `arm-none-eabi-gcc`, CMake and `socat`.
Run `run.sh` before `check-xip.sh`, because `check-xip.sh` uses its build.

```sh
tests/run.sh -j 4                      # all tests on all flash types
tests/run.sh -b l18-top suspend        # one test on one flash type
tests/check-xip.sh                     # find libnor code that is not in RAM
```

The flash types are in [tests/boards](tests/boards).

## License

[MIT](LICENSE)
