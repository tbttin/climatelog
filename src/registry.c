#include <stdlib.h>
#include <string.h>
#include "registry.h"

#define REG_TRY(expr) do { \
	cl_status_t _s = (expr); \
	if (_s != CL_OK) return _s; \
} while (0)

#define BUF_TRY(expr) REG_TRY(buf_to_cl_status((expr)))

#define buf_set(b, id, val) (dyn_buf_set_at((b), (size_t)(id), &(val), sizeof((val))))
#define buf_get(b, id, out) (dyn_buf_get_at((b), (size_t)(id), (out), sizeof(*(out))))

static const unsigned int REG_DYN_BUF_INIT_BYTES = 256u;
static const unsigned int REG_POOL_MAX_BYTES = 4096u;

typedef uint16_t reg_offset_t;
#define REG_OFFSET_MAX UINT16_MAX

enum buf_rc {
	BUF_OK = 0,
	BUF_OOB,      /* Exceeds max_bytes */
	BUF_UNSET,    /* Beyond current cap_bytes (sparse read = 0) */
	BUF_NOMEM,
};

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

static cl_status_t dyn_buf_init(struct dyn_buf *b, size_t max_bytes);
static void dyn_buf_clear(struct dyn_buf *b);
static void dyn_buf_free(struct dyn_buf *b);
static enum buf_rc dyn_buf_expand(struct dyn_buf *b, size_t bytes_needed);
static enum buf_rc dyn_buf_write(struct dyn_buf *b, size_t byte_offset, const void *src, size_t nbytes);
static enum buf_rc dyn_buf_read(struct dyn_buf *b, size_t byte_offset, void *dest, size_t nbytes);

static enum buf_rc dyn_buf_set_at(struct dyn_buf *b, size_t index, const void *elem, size_t elem_size);
static enum buf_rc dyn_buf_get_at(struct dyn_buf *b, size_t index, void *out_elem, size_t elem_size);

static cl_status_t buf_to_cl_status(enum buf_rc rc);
static cl_status_t reg_intern(struct entity_registry *reg, const char *str, reg_offset_t *out_offset);

