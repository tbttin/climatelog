#include "db_internal.h"

cl_status_t db_check_sqlite_rc(struct sqlite3 *ctx, int rc) {
	if (rc == SQLITE_OK || rc == SQLITE_DONE || rc == SQLITE_ROW) { return CL_OK; }

	int ext_rc = ctx ? sqlite3_extended_errcode(ctx) : rc;
	const char *err_mssg = ctx ? sqlite3_errmsg(ctx) : sqlite3_errstr(rc);
	LOG_ERR("SQLite error (rc = %d, ext = %d): %s", rc, ext_rc, err_mssg);

	switch (rc) {
		case SQLITE_BUSY:
		case SQLITE_LOCKED:
			return CL_ERR_BUSY;
		case SQLITE_CANTOPEN:
			return CL_NOT_FOUND;
		case SQLITE_PERM:
		case SQLITE_READONLY:
			return CL_ERR_PERM;
		default:
			return CL_ERR;
	}
}

cl_status_t db_check_reg_rc(cl_status_t rc) {
	if (rc != CL_OK) { LOG_ERR("Registry error (rc = %d): %s", rc, cl_strstt(rc)); }
	return rc;
}

cl_status_t db_exec_sql(struct sqlite3 *db, const char *sql) {
	SQL_TRY(db, sqlite3_exec(db, sql, NULL, NULL, NULL));
	return CL_OK;
}

cl_status_t db_prepare_stmt(struct sqlite3 *db, struct sqlite3_stmt **stmt, const char *sql) {
	int rc = sqlite3_prepare_v3(db, sql, -1, 0, stmt, NULL);
	if (rc != SQLITE_OK) {
		sqlite3_finalize(*stmt);
		return db_check_sqlite_rc(db, rc);
	}
	return CL_OK;
}
