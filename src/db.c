#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "db_internal.h"
#include "console_log.h"

/* TODO: Add location string length variable */
#define DB_LOC_BUF_LEN 128

typedef db_status_t (*row_loader_fn)(struct entity_registry *, struct sqlite3_stmt *);
static const int DB_VER = 2;

static int db_get_batch_limit();
static int db_get_ceiling();
static int db_get_max_devices();
static int db_get_max_locs();
static db_status_t db_set_db_version(struct db_context *ctx, int version);
static db_status_t db_verify_db_version(struct db_context *ctx, int version);
static db_status_t db_load_table_from_db(struct db_context *ctx, const char *sql, row_loader_fn parser);
static db_status_t db_register_device(struct db_context *ctx, int device_id);
static db_status_t db_register_loc(struct db_context *ctx, reg_id_t id);
static db_status_t db_reg_parse_and_set_device(struct entity_registry *reg, struct sqlite3_stmt *stmt);
static db_status_t db_reg_parse_and_set_loc(struct entity_registry *reg, struct sqlite3_stmt *stmt);
static db_status_t db_write_log_batch(struct db_context *ctx, const struct climate_log *log);
static db_status_t db_purge_old_logs(struct db_context *ctx);
static db_status_t db_begin_transaction(struct db_context *ctx);
static db_status_t db_end_transaction(struct db_context *ctx);
static db_status_t db_rollback(struct db_context *ctx);

