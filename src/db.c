#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "db_internal.h"
#include "console_log.h"

typedef db_status_t (*row_loader_fn)(struct entity_registry *, struct sqlite3_stmt *);
static const int DB_VER = 2;

static int db_clamp_int(int val, int min, int max);
static int db_get_batch_limit();
static int db_get_max_devices();
static int db_get_max_locs();
static db_status_t db_set_db_version(struct sqlite3 *db, int version);
static db_status_t db_verify_db_version(struct sqlite3 *db, int version);
static db_status_t db_reg_parse_and_set_device(struct entity_registry *reg, struct sqlite3_stmt *stmt);
static db_status_t db_reg_parse_and_set_loc(struct entity_registry *reg, struct sqlite3_stmt *stmt);

static db_status_t db_load_table_from_db(struct db_context *ctx, const char *sql, row_loader_fn parser);
static void db_gen_loc_name(char *buf, size_t len);
static db_status_t db_register_device(struct db_context *ctx, int device_id);
static db_status_t db_register_loc(struct db_context *ctx, reg_id_t id);
static db_status_t db_write_log_batch(struct db_context *ctx, const struct climate_log *log);
static db_status_t db_purge_old_logs(struct db_context *ctx);
static db_status_t db_exec_sql(struct sqlite3 *db, const char *sql);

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

	SQL_TRY(ctx->handle, sqlite3_open_v2(db_file, &ctx->handle, flags, NULL));
	SQL_TRY(ctx->handle, sqlite3_busy_timeout(ctx->handle, SQLITE_TIMEOUT_BUSY));
	DB_TRY(db_verify_db_version(ctx->handle, DB_VER));

	if (mode == DB_MODE_CLI) { return DB_OK; }

	const char *init_sql =
		"PRAGMA foreign_keys = ON;"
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
	SQL_TRY(ctx->handle, sqlite3_exec(ctx->handle, init_sql, NULL, NULL, NULL));

	REG_TRY(reg_create(&ctx->reg, db_get_max_devices(), db_get_max_locs()));
	DB_TRY(db_load_table_from_db(ctx, "SELECT id, name FROM locations;", db_reg_parse_and_set_loc));
	DB_TRY(db_load_table_from_db(ctx, "SELECT hardware_id, location_id FROM devices;", db_reg_parse_and_set_device));

	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, "INSERT OR IGNORE INTO locations (name) VALUES (?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->insert_location_stmt, NULL));
	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, "INSERT OR IGNORE INTO devices VALUES (?, ?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->insert_device_stmt, NULL));
	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, "INSERT OR IGNORE INTO climate_logs (device_id, temperature, humidity, timestamp, sensor_failed) VALUES (?, ROUND(?, 1), ROUND(?, 1), ?, ?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->insert_log_stmt, NULL));
	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, "DELETE FROM climate_logs WHERE timestamp < unixepoch('now', ?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->purge_device_stmt, NULL));

	LOG_INFO("DB file: %s, batch size: %d, retention time: %s, device ID ceiling: %d", db_file, db_get_batch_limit(), DB_RETENTION_PERIOD, db_get_max_devices());

	return DB_OK;
}

db_status_t db_flush(struct db_context *ctx) {
	if (!ctx || !ctx->in_transaction) { return DB_OK; }

	if (ctx->batch_count) {
		DB_TRY(db_exec_sql(ctx->handle, "COMMIT;"));
		ctx->batch_count = 0;
	}
	else {
		db_exec_sql(ctx->handle, "ROLLBACK;");
	}

	ctx->in_transaction = false;
	return DB_OK;
}

