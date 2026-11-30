#ifndef REGISTRY_H_INCLUDED
#define REGISTRY_H_INCLUDED

#include <string.h>
#include <stdint.h>
#include "db.h"

typedef enum reg_status {
    REG_OK = 0,

    /* --- Caller Input / Invalid Argument Errors --- */
    REG_ERR_NULL_PTR,           /* NULL reg, name, or out_ptr passed */
    REG_ERR_INVALID_ID,         /* ID is 0 (1-based indexing required) */
    REG_ERR_INVALID_STR,        /* Empty string or exceeds REG_STR_MAX_LEN */
    REG_ERR_INVALID_ARG,        /* max_devices < 1, max_bytes < 1 */
    REG_ERR_BUF_TOO_SMALL,      /* Caller's out_name buffer is too small */

    /* --- Domain & Lookup Errors --- */
    REG_ERR_NOT_FOUND,          /* Valid ID, but no entry has been set */

    /* --- Resource & Capacity Errors --- */
    REG_ERR_NOMEM,              /* calloc / realloc returned NULL */
    REG_ERR_INTERNAL,           /* Unexpected internal invariant failure */

    REG_STATUS_PUBLIC_MAX,

    /* === Private states === */
    REG_BUF_ERR_OUT_OF_RANGE,   /* ID exceeds max_devices or max_locs */
    REG_BUF_ERR_UNALLOCATED,    /* Valid ID, buffer not expanded yet */
    REG_BUF_ERR_EMPTY_SLOT,     /* Buffer expanded, slot value is 0 */
    REG_BUF_ERR_BUF_FULL,
    REG_BUF_ERR_POOL_FULL,          /* str_pool reached REG_POOL_MAX_BYTES or REG_OFFSET_MAX */

} reg_status_t;

typedef uint16_t reg_id_t;
#define REG_ID_MAX UINT16_MAX
typedef uint16_t reg_offset_t;
#define REG_OFFSET_MAX UINT16_MAX

struct entity_registry;

reg_status_t reg_create(struct entity_registry **out_reg, reg_id_t max_devices, reg_id_t max_locs);
void reg_clear(struct entity_registry *reg);
void reg_destroy(struct entity_registry *reg);

reg_status_t reg_set_loc(struct entity_registry *reg, reg_id_t id, const char *name);
reg_status_t reg_get_loc(struct entity_registry *reg, reg_id_t loc_id, char *out_name, size_t len);

reg_status_t reg_set_device(struct entity_registry *reg, reg_id_t device_id, reg_id_t loc_id);
reg_status_t reg_get_device(struct entity_registry *reg, reg_id_t device_id, reg_id_t *out_loc);

#endif /* REGISTRY_H_INCLUDED */

