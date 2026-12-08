#ifndef DB_INTERNAL_H_INCLUDED
#define DB_INTERNAL_H_INCLUDED

#include <stdbool.h>
#include <sqlite3.h>
#include "config.h"
#include "db.h"
#include "registry.h"
#include "console_log.h"

#define _TRY_IMPL(expr, detail_fmt, ...) do { \
	cl_status_t _s = (expr); \
	if (_s != CL_OK) { \
		LOG_DEBUG("  -> at %s:%d (%s)" detail_fmt, __FILE__, __LINE__, __func__, ##__VA_ARGS__); \
		return _s; \
	} \
} while (0)

#define SQL_TRY(db, expr) _TRY_IMPL(db_check_sqlite_rc((db), (expr)), "")
#define REG_TRY(expr)     _TRY_IMPL(db_check_reg_rc((expr)), "")
#define DB_TRY(expr)      _TRY_IMPL((expr), " [%s]", cl_strstt(_s))

struct db_context {
	struct sqlite3 *handle;
	struct sqlite3_stmt *insert_log_stmt;
	struct sqlite3_stmt *insert_device_stmt;
	struct sqlite3_stmt *insert_location_stmt;
	struct sqlite3_stmt *rollup_hourly_stmt;
	struct sqlite3_stmt *purge_device_stmt;

	bool in_transaction;
	int batch_count;
	time_t last_purge_time;

	struct entity_registry *reg;
};

cl_status_t db_check_sqlite_rc(struct sqlite3 *ctx, int rc);
cl_status_t db_check_reg_rc(cl_status_t status);

cl_status_t db_exec_sql(struct sqlite3 *db, const char *sql);
cl_status_t db_prepare_stmt(struct sqlite3 *db, struct sqlite3_stmt **stmt, const char *sql);

cl_status_t db_ensure_schema(struct sqlite3 *db);

#endif /* DB_INTERNAL_H_INCLUDED */

