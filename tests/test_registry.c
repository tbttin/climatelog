#include <stdio.h>
#include <string.h>
#include <assert.h>
#include "registry.h"

bool verbose = false;

static void test_create_and_destroy(void) {
	struct entity_registry *reg = NULL;

	assert(reg_create(NULL, 10, 10) == REG_ERR_NULL_PTR);
	assert(reg_create(&reg, 0, 10) == REG_ERR_INVALID_ARG);
	assert(reg_create(&reg, 10, 0) == REG_ERR_INVALID_ARG);

	assert(reg_create(&reg, 1000, 1000) == REG_OK);
	assert(reg != NULL);

	reg_destroy(reg);
	reg_destroy(NULL);
}

static void test_locations_set_get_and_overwrite(void) {
	struct entity_registry *reg = NULL;
	assert(reg_create(&reg, 100, 1000) == REG_OK);

	const char *out = NULL;

	/* Null and ID 0 checks */
	assert(reg_has_loc(NULL, 1) == REG_ERR_NULL_PTR);
	assert(reg_has_loc(reg, 0) == REG_ERR_INVALID_ID);
	assert(reg_set_loc_name(NULL, 1, "ROOM_A") == REG_ERR_NULL_PTR);
	assert(reg_set_loc_name(reg, 0, "ROOM_A") == REG_ERR_INVALID_ID);
	assert(reg_get_loc_name(NULL, 1, &out) == REG_ERR_NULL_PTR);
	assert(reg_get_loc_name(reg, 1, NULL) == REG_ERR_NULL_PTR);
	assert(reg_get_loc_name(reg, 0, &out) == REG_ERR_INVALID_ID);

	/* Empty slot in initial buffer vs sparse unallocated slot */
	assert(reg_has_loc(reg, 1) == REG_NOT_FOUND);
	assert(reg_has_loc(reg, 600) == REG_NOT_FOUND);
	assert(reg_get_loc_name(reg, 1, &out) == REG_NOT_FOUND);
	assert(out == NULL);
	assert(reg_get_loc_name(reg, 600, &out) == REG_NOT_FOUND);

	/* Set and get within initial buffer (ID 1) */
	assert(reg_set_loc_name(reg, 1, "ROOM_A") == REG_OK);
	assert(reg_has_loc(reg, 1) == REG_ITEM_EXISTED);
	assert(reg_get_loc_name(reg, 1, &out) == REG_OK);
	assert(out != NULL && strcmp(out, "ROOM_A") == 0);

	/* Overwriting existing ID 1 updates it to "LOBBY" */
	assert(reg_set_loc_name(reg, 1, "LOBBY") == REG_OK);
	assert(reg_get_loc_name(reg, 1, &out) == REG_OK);
	assert(strcmp(out, "LOBBY") == 0);

	/* Set and get beyond initial capacity triggers expansion (ID 600) */
	assert(reg_set_loc_name(reg, 600, "SERVER_ROOM") == REG_OK);
	assert(reg_get_loc_name(reg, 600, &out) == REG_OK);
	assert(strcmp(out, "SERVER_ROOM") == 0);

	/* Unassigned slot inside expanded range returns REG_NOT_FOUND */
	assert(reg_get_loc_name(reg, 550, &out) == REG_NOT_FOUND);

	/* Out-of-range ID (exceeds max_locs = 1000) */
	assert(reg_has_loc(reg, 1001) == REG_ERR_OUT_OF_RANGE);
	assert(reg_set_loc_name(reg, 1001, "OVERFLOW") == REG_ERR_OUT_OF_RANGE);
	assert(reg_get_loc_name(reg, 1001, &out) == REG_ERR_OUT_OF_RANGE);

	reg_destroy(reg);
}

