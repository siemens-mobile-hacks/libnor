# libnor

A C11 library that reads, programs and erases parallel NOR flash, also while code runs from the same flash.

- It finds the size, blocks, times and features of the flash through CFI.
- It supports the Intel (`0x0001`, `0x0003`), Intel M18 and ST M58PR (`0x0200`) and AMD (`0x0002`) command sets.
- It needs a 16-bit flash that the CPU sees at one continuous, uncached address range.

## Use

```cmake
add_subdirectory(third_party/libnor)
target_link_libraries(firmware PRIVATE libnor::nor)
```

```c
#include <nor-block.h>

static nor_die_t die;

bool flash_init(volatile void *base) {
	return nor_probe(&die, base);
}

/* Call this once at start. It unlocks only your data. */
bool flash_unlock_data(void) {
	return nor_sync_set_lock(&die, DATA_OFFSET, DATA_SIZE, false) == NOR_STATUS_DONE;
}

/* data has the size of the block. The block is erased only if this is necessary. */
bool flash_write_block(uint32_t offset, const uint8_t *data) {
	nor_block_t block;
	return nor_get_block(&die, offset, &block) && nor_block_write(&die, &block, data).status == NOR_STATUS_DONE;
}

/* The target must be blank. M18 and M58PR flashes have more rules, see below. */
bool flash_append(uint32_t offset, const void *data, uint32_t size) {
	return nor_sync_program(&die, offset, data, size).status == NOR_STATUS_DONE;
}
```

Many flashes lock all blocks at power-on and after a hardware reset.
Program and erase functions do not change the locks. They return `NOR_STATUS_LOCKED` for a locked block.

For data that changes rarely, unlock the block before a write and lock it again after the write.

## Read while another thread writes

A direct memory read from a busy partition returns the status of the flash, not the data.
Put `nor_sync_read_start()` and `nor_sync_read_stop()` around the direct read:

```c
bool settings_load(settings_t *settings) {
	if (nor_sync_read_start(&die, SETTINGS_OFFSET, sizeof(*settings)) != NOR_STATUS_DONE)
		return false;
	*settings = *(const settings_t *) (FLASH_BASE + SETTINGS_OFFSET);
	nor_sync_read_stop(&die, SETTINGS_OFFSET, sizeof(*settings));
	return true;
}
```

Many threads can read at the same time. A read does not wait for work in a different partition, and does not stop it.

If the same partition is busy, the read suspends the program or erase. The last reader of the partition continues it.
If the operation ends sooner than a suspend takes (approximately 20 µs), the read waits for the end.
A read of the block that is erased always waits for the end of the erase.

Read all related data between one start and one stop. Between them, call no libnor function that writes, erases or locks.
Keep this time short, because a program or erase in this partition cannot continue. If the reads never pause, it cannot finish.

`nor_sync_read()` does these steps for each 1 KB and copies the data.

## Divide the flash into partitions

While one partition is busy, the CPU can read data and run code from the others. `die.partition_size` contains the size, for example 2 MB on L18 or 8 MB on 512-Mbit M18.

- Start the file system at a partition boundary and keep code out of its partitions. Then libnor does not mask interrupts during a write to the file system.
- Put settings that you read frequently in a different partition from the file system. Then a read does not suspend the erase.
- Make `nor_impl_is_code()` compare the range with the location of the code. If it always returns true, libnor always masks interrupts.

If `die.partition_size` equals `die.size`, the flash has no partitions.

## Port to your OS

Write these six functions:

| Function | What it does |
|---|---|
| `nor_impl_get_time_us()` | Returns a 32-bit microsecond clock. The clock must also count while interrupts are masked. |
| `nor_impl_sleep_us()` | Lets other threads run. It can return early. |
| `nor_impl_lock()` | Takes the mutex of the die. A mutex with priority inheritance is best. If `mask_irq` is true, it then masks the interrupts. |
| `nor_impl_unlock()` | Does the opposite. |
| `nor_impl_is_code()` | Tells if code runs from this range of the die. Interrupt handlers are also code. |
| `nor_impl_wait_irq()` | Tells if a masked interrupt waits. |

FreeRTOS example. `board_*()` and `FIRMWARE_*` come from your system.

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

bool flash_init(volatile void *base) {
	port.mutex = xSemaphoreCreateMutex();
	if (port.mutex == NULL || !nor_probe(&die, base))
		return false;
	die.context = &port;
	return true;
}

__nor_xip uint32_t nor_impl_get_time_us(void) {
	return board_get_time_us();
}

__nor_xip void nor_impl_sleep_us(uint32_t us) {
	TickType_t ticks = pdMS_TO_TICKS(us / 1000);
	if (ticks > 0) {
		vTaskDelay(ticks);
	} else {
		taskYIELD();
	}
}

__nor_xip void nor_impl_lock(nor_die_t *locked_die, bool mask_irq) {
	flash_port_t *flash_port = locked_die->context;
	xSemaphoreTake(flash_port->mutex, portMAX_DELAY);
	if (mask_irq)
		flash_port->irq_state = board_mask_irq();
}

