#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "db_internal.h"

/* TODO:
 * Add migrate.sh, which backup and run old SQLITE migrate scripts
 * Sync cache after rollback
 * Run retention clean up every hour
 * Room filter, per-room analytic CLI (MIN, MAX, AVG)
 * Welford's algorithm...
 * Use ring buffer to store last records
 * Hash bucket - string pool
 * Hash SQLITE ID
 * Smooth SQLITE int type and reg_*_t
 * A map that stranslate DB ID to small array ID
 * */

typedef cl_status_t (*row_loader_fn)(struct entity_registry *, struct sqlite3_stmt *);

static int db_clamp_int(int val, int min, int max);
static int db_get_batch_limit();
static int db_get_max_devices();
static int db_get_max_locs();
static cl_status_t db_srr(struct sqlite3 *db, struct sqlite3_stmt *stmt);
static void db_gen_loc_name(reg_id_t id, char *buf, size_t len);
static cl_status_t db_reg_parse_and_set_device(struct entity_registry *reg, struct sqlite3_stmt *stmt);
static cl_status_t db_reg_parse_and_set_loc(struct entity_registry *reg, struct sqlite3_stmt *stmt);

static cl_status_t db_load_table(struct db_context *ctx, const char *sql, row_loader_fn parser);
static cl_status_t db_register_device(struct db_context *ctx, int device_id);
static cl_status_t db_register_loc(struct db_context *ctx, reg_id_t id);
static cl_status_t db_write_log_batch(struct db_context *ctx, const struct climate_log *log);
static cl_status_t db_load_tables_from_db(struct db_context *ctx);
static cl_status_t db_rollback(struct db_context *ctx);
static cl_status_t db_purge_old_logs(struct db_context *ctx);

