#include "db_internal.h"
#include "console_log.h"

db_status_t db_check_sqlite_rc(struct sqlite3 *ctx, int rc) {
	if (rc == SQLITE_OK || rc == SQLITE_DONE || rc == SQLITE_ROW) { return DB_OK; }

	int ext_rc = ctx ? sqlite3_extended_errcode(ctx) : rc;
	const char *err_mssg = ctx ? sqlite3_errmsg(ctx) : sqlite3_errstr(rc);
	LOG_ERR("SQLite error (rc = %d, ext = %d): %s", rc, ext_rc, err_mssg);

	switch (rc) {
		case SQLITE_BUSY:
		case SQLITE_LOCKED:
			return DB_ERR_BUSY;
		case SQLITE_CANTOPEN:
			return DB_ERR_FILE_NOT_FOUND;
		case SQLITE_PERM:
		case SQLITE_READONLY:
			return DB_ERR_PERM;
		default:
			return DB_ERR;
	}
}

db_status_t db_map_reg_rc(reg_status_t rc) {
	switch (rc) {
		case REG_OK: return DB_OK;
		case REG_NOT_FOUND: return DB_ID_NOT_FOUND;
		case REG_ITEM_EXISTED: return DB_ITEM_EXISTED;
		case REG_ERR: return DB_ERR;
		case REG_ERR_INVALID_ID: return DB_ERR_INVALID_ID;
		case REG_ERR_NOMEM: return DB_ERR_NOMEM;
		case REG_ERR_NULL_PTR: return DB_ERR_NULL_PTR;
		case REG_ERR_INVALID_STR: return DB_ERR_INVALID_STR;
		case REG_ERR_INVALID_ARG: return DB_ERR_INVALID_ARGS;
		case REG_ERR_BUF_TOO_SMALL: return DB_ERR_BUF_TOO_SMALL;
		case REG_ERR_INTERNAL: return DB_ERR;
		case REG_ERR_OUT_OF_RANGE: return DB_ERR_OUT_OF_RANGE;
		case REG_ERR_FULL: return DB_ERR_FULL;
	}
	return DB_ERR;
}

db_status_t db_check_reg_rc(reg_status_t rc) {
	if (rc == REG_OK) { return DB_OK; }
	LOG_ERR("Registry error (rc = %d): %s", rc, reg_strstt(rc));
	return db_map_reg_rc(rc);
}

db_status_t db_prepare_stmt(struct sqlite3 *db, struct sqlite3_stmt **stmt, const char *sql) {
	int rc = sqlite3_prepare_v3(db, sql, -1, 0, stmt, NULL);
	if (rc != SQLITE_OK) {
		sqlite3_finalize(*stmt);
		return db_check_sqlite_rc(db, rc);
	}
	return DB_OK;
}