__nor_xip void nor_impl_unlock(nor_die_t *locked_die, bool mask_irq) {
	flash_port_t *flash_port = locked_die->context;
	if (mask_irq)
		board_restore_irq(flash_port->irq_state);
	xSemaphoreGive(flash_port->mutex);
}

__nor_xip bool nor_impl_is_code(const nor_die_t *_die, uint32_t offset, uint32_t size) {
	return offset < FIRMWARE_OFFSET + FIRMWARE_SIZE && FIRMWARE_OFFSET < offset + size;
}

__nor_xip bool nor_impl_wait_irq(uint32_t _us) {
	return board_is_irq_pending();
}
```

If no code runs from the flash, `nor_impl_is_code()` and `nor_impl_wait_irq()` return false, and `mask_irq` is always false.

## Flash that does not finish

`NOR_STATUS_TIMEOUT` means that the flash is still busy after its time limit. Its partition does not return data.

libnor then sends no new commands. Calls that need the busy partition or a new operation return `NOR_STATUS_TIMEOUT`.
Reads of other partitions work. When the flash is ready again, the next call works.

If the partition contains code, libnor cannot return, because the CPU cannot run the code. Use a watchdog to reset the system.

## Run code from the same flash

The CPU cannot read a partition while the flash programs or erases a part of it.
If the partition contains code, libnor masks the interrupts for this time.

When an interrupt waits, libnor suspends the operation, lets the interrupt run and continues.
If the flash cannot suspend the operation, the interrupt waits until the end.

1. Define the RAM sections in a header:

   ```c
   #define __nor_xip __attribute__((section(".ramtext.nor")))
   #define __nor_xip_data __attribute__((section(".ramtext.nor_const")))
   ```

2. Give the header to libnor:

   ```cmake
   target_compile_definitions(nor PUBLIC NOR_CONFIG_FILE="nor-config.h")
   target_include_directories(nor PUBLIC config)
   ```

3. In the linker script, put these sections and all functions that `nor_impl_*()` call into RAM. [tests/xip-image.ld](tests/xip-image.ld) shows how to make the linker find mistakes.
4. Keep the stack, `nor_die_t`, its context and the data to program in RAM.

This works only on a single-core CPU.

## Several chips

- Use one `nor_die_t` for each die. Give each die its own mutex through `die.context`. While one die erases, you can use the others.
- If two chip selects show the two halves of one die, map them to adjacent addresses. Use one `nor_die_t`.

## API

`nor-block.h` and `nor-sync.h` wait for the result. Do not call them from an interrupt handler.

| Function | What it does |
|---|---|
| `nor_block_write()` | Erases, programs and verifies a block. Skips all steps that are not necessary. |
| `nor_sync_read()`, `nor_sync_program()`, `nor_sync_erase()` | Read, program or erase the flash |
| `nor_sync_read_start()`, `nor_sync_read_stop()` | Start and stop a direct memory read |
| `nor_sync_blank_check()` | Lets the flash check that a block is completely erased. Only M18 and M58PR flashes can do this. |
| `nor_sync_set_lock()`, `nor_sync_efa_set_lock()` | Lock or unlock all blocks in a range |
| `nor_sync_get_lock()` | Reads the lock of a block |
| `nor_sync_efa_read()`, `nor_sync_efa_program()` | Access the EFA, a small second array of some Intel and ST flashes |
| `nor_sync_otp_read()`, `nor_sync_otp_program()` | Access the OTP. You cannot erase it. |
| `nor_sync_otp_lock()`, `nor_sync_otp_get_lock()` | Lock OTP segments forever; read the lock of a segment |

`nor.h` never waits and does not need the port. Start an operation and call `nor_poll()` until the status is not `NOR_STATUS_BUSY`:

```c
static volatile nor_status_t erase_status;

bool flash_erase_start(uint32_t offset) {
	nor_block_t block;
	if (!nor_get_block(&die, offset, &block) || nor_erase_start(&die, &block) != NOR_STATUS_DONE)
		return false;
	erase_status = NOR_STATUS_BUSY;
	return true;
}

