#include "nor-block.h"

#define NOR_BLOCK_PIECE_WORDS	64
#define NOR_BLOCK_BLANK_WORD	0xFFFFFFFF

__nor_xip static bool block_read(
	nor_die_t *die,
	const nor_block_t *block,
	uint32_t offset,
	void *data,
	uint32_t size
) {
	if (block->is_efa)
		return nor_sync_efa_read(die, block->offset + offset, data, size) == NOR_STATUS_DONE;
	return nor_sync_read(die, block->offset + offset, data, size) == NOR_STATUS_DONE;
}

/* Data that cannot be read counts as different, the next operation then returns the error. */
__nor_xip static uint32_t block_find_difference(
	nor_die_t *die,
	const nor_block_t *block,
	uint32_t offset,
	const uint8_t *data,
	uint32_t size
) {
	uint32_t piece[NOR_BLOCK_PIECE_WORDS];
	const uint8_t *bytes = (const uint8_t *) piece;
	for (uint32_t position = 0; position < size; position += sizeof(piece)) {
		uint32_t remaining = size - position;
		uint32_t piece_size = remaining < sizeof(piece) ? remaining : sizeof(piece);
		if (!block_read(die, block, offset + position, piece, piece_size))
			return position;
		for (uint32_t i = 0; i < piece_size; i++) {
			if (bytes[i] != data[position + i])
				return position + i;
		}
	}
	return size;
}

__nor_xip static bool block_is_blank(nor_die_t *die, const nor_block_t *block, uint32_t offset, uint32_t size) {
	uint32_t piece[NOR_BLOCK_PIECE_WORDS];
	for (uint32_t position = 0; position < size; position += sizeof(piece)) {
		uint32_t remaining = size - position;
		uint32_t piece_size = remaining < sizeof(piece) ? remaining : sizeof(piece);
		piece[(piece_size - 1) / sizeof(piece[0])] = NOR_BLOCK_BLANK_WORD;
		if (!block_read(die, block, offset + position, piece, piece_size))
			return false;
		for (uint32_t i = 0; i * sizeof(piece[0]) < piece_size; i++) {
			if (piece[i] != NOR_BLOCK_BLANK_WORD)
				return false;
		}
	}
	return true;
}

__nor_xip static nor_result_t block_erase(nor_die_t *die, const nor_block_t *block) {
	nor_result_t result = nor_sync_erase(die, block);
	if (result.status == NOR_STATUS_DONE && !block_is_blank(die, block, 0, block->size))
		result.status = NOR_STATUS_NOT_BLANK;
	return result;
}

__nor_xip static nor_result_t block_program(nor_die_t *die, const nor_block_t *block, const uint8_t *data) {
	uint32_t piece_size = die->buffer_size;
	nor_result_t result = { .status = NOR_STATUS_DONE, .offset = block->offset };
	for (uint32_t piece = 0; piece < block->size && result.status == NOR_STATUS_DONE; piece += piece_size) {
		if (block_find_difference(die, block, piece, data + piece, piece_size) == piece_size)
			continue;
		if (block->is_efa) {
			result = nor_sync_efa_program(die, block->offset + piece, data + piece, piece_size);
		} else {
			result = nor_sync_program(die, block->offset + piece, data + piece, piece_size);
		}
	}
	return result;
}

__nor_xip static bool block_needs_erase(nor_die_t *die, const nor_block_t *block, const uint8_t *data) {
	uint32_t piece_size = die->buffer_size;
	for (uint32_t piece = 0; piece < block->size; piece += piece_size) {
		bool is_changed = block_find_difference(die, block, piece, data + piece, piece_size) != piece_size;
		if (is_changed && !block_is_blank(die, block, piece, piece_size))
			return true;
	}
	return false;
}

__nor_xip nor_result_t nor_block_write(nor_die_t *die, const nor_block_t *block, const uint8_t *data) {
	nor_result_t result = { .status = NOR_STATUS_DONE, .offset = block->offset };
	if (block_find_difference(die, block, 0, data, block->size) == block->size)
		return result;

	bool needs_erase = block_needs_erase(die, block, data);
	if (!needs_erase) {
		result = block_program(die, block, data);
		needs_erase = result.status == NOR_STATUS_PROGRAM_FAILED || result.status == NOR_STATUS_REGION_REWRITE;
	}
	if (needs_erase) {
		result = block_erase(die, block);
		if (result.status == NOR_STATUS_DONE)
			result = block_program(die, block, data);
	}
	if (result.status != NOR_STATUS_DONE)
		return result;

	uint32_t difference = block_find_difference(die, block, 0, data, block->size);
	if (difference != block->size) {
		result.status = NOR_STATUS_MISMATCH;
		result.offset = block->offset + difference;
	}
	return result;
}