static void test_string_validation_and_interning(void) {
	struct entity_registry *reg = NULL;
	assert(reg_create(&reg, 100, 1000) == REG_OK);

	const char *out1 = NULL;
	const char *out2 = NULL;

	/* 1. NULL and empty string validation */
	assert(reg_set_loc_name(reg, 1, NULL) == REG_ERR_NULL_PTR);
	assert(reg_set_loc_name(reg, 1, "") == REG_ERR_INVALID_STR);

	/* 2. Boundary string lengths: 64 chars succeeds, 65 chars fails */
	char exact_max[REG_STR_LOC_MAX_LEN + 1];
	memset(exact_max, 'A', REG_STR_LOC_MAX_LEN);
	exact_max[REG_STR_LOC_MAX_LEN] = '\0';
	assert(reg_set_loc_name(reg, 1, exact_max) == REG_OK);
	assert(reg_get_loc_name(reg, 1, &out1) == REG_OK);
	assert(strcmp(out1, exact_max) == 0);

	char too_long[REG_STR_LOC_MAX_LEN + 2];
	memset(too_long, 'B', REG_STR_LOC_MAX_LEN + 1);
	too_long[REG_STR_LOC_MAX_LEN + 1] = '\0';
	assert(reg_set_loc_name(reg, 2, too_long) == REG_ERR_INVALID_STR);

	/* 3. Pool expansion boundary: fill past initial 256-byte str_pool capacity */
	char unique_buf[64];
	for (reg_id_t id = 2; id != 21; id++) {
		snprintf(unique_buf, sizeof(unique_buf), "UNIQUE_LOCATION_ENTRY_%03u", id);
		assert(reg_set_loc_name(reg, id, unique_buf) == REG_OK);
	}
	assert(reg_get_loc_name(reg, 20, &out1) == REG_OK);
	assert(strcmp(out1, "UNIQUE_LOCATION_ENTRY_020") == 0);

	/* 4. String deduplication: distinct IDs with identical string share same pointer */
	char s1[] = "SHARED_CLEANROOM_ZONE";
	char s2[] = "SHARED_CLEANROOM_ZONE";
	assert(reg_set_loc_name(reg, 21, s1) == REG_OK);
	assert(reg_set_loc_name(reg, 22, s2) == REG_OK);
	assert(reg_get_loc_name(reg, 21, &out1) == REG_OK);
	assert(reg_get_loc_name(reg, 22, &out2) == REG_OK);
	assert(out1 == out2);
	assert(strcmp(out2, "SHARED_CLEANROOM_ZONE") == 0);

	/* 5. Substring / prefix non-collision */
	assert(reg_set_loc_name(reg, 23, "SHARED_CLEANROOM") == REG_OK);
	assert(reg_set_loc_name(reg, 24, "SHARED_CLEANROOM_ZONE_EXT") == REG_OK);

	assert(reg_get_loc_name(reg, 23, &out1) == REG_OK);
	assert(strcmp(out1, "SHARED_CLEANROOM") == 0);
	assert(reg_get_loc_name(reg, 24, &out2) == REG_OK);
	assert(strcmp(out2, "SHARED_CLEANROOM_ZONE_EXT") == 0);
	assert(out1 != out2);

	reg_destroy(reg);
}