/* Call this from a timer. */
void flash_on_timer(void) {
	if (erase_status == NOR_STATUS_BUSY)
		erase_status = nor_poll(&die, NOR_OPERATION_ERASE, board_get_time_us()).status;
}
```

| Function | What it does |
|---|---|
| `nor_probe()`, `nor_reset()` | Find the die; stop all operations |
| `nor_get_block()`, `nor_efa_get_block()` | Find the block at an offset |
| `nor_get_program_size()` | Returns how many bytes one program operation can write |
| `nor_program_start()`, `nor_erase_start()` | Start an operation |
| `nor_blank_check_start()` | Starts a blank check. Get the result with `NOR_OPERATION_ERASE`. |
| `nor_efa_program_start()`, `nor_otp_program_start()` | Start to program one 16-bit word |
| `nor_otp_lock_start()` | Starts to lock one OTP segment forever |
| `nor_poll()` | Continues an operation and returns its result one time |
| `nor_get_access()`, `nor_get_read_access()` | Tell if a program, erase or read is possible now |
| `nor_suspend_start()`, `nor_suspend_poll()`, `nor_resume()` | Suspend and continue an operation |
| `nor_set_lock()`, `nor_get_lock()` | Set or read the lock of one block. Return `NOR_STATUS_BUSY` during an operation. |
| `nor_efa_read()`, `nor_otp_read()`, `nor_otp_get_lock()` | Read the EFA, the OTP or the lock of an OTP segment. Return `NOR_STATUS_BUSY` during an operation. |
| `nor_dump_cfi()` | Copies the ID and CFI words |

Calls for one die must not overlap. [src/nor.h](src/nor.h) and [src/nor-sync.h](src/nor-sync.h) contain the exact rules and all status codes.

## Small writes on M18 and M58PR flashes

On most flashes you can program a few bytes at any blank offset. Intel M18 and ST M58PR flashes (command set `0x0200`) have more rules.

These flashes divide each block into regions of 1024 bytes (`die.program_unit`). The data decides how you can use a region:

| | Full region | Small parts |
|---|---|---|
| Use it for | Large data | Headers and small records |
| Location of the data | Any byte | Only the first 16 bytes (`die.append_size`) of every 32 bytes |
| Start of a program | The start of the region | Any offset |
| Programs before the next erase | One | Many |

With small parts, the second 16 bytes of every 32 bytes must stay blank:

```text
offset in the region:  0       16       32       48       64
                       |  data | 0xFF   |  data  | 0xFF   | ...
```

One call can write many small parts if the data has `0xFF` between them. `nor_sync_program()` splits the data at the regions and selects the commands.

A full region can be shorter than 1024 bytes, but you cannot use the remaining bytes before the next erase.

This example adds 16-byte records to an erased, unlocked block. It works on all flashes:

```c
#define RECORD_SIZE 16

uint32_t log_get_offset(uint32_t index) {
	uint32_t step = die.append_size != 0 ? 2 * die.append_size : RECORD_SIZE;
	return LOG_OFFSET + index * step;
}

bool log_write(uint32_t index, const void *record) {
	return nor_sync_program(&die, log_get_offset(index), record, RECORD_SIZE).status == NOR_STATUS_DONE;
}
```

You can program the same record again to change more bits from 1 to 0, for example to mark it as deleted.

`nor_block_write()` always writes full regions, thus you can ignore these rules if you use only this function.

## Check that a block is erased

If power fails during an erase, the block can read as `0xFF` but fail later. `nor_sync_blank_check()` finds such blocks:

```c
bool block_prepare(const nor_block_t *block) {
	return nor_sync_blank_check(&die, block).status == NOR_STATUS_DONE ||
		nor_sync_erase(&die, block).status == NOR_STATUS_DONE;
}
```

On other flashes the check returns `NOR_STATUS_UNSUPPORTED`, thus this example erases the block.

The check takes approximately 3 ms, and you cannot suspend it. The CPU cannot read any part of the flash during this time. If code runs from the same flash, interrupts stay masked during the full check.

## Lock the OTP

You cannot remove an OTP lock. No command, reset or power cycle opens the segment again.

First program and verify the data, then lock it:

```c
bool serial_write(uint32_t offset, const void *serial, uint32_t size) {
	uint8_t readback[SERIAL_SIZE];
	return size <= sizeof(readback) &&
		nor_sync_otp_program(&die, offset, serial, size).status == NOR_STATUS_DONE &&
		nor_sync_otp_read(&die, offset, readback, size) == NOR_STATUS_DONE &&
		memcmp(readback, serial, size) == 0 &&
		nor_sync_otp_lock(&die, offset, size).status == NOR_STATUS_DONE;
}
```

The flash locks full segments, thus the lock also closes the free bytes of each segment in the range.
`die.otp_regions` contains the offsets and sizes of the segments:

| Flash | Offset | Segments for your data |
|---|---|---|
| Intel, ST | `0x0A` | 1 of 8 bytes |
| Intel, ST with a second lock word | `0x14` | 16 of 16 bytes |
| AMD | `0x100` | 1 of 256 bytes |

The factory uses the bytes before the first segment.

On S29WS-N flashes, you can program the register with the OTP lock only one time. This register also selects the protection mode of the sectors. If you need a different mode, select it before you lock the OTP.

## Tests

The tests need a built [pmb887x-emu](https://github.com/siemens-mobile-hacks/pmb887x-emu) in `../pmb887x-emu` or in `$PMB887X_EMU`, `arm-none-eabi-gcc` and `socat`.

```sh
tests/run.sh -j 4                  # all tests, all flashes
tests/run.sh -b l18-top suspend    # one test, one flash
tests/check-xip.sh                 # RAM placement, after run.sh
```