cl_status_t db_init(struct db_context **out_ctx, db_mode_t mode) {
	struct db_context *ctx = calloc(1, sizeof(*ctx));
	if (!ctx) { return CL_ERR_NOMEM; }
	*out_ctx = ctx;

	const char *db_file = getenv("CLIMATELOG_DB_FILE") ? getenv("CLIMATELOG_DB_FILE") : CLIMATELOG_DB_FILE;
	int flags = (mode == DB_MODE_CLI)
		? SQLITE_OPEN_READONLY
		: (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);

	SQL_TRY(ctx->handle, sqlite3_open_v2(db_file, &ctx->handle, flags, NULL));
	LOG_DEBUG("Connected DB file: %s", db_file);

	SQL_TRY(ctx->handle, sqlite3_busy_timeout(ctx->handle, SQLITE_TIMEOUT_BUSY));

	if (mode == DB_MODE_CLI) {
		DB_TRY(db_exec_sql(ctx->handle, "PRAGMA temp_store = MEMORY;"));
		DB_TRY(db_ensure_schema(ctx->handle));
		return CL_OK;
	}

	DB_TRY(db_exec_sql(ctx->handle, "PRAGMA journal_mode = WAL;"));
	DB_TRY(db_exec_sql(ctx->handle, "PRAGMA synchronous = NORMAL;"));
	DB_TRY(db_exec_sql(ctx->handle, "PRAGMA temp_store = MEMORY;"));
	DB_TRY(db_ensure_schema(ctx->handle));

	REG_TRY(reg_create(&ctx->reg, db_get_max_devices(), db_get_max_locs()));
	DB_TRY(db_load_tables_from_db(ctx));

	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, "INSERT INTO locations VALUES (?, ?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->insert_location_stmt, NULL));
	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, "INSERT INTO devices VALUES (?, ?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->insert_device_stmt, NULL));
	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle,
						"INSERT OR IGNORE INTO climate_logs (device_id, temperature, humidity, timestamp, sensor_failed) \
						 VALUES (?, ROUND(?, 1), ROUND(?, 1), ?, ?);",
						 -1, SQLITE_PREPARE_PERSISTENT, &ctx->insert_log_stmt, NULL));
	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle,
		"INSERT INTO climate_hourly ("
		"  device_id, hour_ts, min_temp, max_temp, avg_temp, "
		"  min_humid, max_humid, avg_humid, sample_cnt, fault_cnt"
		") "
		"SELECT "
		"  device_id, "
		"  (timestamp / 3600) * 3600 AS hour_ts, "
		"  MIN(CASE WHEN sensor_failed = 0 THEN temperature END), "
		"  MAX(CASE WHEN sensor_failed = 0 THEN temperature END), "
		"  AVG(CASE WHEN sensor_failed = 0 THEN temperature END), "
		"  MIN(CASE WHEN sensor_failed = 0 THEN humidity END), "
		"  MAX(CASE WHEN sensor_failed = 0 THEN humidity END), "
		"  AVG(CASE WHEN sensor_failed = 0 THEN humidity END), "
		"  COUNT(*), "
		"  SUM(sensor_failed) "
		"FROM climate_logs "
		"WHERE timestamp < ?1 "
		"GROUP BY device_id, hour_ts "
		"ON CONFLICT(device_id, hour_ts) DO UPDATE SET "
		"  min_temp   = COALESCE(MIN(climate_hourly.min_temp, excluded.min_temp), climate_hourly.min_temp, excluded.min_temp), "
		"  max_temp   = COALESCE(MAX(climate_hourly.max_temp, excluded.max_temp), climate_hourly.max_temp, excluded.max_temp), "
		"  avg_temp   = CASE "
		"    WHEN excluded.avg_temp IS NULL THEN climate_hourly.avg_temp "
		"    WHEN climate_hourly.avg_temp IS NULL THEN excluded.avg_temp "
		"    ELSE ((climate_hourly.avg_temp * (climate_hourly.sample_cnt - climate_hourly.fault_cnt)) + "
		"          (excluded.avg_temp * (excluded.sample_cnt - excluded.fault_cnt))) / "
		"         ((climate_hourly.sample_cnt - climate_hourly.fault_cnt) + (excluded.sample_cnt - excluded.fault_cnt)) "
		"  END, "
		"  min_humid  = COALESCE(MIN(climate_hourly.min_humid, excluded.min_humid), climate_hourly.min_humid, excluded.min_humid), "
		"  max_humid  = COALESCE(MAX(climate_hourly.max_humid, excluded.max_humid), climate_hourly.max_humid, excluded.max_humid), "
		"  avg_humid  = CASE "
		"    WHEN excluded.avg_humid IS NULL THEN climate_hourly.avg_humid "
		"    WHEN climate_hourly.avg_humid IS NULL THEN excluded.avg_humid "
		"    ELSE ((climate_hourly.avg_humid * (climate_hourly.sample_cnt - climate_hourly.fault_cnt)) + "
		"          (excluded.avg_humid * (excluded.sample_cnt - excluded.fault_cnt))) / "
		"         ((climate_hourly.sample_cnt - climate_hourly.fault_cnt) + (excluded.sample_cnt - excluded.fault_cnt)) "
		"  END, "
		"  sample_cnt = climate_hourly.sample_cnt + excluded.sample_cnt, "
		"  fault_cnt  = climate_hourly.fault_cnt + excluded.fault_cnt;",
		-1, SQLITE_PREPARE_PERSISTENT, &ctx->rollup_hourly_stmt, NULL));

	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle,
						"DELETE FROM climate_logs WHERE timestamp < ?1;",
						-1, SQLITE_PREPARE_PERSISTENT, &ctx->purge_device_stmt, NULL));

	ctx->last_purge_time = 0;

	LOG_INFO("DB file: %s, batch size: %d, retention time: %s, maximum devices: %d, maximum locations: %d",
		 db_file, db_get_batch_limit(), DB_RETENTION_PERIOD, db_get_max_devices(), db_get_max_locs());

	return CL_OK;
}

cl_status_t db_flush(struct db_context *ctx) {
	if (!ctx || !ctx->in_transaction) { return CL_OK; }

	if (ctx->batch_count) {
		DB_TRY(db_exec_sql(ctx->handle, "COMMIT;"));
		ctx->batch_count = 0;
	}
	else {
		DB_TRY(db_rollback(ctx));
	}

	ctx->in_transaction = false;
	return CL_OK;
}

