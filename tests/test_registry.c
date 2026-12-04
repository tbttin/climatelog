#include <stdio.h>
#include <string.h>
#include <assert.h>
#include "registry.h"

enum {
	OUT_BUF_LEN = 128,
	TINY_BUF_LEN = 4,
};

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

static void test_locations_set_get_and_ignore_duplicate(void) {
	struct entity_registry *reg = NULL;
	assert(reg_create(&reg, 100, 1000) == REG_OK);

	char out[OUT_BUF_LEN] = { 0 };

	/* Null and ID 0 checks */
	assert(reg_set_loc_name(NULL, 1, "ROOM_A") == REG_ERR_NULL_PTR);
	assert(reg_set_loc_name(reg, 0, "ROOM_A") == REG_ERR_INVALID_ID);

	assert(reg_get_loc_name(NULL, 1, out, sizeof(out)) == REG_ERR_NULL_PTR);
	assert(reg_get_loc_name(reg, 1, NULL, sizeof(out)) == REG_ERR_NULL_PTR);
	assert(reg_get_loc_name(reg, 0, out, sizeof(out)) == REG_ERR_INVALID_ID);

	/* Empty slot in initial allocation vs unallocated slot beyond 1024 bytes */
	assert(reg_get_loc_name(reg, 1, out, sizeof(out)) == REG_NOT_FOUND);
	assert(reg_get_loc_name(reg, 600, out, sizeof(out)) == REG_NOT_FOUND);

	/* Set and get within initial 1024-byte buffer (ID 1) */
	assert(reg_set_loc_name(reg, 1, "ROOM_A") == REG_OK);
	assert(reg_get_loc_name(reg, 1, out, sizeof(out)) == REG_OK);
	assert(strcmp(out, "ROOM_A") == 0);

	/* Setting existing ID 1 is ignored (keeps "ROOM_A") */
	assert(reg_set_loc_name(reg, 1, "LOBBY") == REG_OK);
	assert(reg_get_loc_name(reg, 1, out, sizeof(out)) == REG_OK);
	assert(strcmp(out, "ROOM_A") == 0);

	/* Set and get beyond initial 1024-byte buffer triggers expansion (ID 600) */
	assert(reg_set_loc_name(reg, 600, "SERVER_ROOM") == REG_OK);
	assert(reg_get_loc_name(reg, 600, out, sizeof(out)) == REG_OK);
	assert(strcmp(out, "SERVER_ROOM") == 0);

	/* Unassigned slot inside expanded range returns REG_NOT_FOUND */
	assert(reg_get_loc_name(reg, 550, out, sizeof(out)) == REG_NOT_FOUND);

	/* Destination buffer too small */
	char tiny[TINY_BUF_LEN] = { 0 };
	assert(reg_get_loc_name(reg, 600, tiny, sizeof(tiny)) == REG_ERR_BUF_TOO_SMALL);

	/* Out-of-range ID (exceeds max_locs = 1000) */
	assert(reg_set_loc_name(reg, 1001, "OVERFLOW") == REG_BUF_ERR_OUT_OF_RANGE);
	assert(reg_get_loc_name(reg, 1001, out, sizeof(out)) == REG_BUF_ERR_OUT_OF_RANGE);

	reg_destroy(reg);
}

static void test_string_validation_and_deduplication(void) {
	struct entity_registry *reg = NULL;
	assert(reg_create(&reg, 100, 600) == REG_OK);

	/* Empty string and NULL name fail */
	assert(reg_set_loc_name(reg, 1, NULL) == REG_ERR_NULL_PTR);
	assert(reg_set_loc_name(reg, 1, "") == REG_ERR_INVALID_STR);

	/* 64-char string succeeds, 65-char string fails */
	char exact_max[REG_STR_LOC_MAX_LEN + 1];
	memset(exact_max, 'A', REG_STR_LOC_MAX_LEN);
	exact_max[REG_STR_LOC_MAX_LEN] = '\0';
	assert(reg_set_loc_name(reg, 1, exact_max) == REG_OK);

	char out[OUT_BUF_LEN] = { 0 };
	assert(reg_get_loc_name(reg, 1, out, sizeof(out)) == REG_OK);
	assert(strcmp(out, exact_max) == 0);

	char too_long[REG_STR_LOC_MAX_LEN + 2];
	memset(too_long, 'B', REG_STR_LOC_MAX_LEN + 1);
	too_long[REG_STR_LOC_MAX_LEN + 1] = '\0';
	assert(reg_set_loc_name(reg, 2, too_long) == REG_ERR_INVALID_STR);

	/* Deduplication across 450 location IDs (3..452) */
	char s1[] = "SHARED_ZONE";
	char s2[] = "SHARED_ZONE";
	for (reg_id_t id = 3; id != 453; id++) {
		assert(reg_set_loc_name(reg, id, (id % 2 == 0) ? s1 : s2) == REG_OK);
	}

	assert(reg_get_loc_name(reg, 3, out, sizeof(out)) == REG_OK);
	assert(strcmp(out, "SHARED_ZONE") == 0);
	assert(reg_get_loc_name(reg, 452, out, sizeof(out)) == REG_OK);
	assert(strcmp(out, "SHARED_ZONE") == 0);

	reg_destroy(reg);
}