static void test_devices_and_joined_lookup(void) {
	struct entity_registry *reg = NULL;
	assert(reg_create(&reg, 700, 100) == REG_OK);

	reg_id_t loc_id = 999;
	const char *loc_name = NULL;

	/* Null & invalid ID checks */
	assert(reg_set_dev_loc(NULL, 1, 1) == REG_ERR_NULL_PTR);
	assert(reg_set_dev_loc(reg, 0, 1) == REG_ERR_INVALID_ID);
	assert(reg_set_dev_loc(reg, 1, 0) == REG_ERR_INVALID_ID);

	assert(reg_get_dev_loc(NULL, 1, &loc_id) == REG_ERR_NULL_PTR);
	assert(reg_get_dev_loc(reg, 1, NULL) == REG_ERR_NULL_PTR);
	assert(reg_get_dev_loc(reg, 0, &loc_id) == REG_ERR_INVALID_ID);

	assert(reg_get_dev_loc_name(NULL, 1, &loc_name) == REG_ERR_NULL_PTR);
	assert(reg_get_dev_loc_name(reg, 0, &loc_name) == REG_ERR_INVALID_ID);

	/* Unset within initial capacity (returns REG_OK with loc_id == 0) vs beyond initial capacity */
	assert(reg_get_dev_loc(reg, 1, &loc_id) == REG_OK);
	assert(loc_id == 0);
	assert(reg_get_dev_loc(reg, 600, &loc_id) == REG_NOT_FOUND);
	assert(reg_get_dev_loc_name(reg, 1, &loc_name) == REG_NOT_FOUND);

	/* Set device location before location name exists */
	assert(reg_set_dev_loc(reg, 1, 42) == REG_OK);
	assert(reg_get_dev_loc(reg, 1, &loc_id) == REG_OK);
	assert(loc_id == 42);
	assert(reg_get_dev_loc_name(reg, 1, &loc_name) == REG_NOT_FOUND);

	/* Register location 42 and verify joined device-to-location lookup */
	assert(reg_set_loc_name(reg, 42, "COLD_STORAGE_B") == REG_OK);
	assert(reg_get_dev_loc_name(reg, 1, NULL) == REG_ERR_NULL_PTR);
	assert(reg_get_dev_loc_name(reg, 1, &loc_name) == REG_OK);
	assert(strcmp(loc_name, "COLD_STORAGE_B") == 0);

	/* Update device location and expand past initial buffer capacity */
	assert(reg_set_loc_name(reg, 77, "SERVER_ROOM_A") == REG_OK);
	assert(reg_set_dev_loc(reg, 600, 77) == REG_OK);
	assert(reg_get_dev_loc_name(reg, 600, &loc_name) == REG_OK);
	assert(strcmp(loc_name, "SERVER_ROOM_A") == 0);

	/* Out of range (id exceeds max_devices of 700) */
	assert(reg_set_dev_loc(reg, 701, 1) == REG_ERR_OUT_OF_RANGE);
	assert(reg_get_dev_loc(reg, 701, &loc_id) == REG_ERR_OUT_OF_RANGE);
	assert(reg_get_dev_loc_name(reg, 701, &loc_name) == REG_ERR_OUT_OF_RANGE);

	reg_destroy(reg);
}

static void test_clear_and_reuse(void) {
	struct entity_registry *reg = NULL;
	assert(reg_create(&reg, 700, 700) == REG_OK);

	assert(reg_set_loc_name(reg, 1, "LAB_1") == REG_OK);
	assert(reg_set_loc_name(reg, 600, "LAB_600") == REG_OK);
	assert(reg_set_dev_loc(reg, 10, 600) == REG_OK);

	reg_clear(reg);

	const char *out = NULL;
	reg_id_t loc_id = 999;
	assert(reg_get_loc_name(reg, 1, &out) == REG_NOT_FOUND);
	assert(reg_get_loc_name(reg, 600, &out) == REG_NOT_FOUND);
	assert(reg_get_dev_loc(reg, 10, &loc_id) == REG_OK && loc_id == 0);

	assert(reg_set_loc_name(reg, 1, "NEW_LAB") == REG_OK);
	assert(reg_get_loc_name(reg, 1, &out) == REG_OK);
	assert(strcmp(out, "NEW_LAB") == 0);

	reg_destroy(reg);
}

static void test_pool_exhaustion(void) {
	struct entity_registry *reg = NULL;
	assert(reg_create(&reg, 100, 1000) == REG_OK);

	char unique_str[64];
	reg_id_t id = 1;
	reg_status_t status = REG_OK;

	while (id != 1001) {
		snprintf(unique_str, sizeof(unique_str), "UNIQUE_LOCATION_NAME_%u", id);
		status = reg_set_loc_name(reg, id, unique_str);
		if (status != REG_OK) { break; }
		id++;
	}

	assert(status == REG_ERR_FULL);
	assert(id != 1);

	reg_destroy(reg);
}

int main(void) {
	test_create_and_destroy();
	test_locations_set_get_and_overwrite();
	test_string_validation_and_interning();
	test_devices_and_joined_lookup();
	test_clear_and_reuse();
	test_pool_exhaustion();

	printf("All registry unit tests passed!\n");
	return 0;
}

