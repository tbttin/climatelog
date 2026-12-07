#ifndef REGISTRY_H_INCLUDED
#define REGISTRY_H_INCLUDED

#include <string.h>
#include <stdint.h>
#include "status.h"

enum {
	REG_STR_LOC_MAX_LEN = 64,
};

typedef uint16_t reg_id_t;
#define REG_ID_MAX UINT16_MAX

struct entity_registry;

cl_status_t reg_create(struct entity_registry **out_reg, reg_id_t max_devices, reg_id_t max_locs);
void reg_clear(struct entity_registry *reg);
void reg_destroy(struct entity_registry *reg);

cl_status_t reg_has_loc(struct entity_registry *reg, reg_id_t loc_id);
cl_status_t reg_set_loc_name(struct entity_registry *reg, reg_id_t id, const char *name);
cl_status_t reg_get_loc_name(struct entity_registry *reg, reg_id_t loc_id, const char **out_name);

cl_status_t reg_set_dev_loc(struct entity_registry *reg, reg_id_t device_id, reg_id_t loc_id);
cl_status_t reg_get_dev_loc(struct entity_registry *reg, reg_id_t device_id, reg_id_t *out_loc_id);
cl_status_t reg_get_dev_loc_name(struct entity_registry *reg, reg_id_t device_id, const char **out_name);

#endif /* REGISTRY_H_INCLUDED */