db_status_t db_init(struct db_context **out_ctx, db_mode_t mode) {
	struct db_context *ctx = calloc(1, sizeof(*ctx));
	if (!ctx) { return DB_ERR_NOMEM; }
	*out_ctx = ctx;

	const char *db_file = getenv("CLIMATELOG_DB_FILE") ? getenv("CLIMATELOG_DB_FILE") : CLIMATELOG_DB_FILE;
	int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
	if (mode == DB_MODE_CLI)
	{
		flags = SQLITE_OPEN_READONLY;
	}

	SQL_TRY(sqlite3_open_v2(db_file, &ctx->handle, flags, NULL));
	DB_TRY(db_verify_db_version(ctx, DB_VER));
	SQL_TRY(sqlite3_busy_timeout(ctx->handle, SQLITE_TIMEOUT_BUSY));

	REG_TRY(reg_create(&ctx->reg, db_get_max_devices(), db_get_max_locs()));
	DB_TRY(db_load_table_from_db(ctx, "SELECT * FROM locations;", db_reg_parse_and_set_loc));
	DB_TRY(db_load_table_from_db(ctx, "SELECT * FROM devices;", db_reg_parse_and_set_device));

	if (mode == DB_MODE_CLI) { return DB_OK; }

	LOG_INFO("DB file: %s, batch size: %d, retention time: %s, device ID ceiling: %d", db_file, db_get_batch_limit(), DB_RETENTION_PERIOD, db_get_ceiling());

	const char *init_sql =
		"PRAGMA foreign_keys = OFF;"
		"PRAGMA journal_mode = WAL;"

		"CREATE TABLE IF NOT EXISTS locations ( \
		   id INTEGER PRIMARY KEY, \
		   name TEXT NOT NULL UNIQUE CHECK(length(trim(name)) > 0) \
		);"

		"CREATE TABLE IF NOT EXISTS devices ( \
		   hardware_id INTEGER PRIMARY KEY, \
		   location_id INTEGER NOT NULL, \
		   FOREIGN KEY (location_id) REFERENCES locations(id) ON UPDATE CASCADE ON DELETE RESTRICT \
		);"

		"CREATE TABLE IF NOT EXISTS climate_logs ( \
		   id INTEGER PRIMARY KEY, \
		   device_id INTEGER NOT NULL, \
		   temperature REAL NOT NULL, \
		   humidity REAL NOT NULL, \
		   timestamp INTEGER NOT NULL, \
		   sensor_failed INTEGER NOT NULL CHECK(sensor_failed IN (0, 1)), \
		   FOREIGN KEY (device_id) REFERENCES devices(hardware_id) ON UPDATE CASCADE ON DELETE CASCADE \
		);"

		"CREATE INDEX IF NOT EXISTS idx_logs_timestamp ON climate_logs (timestamp);";
	SQL_TRY(sqlite3_exec(ctx->handle, init_sql, NULL, NULL, NULL));

	SQL_TRY(sqlite3_prepare_v3(ctx->handle, "INSERT INTO locations VALUES (?, ?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->insert_location_stmt, NULL));
	SQL_TRY(sqlite3_prepare_v3(ctx->handle, "INSERT INTO devices VALUES (?, ?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->insert_device_stmt, NULL));
	SQL_TRY(sqlite3_prepare_v3(ctx->handle, "INSERT INTO climate_logs (device_id, temperature, humidity, timestamp, sensor_failed) VALUES (?, ROUND(?, 1), ROUND(?, 1), ?, ?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->insert_log_stmt, NULL));
	SQL_TRY(sqlite3_prepare_v3(ctx->handle, "DELETE FROM climate_logs WHERE timestamp < unixepoch('now', ?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->purge_device_stmt, NULL));

	DB_TRY(db_set_db_version(ctx, DB_VER));

	return DB_OK;
}

db_status_t db_flush(struct db_context *ctx) {
	if (!ctx || !ctx->in_transaction) { return DB_OK; }

	if (ctx->batch_count) {
		db_status_t status = db_end_transaction(ctx);
		if (status != DB_OK) { return status; }
		ctx->batch_count = 0;
	}
	else {
		db_rollback(ctx);
	}

	ctx->in_transaction = false;
	return DB_OK;
}

db_status_t db_ingest_log(struct db_context *ctx, const struct climate_log *log) {
	db_status_t status;

	if (!ctx->in_transaction) {
		DB_TRY(db_begin_transaction(ctx));
		ctx->in_transaction = true;
	}

	status = db_register_device(ctx, log->device_id);
	char loc_buf[DB_LOC_BUF_LEN] = { 0 };

	if (status == DB_ERR_OUT_OF_RANGE) {
		LOG_WARN("Skipping log processing cycle for problematic device id=%d", log->device_id);
		return DB_OK;
	} else if (status == DB_OK) {
		DB_TRY(db_get_dev_loc_name(ctx, log->device_id, loc_buf, sizeof(loc_buf)));
		LOG_INFO("New device registered (id=%d dev_loc=%s)", log->device_id, loc_buf);
	} else if (status != DB_ID_ALREADY_EXISTS) {
		goto rollback;
	}

	if (log->sensor_failed) {
		DB_TRY(db_get_dev_loc_name(ctx, log->device_id, loc_buf, sizeof(loc_buf)));
		LOG_WARN("Sensor fault: dev=%02d dev_loc=%-6s temp=%4.1fC humid=%4.1f%%", log->device_id, loc_buf, log->temp, log->humid);
	}

	if ((status = db_write_log_batch(ctx, log)) != DB_OK) {
		goto rollback;
	}

	if (++ctx->batch_count >= db_get_batch_limit()) {
		if ((status = db_flush(ctx)) != DB_OK) { return status; }
		db_purge_old_logs(ctx);
	}

	return DB_OK;

rollback:
	db_rollback(ctx);
	ctx->in_transaction = false;
	ctx->batch_count = 0;

	return status;
}

const char *db_strstt(db_status_t s) {
	switch (s) {
		case DB_OK: return "Success";
		case DB_ID_ALREADY_EXISTS: return "ID existed";
		case DB_ID_NOT_FOUND: return "ID not found";
		case DB_ERR_INVALID_ID: return "Invalid ID";
		case DB_ERR_NOMEM: return "Run out of memory";
		case DB_ERR_OUT_OF_RANGE: return "ID out of range";
		case DB_ERR_BUSY: return "DB busy";
		case DB_ERR_FILE_NOT_FOUND: return "File not found";
		case DB_ERR_PERM: return "Not have permission";
		case DB_ERR: return "Uknown error";
	}
	return "Unknown error";
}

void db_close(struct db_context *ctx) {
	if (!ctx) return;

	db_flush(ctx);
	sqlite3_finalize(ctx->insert_log_stmt);
	sqlite3_finalize(ctx->insert_device_stmt);
	sqlite3_finalize(ctx->insert_location_stmt);
	sqlite3_finalize(ctx->purge_device_stmt);
	sqlite3_close_v2(ctx->handle);
	reg_destroy(ctx->reg);
	free(ctx);
}

static int db_get_ceiling() {
	int ceiling = DB_DEVICE_ID_MAX;
	if (ceiling < 4) {
		ceiling = 4;
	  	LOG_WARN("Ceiling is too small, new ceiling: %d", ceiling);
	}
	if (ceiling > 10000) {
		ceiling = 10000;
	  	LOG_WARN("Ceiling is too big, new ceiling: %d", ceiling);
	}

	return ceiling;
}

static int db_get_max_devices() {
	int limit = DB_DEVICE_ID_MAX;
	if (limit < 0 || limit > 1000) { limit = 1000; }
	return limit;
}

static int db_get_max_locs() {
	int limit = DB_LOCATION_ID_MAX;
	if (limit < 0 || limit > 1000) { limit = 1000; }
	return limit;
}

static int db_get_batch_limit() {
	int limit = DB_BATCH_LIMIT;
	if (limit < 0 || limit > 1800) { limit = 1800; }
	return limit;
}

static db_status_t db_set_db_version(struct db_context *ctx, int version) {
	char sql[64];
	snprintf(sql, sizeof(sql), "PRAGMA user_version = %d;", version);
	SQL_TRY(sqlite3_exec(ctx->handle, sql, NULL, NULL, NULL));
	return DB_OK;
}

static db_status_t db_verify_db_version(struct db_context *ctx, int version) {
	struct sqlite3_stmt *stmt = NULL;
	SQL_TRY(sqlite3_prepare_v3(ctx->handle, "PRAGMA user_version;", -1, 0, &stmt, NULL));

	int rc = sqlite3_step(stmt);
	if (rc != SQLITE_ROW) {
		sqlite3_finalize(stmt);
		return db_check_sqlite_rc(rc, ctx->handle);
	}

	int current_ver = sqlite3_column_int(stmt, 0);
	sqlite3_finalize(stmt);

	if (!current_ver) { db_set_db_version(ctx, version); }

	if (current_ver != version) {
		LOG_ERR("Database schema version mismatch: expected %d, got %d", version, current_ver);
		return DB_ERR;
	}

	return DB_OK;
}

static db_status_t db_register_loc(struct db_context *ctx, reg_id_t id) {
	char buf[DB_LOC_BUF_LEN] = { 0 };

	reg_status_t rs = reg_get_loc_name(ctx->reg, id, buf, sizeof(buf));
	if (rs != REG_OK && rs != REG_NOT_FOUND) { return db_map_reg_rc(rs); }
	if (*buf) { return DB_ID_ALREADY_EXISTS; }

	snprintf(buf, sizeof(buf), "ROOM_%c", id % 26 + 'A');
	REG_TRY(reg_set_loc_name(ctx->reg, id, buf));

	sqlite3_bind_int(ctx->insert_location_stmt, 1, id);
	sqlite3_bind_text(ctx->insert_location_stmt, 2, buf, -1, SQLITE_STATIC);
	int rc = sqlite3_step(ctx->insert_location_stmt);
	sqlite3_reset(ctx->insert_location_stmt);

	return db_check_sqlite_rc(rc, ctx->handle);
}

static db_status_t db_register_device(struct db_context *ctx, int id) {
	if (id < 1) { return DB_ERR_INVALID_ID; }

	reg_id_t device_id = id, loc_id = 0;
	reg_status_t rs = reg_get_dev_loc(ctx->reg, device_id, &loc_id);

	if (rs != REG_OK && rs != REG_NOT_FOUND) { return db_map_reg_rc(rs); }
	if (loc_id) { return DB_ID_ALREADY_EXISTS; }

	loc_id = random() % db_get_max_locs() + 1 + 5;
	DB_TRY(db_register_loc(ctx, loc_id));

	sqlite3_bind_int(ctx->insert_device_stmt,1, id);
	sqlite3_bind_int(ctx->insert_device_stmt,2, loc_id);
	int rc = sqlite3_step(ctx->insert_location_stmt);
	sqlite3_reset(ctx->insert_device_stmt);

	return db_check_sqlite_rc(rc, ctx->handle);
}

static db_status_t db_write_log_batch(struct db_context *ctx, const struct climate_log *log) {
	sqlite3_bind_int(ctx->insert_log_stmt, 1, log->device_id);
	sqlite3_bind_double(ctx->insert_log_stmt, 2, log->temp);
	sqlite3_bind_double(ctx->insert_log_stmt, 3, log->humid);
	sqlite3_bind_int64(ctx->insert_log_stmt, 4, log->timestamp);
	sqlite3_bind_int(ctx->insert_log_stmt, 5, log->sensor_failed);

	int rc = sqlite3_step(ctx->insert_log_stmt);
	sqlite3_reset(ctx->insert_log_stmt);

	return db_check_sqlite_rc(rc, ctx->handle);
}

static db_status_t db_purge_old_logs(struct db_context *ctx) {
	sqlite3_bind_text(ctx->purge_device_stmt, 1, DB_RETENTION_PERIOD, -1, SQLITE_STATIC);
	SQL_TRY(sqlite3_step(ctx->purge_device_stmt));
	sqlite3_reset(ctx->purge_device_stmt);
	return DB_OK;
}

static db_status_t db_begin_transaction(struct db_context *ctx) {
	SQL_TRY(sqlite3_exec(ctx->handle, "BEGIN TRANSACTION;", NULL, NULL, NULL));

	return DB_OK;
}

static db_status_t db_end_transaction(struct db_context *ctx) {
	SQL_TRY(sqlite3_exec(ctx->handle, "COMMIT;", NULL, NULL, NULL));

	return DB_OK;
}

static db_status_t db_rollback(struct db_context *ctx) {
	SQL_TRY(sqlite3_exec(ctx->handle, "ROLLBACK;", NULL, NULL, NULL));

	return DB_OK;
}

static db_status_t db_reg_parse_and_set_device(struct entity_registry *reg, struct sqlite3_stmt *stmt) {
	int hardware_id = sqlite3_column_int(stmt, 0);
	int location_id = sqlite3_column_int(stmt, 1);
	REG_TRY(reg_set_dev_loc(reg, hardware_id, location_id));
	return DB_OK;
}

static db_status_t db_reg_parse_and_set_loc(struct entity_registry *reg, struct sqlite3_stmt *stmt) {
	int id = sqlite3_column_int(stmt, 0);
	const char *name = (const char *)sqlite3_column_text(stmt, 1);
	REG_TRY(reg_set_loc_name(reg, id, name));
	return DB_OK;
}

static db_status_t db_load_table_from_db(struct db_context *ctx, const char *sql, row_loader_fn parser) {
	struct sqlite3_stmt *stmt = NULL;
	SQL_TRY(sqlite3_prepare_v3(ctx->handle, sql, -1, 0, &stmt, NULL));
	while (sqlite3_step(stmt) == SQLITE_ROW) {
		db_status_t status = parser(ctx->reg, stmt);
		if (status == DB_ERR_OUT_OF_RANGE) {
			if (DB_EXIT_ON_DB_INVALID_INDEX) {
				sqlite3_finalize(stmt);
				return status;
			}
			continue;
		}
		if (status != DB_OK) {
			sqlite3_finalize(stmt);
			return status;
		}
	}
	sqlite3_finalize(stmt);
	return DB_OK;
}

