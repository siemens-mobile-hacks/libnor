#include "xip-image.h"

#include <test.h>

#include "flash.h"
#include "port.h"

typedef void (*xip_image_entry_t)(const nor_block_t *code);

extern const uint8_t _nor_loadaddr[], _nor_start[], _nor_end[];

/* Writes the part of the program that is linked to the NOR and runs it there. */
int main(void) {
	test_start("program that runs from the NOR it erases");
	if (!test_check("flash found", flash_mount() != 0))
		return test_finish();
	nor_die_t *die = &flash_dies[0];
	nor_sync_t sync = { .die = die };
	uint32_t offset = _nor_start - flash_get_pointer(die, 0);
	uint32_t size = _nor_end - _nor_start;
	nor_block_t code;
	bool is_found = nor_get_block(die, offset, &code);
	bool is_free = is_found && code.offset == offset && size <= code.size &&
		flash_is_blank(die, code.offset, 2 * code.size);
	if (!test_check("place for the image is blank", is_free))
		return test_finish();

	nor_sync_set_lock(&sync, &code, false);
	test_eq_u32("write the image", NOR_STATUS_DONE, nor_sync_program(&sync, offset, _nor_loadaddr, size).status);
	if (test_eq_memory("image", _nor_loadaddr, _nor_start, size))
		((xip_image_entry_t) _nor_start)(&code);
	test_eq_u32("clean the image", NOR_STATUS_DONE, nor_sync_erase(&sync, &code).status);
	return test_finish();
}