db_status_t db_ingest_log(struct db_context *ctx, const struct climate_log *log) {
	db_status_t status;

	if (!ctx->in_transaction) {
		DB_TRY(db_exec_sql(ctx->handle, "BEGIN TRANSACTION;"));
		ctx->in_transaction = true;
	}

	status = db_register_device(ctx, log->device_id);
	char loc_buf[REG_STR_LOC_MAX_LEN + 1] = { 0 };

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
	db_exec_sql(ctx->handle, "ROLLBACK;");
	ctx->in_transaction = false;
	ctx->batch_count = 0;

	return status;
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

const char *db_strstt(db_status_t s) {
       switch (s) {
               case DB_OK: return "Success";
               case DB_ID_ALREADY_EXISTS: return "ID existed";
               case DB_ID_NOT_FOUND: return "ID not found";
               case DB_ERR_INVALID_ID: return "Invalid ID";
               case DB_ERR_NULL_PTR: return "Invalid poiter args";
               case DB_ERR_INVALID_ARGS: return "Invalid args";
               case DB_ERR_INVALID_STR: return "Invalid string args";
               case DB_ERR_BUF_TOO_SMALL: return "String buffer size too small";
               case DB_ERR_POOL_FULL: return "String pool is full";
               case DB_ERR_NOMEM: return "Run out of memory";
               case DB_ERR_OUT_OF_RANGE: return "ID out of range";
               case DB_ERR_BUSY: return "DB busy";
               case DB_ERR_FILE_NOT_FOUND: return "File not found";
               case DB_ERR_PERM: return "Not have permission";
               case DB_ERR: return "Uknown error";
       }
       return "Unknown error";
}

static int db_clamp_int(int val, int min, int max) {
	if (val < min) { return min; }
	if (val > max) { return max; }
	return val;
}

static int db_get_max_devices() {
	int clamped = db_clamp_int(DB_DEVICE_ID_MAX, 1, 1000);
	if (clamped != DB_DEVICE_ID_MAX) { LOG_WARN("Using clamped devices ceiling: %d", clamped); }
	return clamped;
}

static int db_get_max_locs() {
	int clamped = db_clamp_int(DB_LOCATION_ID_MAX, 1, 1000);
	if (clamped != DB_LOCATION_ID_MAX) { LOG_WARN("Using clamped locations ceiling: %d", clamped); }
	return clamped;
}

static int db_get_batch_limit() {
	int clamped = db_clamp_int(DB_BATCH_LIMIT, 1, 1000);
	if (clamped != DB_BATCH_LIMIT) { LOG_WARN("Using clamped batch limit: %d", clamped); }
	return clamped;
}

static db_status_t db_exec_sql(struct sqlite3 *db, const char *sql) {
	SQL_TRY(db, sqlite3_exec(db, sql, NULL, NULL, NULL));
	return DB_OK;
}

static db_status_t db_set_db_version(struct sqlite3 *db, int version) {
	char sql[64];
	snprintf(sql, sizeof(sql), "PRAGMA user_version = %d;", version);
	SQL_TRY(db, sqlite3_exec(db, sql, NULL, NULL, NULL));
	return DB_OK;
}

static db_status_t db_verify_db_version(struct sqlite3 *db, int version) {
	struct sqlite3_stmt *stmt = NULL;
	SQL_TRY(db, sqlite3_prepare_v3(db, "PRAGMA user_version;", -1, 0, &stmt, NULL));

	int rc = sqlite3_step(stmt);
	if (rc != SQLITE_ROW) {
		sqlite3_finalize(stmt);
		return db_check_sqlite_rc(db, rc);
	}

	int current_ver = sqlite3_column_int(stmt, 0);
	sqlite3_finalize(stmt);

	if (!current_ver) {
		db_set_db_version(db, version);
		current_ver = version;
	}

	if (current_ver != version) {
		LOG_ERR("Database schema version mismatch: expected %d, got %d", version, current_ver);
		return DB_ERR;
	}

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
	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, sql, -1, 0, &stmt, NULL));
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

