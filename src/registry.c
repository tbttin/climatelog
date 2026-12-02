#include <stdlib.h>
#include "registry.h"

#define REG_TRY(expr) do { \
	reg_status_t _s = (expr); \
	if (_s != REG_OK) return _s; \
} while (0)

#define buf_set(b, id, val) (dyn_buf_set_at((b), (size_t)(id), &(val), sizeof((val))))

#define buf_get(b, id, out) (dyn_buf_get_at((b), (size_t)(id), (out), sizeof(*(out))))

struct dyn_buf {
	uint8_t *data;
	size_t cap_bytes;
	size_t max_bytes;
};

struct entity_registry {
	struct dyn_buf devices;

	struct dyn_buf locs;

	struct dyn_buf str_pool;
	reg_offset_t pool_used;
};

static const int REG_DYN_BUF_INIT_BYTES = 256;
static const int REG_STR_MAX_LEN = 64;
static const int REG_POOL_MAX_BYTES = 4096;

static reg_status_t dyn_buf_init(struct dyn_buf *b, size_t max_bytes);
static void dyn_buf_clear(struct dyn_buf *b);
static void dyn_buf_free(struct dyn_buf *b);
static reg_status_t dyn_buf_expand(struct dyn_buf *b, size_t bytes_needed);
static reg_status_t dyn_buf_write(struct dyn_buf *b, size_t byte_offset, const void *src, size_t nbytes);
static reg_status_t dyn_buf_read(struct dyn_buf *b, size_t byte_offset, void *dest, size_t nbytes);

static reg_status_t dyn_buf_set_at(struct dyn_buf *b, size_t index, const void *elem, size_t elem_size);
static reg_status_t dyn_buf_get_at(struct dyn_buf *b, size_t index, void *out_elem, size_t elem_size);

static reg_status_t reg_intern(struct entity_registry *reg, const char *str, reg_offset_t *out_offset);

reg_status_t reg_create(struct entity_registry **out_reg, reg_id_t max_devices, reg_id_t max_locs) {
	if (!out_reg) { return REG_ERR_NULL_PTR; }
	if (max_devices < 1 || max_locs < 1) { return REG_ERR_INVALID_ARG; }

	struct entity_registry *reg = calloc(1, sizeof(*reg));
	if (!reg) { return REG_ERR_NOMEM; }

	REG_TRY(dyn_buf_init(&reg->devices, (max_devices + 1) * sizeof(max_devices)));

	REG_TRY(dyn_buf_init(&reg->locs, (max_locs + 1) * sizeof(max_locs)));

	REG_TRY(dyn_buf_init(&reg->str_pool, REG_POOL_MAX_BYTES));
	reg->pool_used = 1;

	*out_reg = reg;
	return REG_OK;
}

void reg_clear(struct entity_registry *reg) {
	if (!reg) return;
	dyn_buf_clear(&reg->devices);
	dyn_buf_clear(&reg->locs);
	dyn_buf_clear(&reg->str_pool);
	reg->pool_used = 1;
}

void reg_destroy(struct entity_registry *reg) {
	if (!reg) return;
	dyn_buf_free(&reg->devices);
	dyn_buf_free(&reg->locs);
	dyn_buf_free(&reg->str_pool);
	*reg = (struct entity_registry){ 0 };
	free(reg);
}

reg_status_t reg_set_loc_name(struct entity_registry *reg, reg_id_t id, const char *name) {
	if (!reg || !name) { return REG_ERR_NULL_PTR; }
	if (!id) { return REG_ERR_INVALID_ID; }

	struct dyn_buf *locs = &reg->locs;
	reg_offset_t offset = 0, new_offset;
	reg_status_t status = buf_get(locs, id, &offset);

	if (status != REG_OK && status != REG_NOT_FOUND) { return status; }

	if (!offset) {
		REG_TRY(reg_intern(reg, name, &new_offset));
		REG_TRY(buf_set(locs, id, new_offset));
	} else {
		/* Ignore existed offset */
	}

	return REG_OK;
}

reg_status_t reg_get_loc_name(struct entity_registry *reg, reg_id_t id, char *out_name, size_t len) {
	if (!reg || !out_name) { return REG_ERR_NULL_PTR; }
	if (!id) { return REG_ERR_INVALID_ID; }

	struct dyn_buf *locs = &reg->locs;
	reg_offset_t offset = 0;

	REG_TRY(buf_get(locs, id, &offset));
	if (!offset) { return REG_NOT_FOUND; }

	const char *loc_name = (const char *)(reg->str_pool.data + offset);
	size_t needed = strlen(loc_name) + 1;
	if (needed > len) { return REG_ERR_BUF_TOO_SMALL; }
	memcpy(out_name, loc_name, needed);
	return REG_OK;
}

reg_status_t reg_set_dev_loc(struct entity_registry *reg, reg_id_t device_id, reg_id_t loc_id) {
	if (!reg) { return REG_ERR_NULL_PTR; }
	if (!device_id || !loc_id) { return REG_ERR_INVALID_ID; }

	REG_TRY(buf_set(&reg->devices, device_id, loc_id));

	return REG_OK;
}

reg_status_t reg_get_dev_loc(struct entity_registry *reg, reg_id_t device_id, reg_id_t *out_loc_id) {
	if (!reg || !out_loc_id) { return REG_ERR_NULL_PTR; }
	if (!device_id) { return REG_ERR_INVALID_ID; }

	struct dyn_buf *devices = &reg->devices;
	reg_id_t loc_id = 0;

	REG_TRY(buf_get(devices, device_id, &loc_id));
	if (!loc_id) { return REG_NOT_FOUND; }

	*out_loc_id = loc_id;
	return REG_OK;
}

