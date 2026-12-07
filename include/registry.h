#ifndef REGISTRY_H_INCLUDED
#define REGISTRY_H_INCLUDED

#include <string.h>
#include <stdint.h>

enum {
	REG_STR_LOC_MAX_LEN = 64,
};

typedef enum reg_status {
	REG_OK = 0,
	REG_NOT_FOUND,              /* Valid ID, but no entry has been set */
	REG_ITEM_EXISTED,

	REG_ERR,

	/* --- Caller Input / Invalid Argument Errors --- */
	REG_ERR_NULL_PTR,           /* NULL reg, name, or out_ptr passed */
	REG_ERR_INVALID_ID,         /* ID is 0 (1-based indexing required) */
	REG_ERR_INVALID_STR,        /* Empty string or exceeds REG_STR_MAX_LEN */
	REG_ERR_INVALID_ARG,        /* max_devices < 1, max_bytes < 1 */
	REG_ERR_BUF_TOO_SMALL,      /* Caller's out_name buffer is too small */

	/* --- Resource & Capacity Errors --- */
	REG_ERR_NOMEM,              /* calloc / realloc returned NULL */
	REG_ERR_INTERNAL,           /* Unexpected internal invariant failure */

	/* === Private states === */
	REG_ERR_OUT_OF_RANGE,   /* ID exceeds max_devices or max_locs */
	REG_ERR_FULL,      /* str_pool reached REG_POOL_MAX_BYTES or REG_OFFSET_MAX */
} reg_status_t;

typedef uint16_t reg_id_t;
#define REG_ID_MAX UINT16_MAX

struct entity_registry;

reg_status_t reg_create(struct entity_registry **out_reg, reg_id_t max_devices, reg_id_t max_locs);
void reg_clear(struct entity_registry *reg);
void reg_destroy(struct entity_registry *reg);

const char *reg_strstt(reg_status_t status);

reg_status_t reg_has_loc(struct entity_registry *reg, reg_id_t loc_id);
reg_status_t reg_set_loc_name(struct entity_registry *reg, reg_id_t id, const char *name);
reg_status_t reg_get_loc_name(struct entity_registry *reg, reg_id_t loc_id, const char **out_name);

reg_status_t reg_set_dev_loc(struct entity_registry *reg, reg_id_t device_id, reg_id_t loc_id);
reg_status_t reg_get_dev_loc(struct entity_registry *reg, reg_id_t device_id, reg_id_t *out_loc_id);
reg_status_t reg_get_dev_loc_name(struct entity_registry *reg, reg_id_t device_id, const char **out_name);

#endif /* REGISTRY_H_INCLUDED */

