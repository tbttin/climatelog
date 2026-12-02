#ifndef DB_INTERNAL_H_INCLUDED
#define DB_INTERNAL_H_INCLUDED

#include <stdbool.h>
#include <sqlite3.h>
#include "config.h"
#include "db.h"
#include "registry.h"

#define SQL_TRY(expr) do { \
	db_status_t _s = db_check_sqlite_rc((expr), ctx->handle); \
	if (_s != DB_OK) return _s; \
} while (0)

#define DB_TRY(expr) do { \
	db_status_t _s = (expr); \
	if (_s != DB_OK) return _s; \
} while (0)

#define REG_TRY(expr) do { \
	db_status_t _s = db_check_reg_rc((expr)); \
	if (_s != DB_OK) return _s; \
} while (0)

struct db_context {
	struct sqlite3 *handle;
	struct sqlite3_stmt *insert_log_stmt;
	struct sqlite3_stmt *insert_device_stmt;
	struct sqlite3_stmt *insert_location_stmt;
	struct sqlite3_stmt *purge_device_stmt;

	bool in_transaction;
	int batch_count;

	struct entity_registry *reg;
};

db_status_t db_check_sqlite_rc(int rc, struct sqlite3 *ctx);
db_status_t db_get_dev_loc_name(struct db_context *ctx, reg_id_t id, char *out_name, int len);
db_status_t db_check_reg_rc(reg_status_t status);
db_status_t db_map_reg_rc(reg_status_t rc);

#endif /* DB_INTERNAL_H_INCLUDED */