const char *reg_strstt(reg_status_t status) {
	switch (status) {
		case REG_OK: return "Registry OK";
		case REG_NOT_FOUND: return "Not found";
		case REG_ERR_NULL_PTR: return "Null pointer";
		case REG_ERR_INVALID_ID: return "Invalid ID";
		case REG_ERR_INVALID_STR: return "Invalid string";
		case REG_ERR_INVALID_ARG: return "Invalid argument";
		case REG_ERR_BUF_TOO_SMALL: return "Output buffer too small";
		case REG_ERR_NOMEM: return "Out of memory";
		case REG_ERR_INTERNAL: return "Registry internal error";
		case REG_BUF_ERR_OUT_OF_RANGE: return "Out of range";
		case REG_BUF_ERR_BUF_FULL: return "Out of pre-setting bufer size";
		case REG_BUF_ERR_POOL_FULL: return "String buffer is full";
		default: return "Registry UNKNOWN error";
	}
}

reg_status_t dyn_buf_init(struct dyn_buf *b, size_t max_bytes) {
	size_t init_cap = (max_bytes < REG_DYN_BUF_INIT_BYTES) ? max_bytes : REG_DYN_BUF_INIT_BYTES;
	void *data = calloc(1, init_cap);
	if (!data) { return REG_ERR_NOMEM; }

	*b = (struct dyn_buf){
		.data = data,
		.cap_bytes = init_cap,
	  	.max_bytes = max_bytes
	};

	return REG_OK;
}

void dyn_buf_clear(struct dyn_buf *b) {
	if (b && b->cap_bytes) { memset(b->data, 0, b->cap_bytes); }
}

void dyn_buf_free(struct dyn_buf *b) {
	if (!b) return;
	free(b->data);
	b->data = NULL;
	b->cap_bytes = b->max_bytes = 0;
}

reg_status_t dyn_buf_expand(struct dyn_buf *b, size_t bytes_needed) {
	if (bytes_needed > b->max_bytes) { return REG_BUF_ERR_OUT_OF_RANGE; }
	if (bytes_needed <= b->cap_bytes) return REG_OK;

	size_t new_cap = b->cap_bytes;
	while (new_cap < bytes_needed) { new_cap = (new_cap > SIZE_MAX / 2) ? b->max_bytes : new_cap * 2; }
	if (new_cap > b->max_bytes) { new_cap = b->max_bytes; }

	uint8_t *new_data = realloc(b->data, new_cap);
	if (!new_data) { return REG_ERR_NOMEM; }

	memset(new_data + b->cap_bytes, 0, new_cap - b->cap_bytes);

	b->data = new_data;
	b->cap_bytes = new_cap;
	return REG_OK;
}

reg_status_t dyn_buf_write(struct dyn_buf *b, size_t byte_offset, const void *src, size_t nbytes) {
	if (byte_offset + nbytes > b->max_bytes) { return REG_BUF_ERR_OUT_OF_RANGE; }

	size_t end_offset = byte_offset + nbytes;
	if (end_offset > b->cap_bytes) { REG_TRY(dyn_buf_expand(b, end_offset)); }
	memcpy(b->data + byte_offset, src, nbytes);

	return REG_OK;
}

reg_status_t dyn_buf_read(struct dyn_buf *b, size_t byte_offset, void *dest, size_t nbytes) {
	memcpy(dest, b->data + byte_offset, nbytes);
	return REG_OK;
}

reg_status_t dyn_buf_set_at(struct dyn_buf *b, size_t index, const void *elem, size_t elem_size) {
	return dyn_buf_write(b, index * elem_size, elem, elem_size);
}

reg_status_t dyn_buf_get_at(struct dyn_buf *b, size_t index, void *out_elem, size_t elem_size) {
	if (index >= b->max_bytes / elem_size) { return REG_BUF_ERR_OUT_OF_RANGE; }
	if (index >= b->cap_bytes / elem_size) { return REG_NOT_FOUND; }
	return dyn_buf_read(b, index * elem_size, out_elem, elem_size);
}

reg_status_t reg_intern(struct entity_registry *reg, const char *str, reg_offset_t *out_offset) {
	if (!reg || !reg->str_pool.data || !str || !out_offset) { return REG_ERR_NULL_PTR; }

	size_t len = strnlen(str, REG_STR_MAX_LEN + 1);
	if (!len || len > REG_STR_MAX_LEN) { return REG_ERR_INVALID_STR; }

	struct dyn_buf *str_pool = &reg->str_pool;
	reg_offset_t *pool_used = &reg->pool_used;

	size_t currsor = 1;
	while (currsor < *pool_used) {
		const char *existing = (const char *)(str_pool->data + currsor);
		size_t existing_len = strlen(existing);

		if (len == existing_len && memcmp(existing, str, len) == 0) {
			*out_offset = (reg_offset_t) currsor;
			return REG_OK;
		}

		currsor += existing_len + 1;
	}

	size_t write_len = len + 1;
	if ((reg_offset_t)write_len > str_pool->max_bytes - reg->pool_used) { return REG_BUF_ERR_POOL_FULL; }

	reg_offset_t new_offset = reg->pool_used;
	REG_TRY(dyn_buf_write(str_pool, new_offset, str, write_len));

	*pool_used += (reg_offset_t)write_len;
	*out_offset = new_offset;

	return REG_OK;
}