cl_status_t db_ingest_log(struct db_context *ctx, const struct climate_log *log) {
	if (!log) { return CL_ERR_INVALID_ARG; }
	cl_status_t status;

	if (!ctx->in_transaction) {
		if ((status = db_exec_sql(ctx->handle, "BEGIN TRANSACTION;"))) { goto rollback; }
		ctx->in_transaction = true;
	}

	status = db_register_device(ctx, log->device_id);
	const char *loc_name = NULL;

	if (status == CL_ERR_OUT_OF_RANGE) {
		LOG_WARN("Skipping log processing cycle for problematic device id=%d", log->device_id);
		return CL_OK;
	} else if (status == CL_OK) {
		if (reg_get_dev_loc_name(ctx->reg, log->device_id, &loc_name) != CL_OK) { goto rollback; }
		LOG_INFO("New device registered (id=%d dev_loc=%s)", log->device_id, loc_name);
	} else if (status != CL_EXISTS) {
		goto rollback;
	}

	if (log->sensor_failed) {
		if (reg_get_dev_loc_name(ctx->reg, log->device_id, &loc_name) != CL_OK) { goto rollback; }
		LOG_WARN("Sensor fault: dev=%02d dev_loc=%-6s temp=%4.1fC humid=%4.1f%%", log->device_id, loc_name, log->temp, log->humid);
	}

	if ((status = db_write_log_batch(ctx, log)) != CL_OK) { goto rollback; }

	if (++ctx->batch_count >= db_get_batch_limit()) {
		if ((status = db_flush(ctx))) { goto rollback; }
		if ((status = db_purge_old_logs(ctx))) { goto rollback; }
	}
	return CL_OK;

rollback:
	DB_TRY(db_rollback(ctx));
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
	sqlite3_finalize(ctx->rollup_hourly_stmt);
	sqlite3_finalize(ctx->purge_device_stmt);
	if (ctx->handle && sqlite3_db_readonly(ctx->handle, "main") == 0) {
		sqlite3_exec(ctx->handle, "PRAGMA optimize;", NULL, NULL, NULL);
	}
	sqlite3_close_v2(ctx->handle);
	reg_destroy(ctx->reg);
	free(ctx);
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

static cl_status_t db_srr(struct sqlite3 *db, struct sqlite3_stmt *stmt) {
	int rc = sqlite3_step(stmt);
	cl_status_t status = db_check_sqlite_rc(db, rc);
	sqlite3_reset(stmt);
	return status;
}

static cl_status_t db_reg_parse_and_set_device(struct entity_registry *reg, struct sqlite3_stmt *stmt) {
	int hardware_id = sqlite3_column_int(stmt, 0);
	int location_id = sqlite3_column_int(stmt, 1);
	REG_TRY(reg_set_dev_loc(reg, hardware_id, location_id));
	return CL_OK;
}

static cl_status_t db_reg_parse_and_set_loc(struct entity_registry *reg, struct sqlite3_stmt *stmt) {
	int id = sqlite3_column_int(stmt, 0);
	const char *name = (const char *)sqlite3_column_text(stmt, 1);
	REG_TRY(reg_set_loc_name(reg, id, name));
	return CL_OK;
}

static cl_status_t db_load_table(struct db_context *ctx, const char *sql, row_loader_fn parser) {
	struct sqlite3_stmt *stmt = NULL;
	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, sql, -1, 0, &stmt, NULL));
	while (sqlite3_step(stmt) == SQLITE_ROW) {
		cl_status_t status = parser(ctx->reg, stmt);
		if (status == CL_ERR_OUT_OF_RANGE) {
			if (DB_EXIT_ON_DB_INVALID_INDEX) {
				sqlite3_finalize(stmt);
				return status;
			}
			continue;
		}
		if (status != CL_OK) {
			sqlite3_finalize(stmt);
			return status;
		}
	}
	sqlite3_finalize(stmt);
	return CL_OK;
}

static void db_gen_loc_name(reg_id_t id, char *buf, size_t len) {
	/* TODO: Fixed length, improve string pool intern */
	static const char *types[] = {
		"SERVER", "LAB", "WAREHOUSE", "COLD_STORAGE",
		"OFFICE", "GREENHOUSE", "CLEANROOM", "UTILITY"
	};
	unsigned n = (unsigned)(id - 1);
	unsigned letter = n % 4;
	unsigned type = (n / 4) % 8;
	unsigned floor = (n / 32) + 1;
	/* Mathematics and CS */

	snprintf(buf, len, "FLOOR_%u_%s_ROOM_%c", floor, types[type], 'A' + letter);
}

static cl_status_t db_register_loc(struct db_context *ctx, reg_id_t id) {
	char buf[REG_STR_LOC_MAX_LEN + 1] = { 0 };

	cl_status_t status = reg_has_loc(ctx->reg, id);
	if (status != CL_NOT_FOUND) { return status; }

	db_gen_loc_name(id, buf, sizeof(buf));
	sqlite3_bind_int(ctx->insert_location_stmt, 1, id);
	sqlite3_bind_text(ctx->insert_location_stmt, 2, buf, -1, SQLITE_TRANSIENT);
	DB_TRY(db_srr(ctx->handle, ctx->insert_location_stmt));

	REG_TRY(reg_set_loc_name(ctx->reg, id, buf));
	return CL_OK;
}