static void test_devices(void) {
	struct entity_registry *reg = NULL;
	assert(reg_create(&reg, 700, 100) == REG_OK);

	reg_id_t loc_id = 0;

	/* Null & invalid ID checks */
	assert(reg_set_dev_loc(NULL, 1, 1) == REG_ERR_NULL_PTR);
	assert(reg_set_dev_loc(reg, 0, 1) == REG_ERR_INVALID_ID);
	assert(reg_set_dev_loc(reg, 1, 0) == REG_ERR_INVALID_ID);

	assert(reg_get_dev_loc(NULL, 1, &loc_id) == REG_ERR_NULL_PTR);
	assert(reg_get_dev_loc(reg, 1, NULL) == REG_ERR_NULL_PTR);
	assert(reg_get_dev_loc(reg, 0, &loc_id) == REG_ERR_INVALID_ID);

	/* Unset within initial capacity vs unallocated beyond initial capacity */
	assert(reg_get_dev_loc(reg, 1, &loc_id) == REG_NOT_FOUND);
	assert(reg_get_dev_loc(reg, 600, &loc_id) == REG_NOT_FOUND);

	/* Set, get, and update within initial capacity */
	assert(reg_set_dev_loc(reg, 1, 42) == REG_OK);
	assert(reg_get_dev_loc(reg, 1, &loc_id) == REG_OK);
	assert(loc_id == 42);

	assert(reg_set_dev_loc(reg, 1, 99) == REG_OK);
	assert(reg_get_dev_loc(reg, 1, &loc_id) == REG_OK);
	assert(loc_id == 99);

	/* Set beyond initial 1024-byte capacity triggers expansion */
	assert(reg_set_dev_loc(reg, 600, 77) == REG_OK);
	assert(reg_get_dev_loc(reg, 600, &loc_id) == REG_OK);
	assert(loc_id == 77);

	/* Out of range (id > max_devices = 700) */
	assert(reg_set_dev_loc(reg, 701, 1) == REG_BUF_ERR_OUT_OF_RANGE);
	assert(reg_get_dev_loc(reg, 701, &loc_id) == REG_BUF_ERR_OUT_OF_RANGE);

	reg_destroy(reg);
}

static void test_clear_and_reuse(void) {
	struct entity_registry *reg = NULL;
	assert(reg_create(&reg, 700, 700) == REG_OK);

	assert(reg_set_loc_name(reg, 1, "LAB_1") == REG_OK);
	assert(reg_set_loc_name(reg, 600, "LAB_600") == REG_OK);
	assert(reg_set_dev_loc(reg, 10, 600) == REG_OK);

	reg_clear(reg);

	char out[OUT_BUF_LEN] = { 0 };
	reg_id_t loc_id = 0;
	assert(reg_get_loc_name(reg, 1, out, sizeof(out)) == REG_NOT_FOUND);
	assert(reg_get_loc_name(reg, 600, out, sizeof(out)) == REG_NOT_FOUND);
	assert(reg_get_dev_loc(reg, 10, &loc_id) == REG_NOT_FOUND);

	/* Verify registry works cleanly after clearing */
	assert(reg_set_loc_name(reg, 1, "NEW_LAB") == REG_OK);
	assert(reg_get_loc_name(reg, 1, out, sizeof(out)) == REG_OK);
	assert(strcmp(out, "NEW_LAB") == 0);

	reg_destroy(reg);
}

static void test_pool_exhaustion(void) {
	struct entity_registry *reg = NULL;
	assert(reg_create(&reg, 100, 1000) == REG_OK);

	char unique_str[OUT_BUF_LEN];
	reg_id_t id = 1;
	reg_status_t status = REG_OK;

	while (id != 1001) {
		snprintf(unique_str, sizeof(unique_str), "UNIQUE_LOCATION_NAME_%u", id);
		status = reg_set_loc_name(reg, id, unique_str);
		if (status != REG_OK) {
			break;
		}
		id++;
	}

	assert(status == REG_BUF_ERR_POOL_FULL);
	assert(id != 1);

	reg_destroy(reg);
}

int main(void) {
	test_create_and_destroy();
	test_locations_set_get_and_ignore_duplicate();
	test_string_validation_and_deduplication();
	test_devices();
	test_clear_and_reuse();
	test_pool_exhaustion();

	printf("All registry unit tests passed!\n");
	return 0;
}