static void db_gen_loc_name(char *buf, size_t len) {
	static const char *zones[] = {
		"SERVER_ROOM", "LAB", "WAREHOUSE", "COLD_STORAGE",
		"OFFICE", "GREENHOUSE", "CLEANROOM", "UTILITY_BAY"
	};
	size_t num_zones = sizeof(zones) / sizeof(zones[0]);

	unsigned floor = (unsigned)((random() % 5) + 1);
	const char *zone = zones[(size_t)random() % num_zones];
	char wing = (char)('A' + (random() % 4));

	snprintf(buf, len, "FLOOR_%u_%s_ROOM_%c", floor, zone, wing);
}

static db_status_t db_register_loc(struct db_context *ctx, reg_id_t id) {
	char buf[REG_STR_LOC_MAX_LEN + 1] = { 0 };
	reg_status_t rs = reg_get_loc_name(ctx->reg, id, buf, sizeof(buf));
	if (rs != REG_OK && rs != REG_NOT_FOUND) { return db_map_reg_rc(rs); }
	if (*buf) { return DB_ID_ALREADY_EXISTS; }

	db_gen_loc_name(buf, sizeof(buf));
	REG_TRY(reg_set_loc_name(ctx->reg, id, buf));

	sqlite3_bind_int(ctx->insert_location_stmt, 1, id);
	sqlite3_bind_text(ctx->insert_location_stmt, 2, buf, -1, SQLITE_STATIC);
	int rc = sqlite3_step(ctx->insert_location_stmt);
	sqlite3_reset(ctx->insert_location_stmt);
	if (rc != SQLITE_DONE) { return db_check_sqlite_rc(ctx->handle, rc); }

	return DB_OK;
}

static db_status_t db_register_device(struct db_context *ctx, int id) {
	if (id < 1) { return DB_ERR_INVALID_ID; }

	reg_id_t device_id = id, loc_id = 0;
	reg_status_t rs = reg_get_dev_loc(ctx->reg, device_id, &loc_id);
	if (rs != REG_OK && rs != REG_NOT_FOUND) { return db_map_reg_rc(rs); }
	if (loc_id) { return DB_ID_ALREADY_EXISTS; }

	/* Assign new device a location */
	loc_id = random() % db_get_max_locs() + 1 + 5;
	DB_TRY(db_register_loc(ctx, loc_id));

	sqlite3_bind_int(ctx->insert_device_stmt,1, device_id);
	sqlite3_bind_int(ctx->insert_device_stmt,2, loc_id);
	int rc = sqlite3_step(ctx->insert_device_stmt);
	sqlite3_reset(ctx->insert_device_stmt);
	if (rc != SQLITE_DONE) { return db_check_sqlite_rc(ctx->handle, rc); }
	
	REG_TRY(reg_set_dev_loc(ctx->reg, device_id, loc_id));

	return DB_OK;
}

static db_status_t db_write_log_batch(struct db_context *ctx, const struct climate_log *log) {
	sqlite3_bind_int(ctx->insert_log_stmt, 1, log->device_id);
	sqlite3_bind_double(ctx->insert_log_stmt, 2, log->temp);
	sqlite3_bind_double(ctx->insert_log_stmt, 3, log->humid);
	sqlite3_bind_int64(ctx->insert_log_stmt, 4, log->timestamp);
	sqlite3_bind_int(ctx->insert_log_stmt, 5, log->sensor_failed);

	int rc = sqlite3_step(ctx->insert_log_stmt);
	sqlite3_reset(ctx->insert_log_stmt);

	return db_check_sqlite_rc(ctx->handle, rc);
}

static db_status_t db_purge_old_logs(struct db_context *ctx) {
	sqlite3_bind_text(ctx->purge_device_stmt, 1, DB_RETENTION_PERIOD, -1, SQLITE_STATIC);
	SQL_TRY(ctx->handle, sqlite3_step(ctx->purge_device_stmt));
	sqlite3_reset(ctx->purge_device_stmt);
	return DB_OK;
}