static cl_status_t db_register_device(struct db_context *ctx, int id) {
	if (id < 1) { return CL_ERR_INVALID_ARG; }

	reg_id_t device_id = id, loc_id = 0;
	cl_status_t status = reg_get_dev_loc(ctx->reg, device_id, &loc_id);
	if (status != CL_OK && status != CL_NOT_FOUND) { return status; }
	if (loc_id) { return CL_EXISTS; }

	/* Assign new device a location */
	loc_id = rand() % db_get_max_locs() + 1;
	status = db_register_loc(ctx, loc_id);
	if (status != CL_OK && status != CL_EXISTS) { return status; }

	sqlite3_bind_int(ctx->insert_device_stmt,1, device_id);
	sqlite3_bind_int(ctx->insert_device_stmt,2, loc_id);
	DB_TRY(db_srr(ctx->handle, ctx->insert_device_stmt));
	
	REG_TRY(reg_set_dev_loc(ctx->reg, device_id, loc_id));

	return CL_OK;
}

static cl_status_t db_write_log_batch(struct db_context *ctx, const struct climate_log *log) {
	sqlite3_bind_int(ctx->insert_log_stmt, 1, log->device_id);
	sqlite3_bind_double(ctx->insert_log_stmt, 2, log->temp);
	sqlite3_bind_double(ctx->insert_log_stmt, 3, log->humid);
	sqlite3_bind_int64(ctx->insert_log_stmt, 4, log->timestamp);
	sqlite3_bind_int(ctx->insert_log_stmt, 5, log->sensor_failed);
	return db_srr(ctx->handle, ctx->insert_log_stmt);
}

static cl_status_t db_purge_old_logs(struct db_context *ctx) {
	time_t now_t = time(NULL);
	if (now_t - ctx->last_purge_time <= 3600) {
		LOG_DEBUG("Purging? Not yet! (%ld)", now_t - ctx->last_purge_time);
		return CL_OK;
	}

	struct sqlite3_stmt *cutoff_stmt = NULL;
	DB_TRY(db_prepare_stmt(ctx->handle, &cutoff_stmt, "SELECT unixepoch('now', ?1);"));
	sqlite3_bind_text(cutoff_stmt, 1, DB_RETENTION_PERIOD, -1, SQLITE_STATIC);
	int rc = sqlite3_step(cutoff_stmt);
	if (rc != SQLITE_ROW) {
		sqlite3_finalize(cutoff_stmt);
		return db_check_sqlite_rc(ctx->handle, rc);
	}
	sqlite3_int64 cutoff_ts = sqlite3_column_int64(cutoff_stmt, 0);
	sqlite3_finalize(cutoff_stmt);

	DB_TRY(db_exec_sql(ctx->handle, "BEGIN IMMEDIATE TRANSACTION;"));

	sqlite3_bind_int64(ctx->rollup_hourly_stmt, 1, cutoff_ts);
	if (db_srr(ctx->handle, ctx->rollup_hourly_stmt) != CL_OK) {
		db_exec_sql(ctx->handle, "ROLLBACK;");
		return CL_ERR;
	}

	sqlite3_bind_int64(ctx->purge_device_stmt, 1, cutoff_ts);
	if (db_srr(ctx->handle, ctx->purge_device_stmt) != CL_OK) {
		db_exec_sql(ctx->handle, "ROLLBACK;");
		return CL_ERR;
	}

	DB_TRY(db_exec_sql(ctx->handle, "COMMIT;"));
	ctx->last_purge_time = now_t;
	return CL_OK;
}

static cl_status_t db_load_tables_from_db(struct db_context *ctx) {
	DB_TRY(db_load_table(ctx, "SELECT id, name FROM locations;", db_reg_parse_and_set_loc));
	DB_TRY(db_load_table(ctx, "SELECT hardware_id, location_id FROM devices;", db_reg_parse_and_set_device));
	return CL_OK;
}

static cl_status_t db_rollback(struct db_context *ctx) {
	if (!ctx->in_transaction) { return CL_OK; }

	DB_TRY(db_exec_sql(ctx->handle, "ROLLBACK;"));
	reg_clear(ctx->reg);
	DB_TRY(db_load_tables_from_db(ctx));

	ctx->in_transaction = false;
	ctx->batch_count = 0;

	return CL_OK;
}