cl_status_t reg_create(struct entity_registry **out_reg, reg_id_t max_devices, reg_id_t max_locs) {
	if (!out_reg) { return CL_ERR_INVALID_ARG; }
	if (max_devices < 1 || max_locs < 1) { return CL_ERR_INVALID_ARG; }

	struct entity_registry *reg = calloc(1, sizeof(*reg));
	if (!reg) { return CL_ERR_NOMEM; }

	cl_status_t status;
	if ((status = dyn_buf_init(&reg->devices, ((size_t)max_devices + 1) * sizeof(max_devices))) != CL_OK) {
		reg_destroy(reg);
		return status;
	}

	if ((status = dyn_buf_init(&reg->locs, ((size_t)max_locs + 1) * sizeof(max_locs))) != CL_OK) {
		reg_destroy(reg);
		return status;
	}

	if ((status = dyn_buf_init(&reg->str_pool, REG_POOL_MAX_BYTES)) != CL_OK) {
		reg_destroy(reg);
		return status;
	}
	reg->pool_used = 1;

	*out_reg = reg;
	return CL_OK;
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

cl_status_t reg_has_loc(struct entity_registry *reg, reg_id_t loc_id) {
	if (!reg) { return CL_ERR_INVALID_ARG; }
	if (!loc_id) { return CL_ERR_INVALID_ARG; }

	reg_offset_t offset = 0;
	enum buf_rc rc = buf_get(&reg->locs, loc_id, &offset);
	if (rc != BUF_OK && rc != BUF_UNSET) { return buf_to_cl_status(rc); }

	return (rc == BUF_OK && offset) ? CL_EXISTS : CL_NOT_FOUND;
}

cl_status_t reg_set_loc_name(struct entity_registry *reg, reg_id_t id, const char *name) {
	if (!reg || !name) { return CL_ERR_INVALID_ARG; }
	if (!id) { return CL_ERR_INVALID_ARG; }

	reg_offset_t new_offset = 0;
	REG_TRY(reg_intern(reg, name, &new_offset));
	BUF_TRY(buf_set(&reg->locs, id, new_offset));

	return CL_OK;
}

cl_status_t reg_get_loc_name(struct entity_registry *reg, reg_id_t id, const char **out_name) {
	if (!reg || !out_name) { return CL_ERR_INVALID_ARG; }
	if (!id) { return CL_ERR_INVALID_ARG; }

	*out_name = NULL;
	reg_offset_t offset = 0;
	BUF_TRY(buf_get(&reg->locs, id, &offset));
	if (!offset) { return CL_NOT_FOUND; }

	*out_name = (const char *)(reg->str_pool.data + offset);
	return CL_OK;
}

cl_status_t reg_set_dev_loc(struct entity_registry *reg, reg_id_t device_id, reg_id_t loc_id) {
	if (!reg) { return CL_ERR_INVALID_ARG; }
	if (!device_id || !loc_id) { return CL_ERR_INVALID_ARG; }
	BUF_TRY(buf_set(&reg->devices, device_id, loc_id));
	return CL_OK;
}

cl_status_t reg_get_dev_loc(struct entity_registry *reg, reg_id_t device_id, reg_id_t *out_loc_id) {
	if (!reg || !out_loc_id) { return CL_ERR_INVALID_ARG; }
	if (!device_id) { return CL_ERR_INVALID_ARG; }

	reg_id_t loc_id = 0;
	BUF_TRY(buf_get(&reg->devices, device_id, &loc_id));

	*out_loc_id = loc_id;
	return CL_OK;
}

cl_status_t reg_get_dev_loc_name(struct entity_registry *reg, reg_id_t device_id, const char **out_name) {
	reg_id_t loc_id = 0;
	REG_TRY(reg_get_dev_loc(reg, device_id, &loc_id));
	if (!loc_id) { return CL_NOT_FOUND; }

	return reg_get_loc_name(reg, loc_id, out_name);
}

cl_status_t dyn_buf_init(struct dyn_buf *b, size_t max_bytes) {
	size_t init_cap = (max_bytes < REG_DYN_BUF_INIT_BYTES) ? max_bytes : REG_DYN_BUF_INIT_BYTES;
	void *data = calloc(1, init_cap);
	if (!data) { return CL_ERR_NOMEM; }

	*b = (struct dyn_buf){
		.data = data,
		.cap_bytes = init_cap,
	  	.max_bytes = max_bytes
	};

	return CL_OK;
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

enum buf_rc dyn_buf_expand(struct dyn_buf *b, size_t bytes_needed) {
	if (bytes_needed > b->max_bytes) { return BUF_OOB; }
	if (bytes_needed <= b->cap_bytes) { return BUF_OK; }

	size_t new_cap = b->cap_bytes;
	while (new_cap < bytes_needed) { new_cap = (new_cap > SIZE_MAX / 2) ? b->max_bytes : new_cap * 2; }
	if (new_cap > b->max_bytes) { new_cap = b->max_bytes; }

	uint8_t *new_data = realloc(b->data, new_cap);
	if (!new_data) { return BUF_NOMEM; }
	memset(new_data + b->cap_bytes, 0, new_cap - b->cap_bytes);

	b->data = new_data;
	b->cap_bytes = new_cap;
	return BUF_OK;
}

enum buf_rc dyn_buf_write(struct dyn_buf *b, size_t byte_offset, const void *src, size_t nbytes) {
	if (byte_offset + nbytes > b->max_bytes) { return BUF_OOB; }

	size_t end_offset = byte_offset + nbytes;
	if (end_offset > b->cap_bytes) {
		enum buf_rc rc = dyn_buf_expand(b, end_offset);
		if (rc != BUF_OK) { return rc; }
	}
	memcpy(b->data + byte_offset, src, nbytes);

	return BUF_OK;
}

enum buf_rc dyn_buf_read(struct dyn_buf *b, size_t byte_offset, void *dest, size_t nbytes) {
	memcpy(dest, b->data + byte_offset, nbytes);
	return BUF_OK;
}

enum buf_rc dyn_buf_set_at(struct dyn_buf *b, size_t index, const void *elem, size_t elem_size) {
	return dyn_buf_write(b, index * elem_size, elem, elem_size);
}

enum buf_rc dyn_buf_get_at(struct dyn_buf *b, size_t index, void *out_elem, size_t elem_size) {
	size_t end = (index + 1) * elem_size;
	if (end > b->max_bytes) { return BUF_OOB; }
	if (end > b->cap_bytes) { return BUF_UNSET; }
	return dyn_buf_read(b, index * elem_size, out_elem, elem_size);
}

static cl_status_t buf_to_cl_status(enum buf_rc rc) {
	switch (rc) {
		case BUF_OK:    return CL_OK;
		case BUF_UNSET: return CL_NOT_FOUND;
		case BUF_OOB:   return CL_ERR_OUT_OF_RANGE;
		case BUF_NOMEM: return CL_ERR_NOMEM;
	}
	return CL_ERR;
}

cl_status_t reg_intern(struct entity_registry *reg, const char *str, reg_offset_t *out_offset) {
	if (!reg || !reg->str_pool.data || !str || !out_offset) { return CL_ERR_INVALID_ARG; }

	size_t len = strnlen(str, REG_STR_LOC_MAX_LEN + 1);
	if (!len || len > REG_STR_LOC_MAX_LEN || len > REG_OFFSET_MAX) { return CL_ERR_INVALID_ARG; }

	struct dyn_buf *str_pool = &reg->str_pool;
	reg_offset_t *pool_used = &reg->pool_used;

	size_t currsor = 1;
	while (currsor < *pool_used) {
		const char *existing = (const char *)(str_pool->data + currsor);
		size_t existing_len = strlen(existing);

		if (len == existing_len && memcmp(existing, str, len) == 0) {
			*out_offset = (reg_offset_t) currsor;
			return CL_OK;
		}
		currsor += existing_len + 1;
	}

	size_t write_len = len + 1;
	if (write_len > str_pool->max_bytes - reg->pool_used) { return CL_ERR_FULL; }

	reg_offset_t new_offset = reg->pool_used;
	BUF_TRY(dyn_buf_write(str_pool, new_offset, str, write_len));

	*pool_used += (reg_offset_t)write_len;
	*out_offset = new_offset;
	return CL_OK;
}

