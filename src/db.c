#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "db_internal.h"
#include "console_log.h"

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

struct db_migration {
	int from_ver;
	int to_ver;
	const char *sql;
};

static const char MIGRATE_V0_TO_V2_SQL[] =
	"CREATE TABLE locations ("
	"  id   INTEGER PRIMARY KEY,"
	"  name TEXT    NOT NULL UNIQUE CHECK(length(trim(name)) > 0)"
	");"
	"INSERT INTO locations (name)"
	"  SELECT DISTINCT COALESCE(NULLIF(trim(location), ''), 'UNKNOWN')"
	"  FROM devices ORDER BY location;"
	"CREATE TABLE devices_new ("
	"  hardware_id INTEGER PRIMARY KEY CHECK(hardware_id >= 1),"
	"  location_id INTEGER NOT NULL,"
	"  FOREIGN KEY (location_id) REFERENCES locations(id) ON UPDATE CASCADE ON DELETE RESTRICT"
	");"
	"INSERT INTO devices_new (hardware_id, location_id)"
	"  SELECT d.hardware_id, l.id FROM devices d"
	"  JOIN locations l ON COALESCE(NULLIF(trim(d.location), ''), 'UNKNOWN') = l.name;"
	"DROP TABLE devices;"
	"ALTER TABLE devices_new RENAME TO devices;"
	"CREATE TABLE climate_logs_new ("
	"  id            INTEGER PRIMARY KEY,"
	"  device_id     INTEGER NOT NULL,"
	"  temperature   REAL    NOT NULL,"
	"  humidity      REAL    NOT NULL,"
	"  timestamp     INTEGER NOT NULL,"
	"  sensor_failed INTEGER NOT NULL CHECK(sensor_failed IN (0, 1)),"
	"  FOREIGN KEY (device_id) REFERENCES devices(hardware_id) ON UPDATE CASCADE ON DELETE CASCADE"
	");"
	"INSERT INTO climate_logs_new (id, device_id, temperature, humidity, timestamp, sensor_failed)"
	"  SELECT id, device_id, temperature, humidity, timestamp, sensor_status"
	"  FROM climate_logs WHERE device_id IN (SELECT hardware_id FROM devices);"
	"DROP TABLE climate_logs;"
	"ALTER TABLE climate_logs_new RENAME TO climate_logs;"
	"CREATE INDEX idx_logs_dev_ts ON climate_logs (device_id, timestamp);"
	"CREATE INDEX idx_logs_timestamp ON climate_logs (timestamp);";

static const struct db_migration MIGRATIONS[] = {
	{ .from_ver = 0, .to_ver = 2, .sql = MIGRATE_V0_TO_V2_SQL },
	/* Future example:
	 * { .from_ver = 2, .to_ver = 3, .sql = MIGRATE_V2_TO_V3_SQL },
	 */
};

static const char LATEST_SCHEMA_SQL[] =
	"CREATE TABLE locations ("
	"  id   INTEGER PRIMARY KEY,"
	"  name TEXT    NOT NULL UNIQUE CHECK(length(trim(name)) > 0)"
	");"
	"CREATE TABLE devices ("
	"  hardware_id INTEGER PRIMARY KEY CHECK(hardware_id >= 1),"
	"  location_id INTEGER NOT NULL,"
	"  FOREIGN KEY (location_id) REFERENCES locations(id) ON UPDATE CASCADE ON DELETE RESTRICT"
	");"
	"CREATE TABLE climate_logs ("
	"  id            INTEGER PRIMARY KEY,"
	"  device_id     INTEGER NOT NULL,"
	"  temperature   REAL    NOT NULL,"
	"  humidity      REAL    NOT NULL,"
	"  timestamp     INTEGER NOT NULL,"
	"  sensor_failed INTEGER NOT NULL CHECK(sensor_failed IN (0, 1)),"
	"  FOREIGN KEY (device_id) REFERENCES devices(hardware_id) ON UPDATE CASCADE ON DELETE CASCADE"
	");"
	"CREATE INDEX idx_logs_dev_ts ON climate_logs (device_id, timestamp);"
	"CREATE INDEX idx_logs_timestamp ON climate_logs (timestamp);";

typedef cl_status_t (*row_loader_fn)(struct entity_registry *, struct sqlite3_stmt *);
static const int DB_VER = 2;

static int db_clamp_int(int val, int min, int max);
static int db_get_batch_limit();
static int db_get_max_devices();
static int db_get_max_locs();
static cl_status_t db_exec_sql(struct sqlite3 *db, const char *sql);
static cl_status_t db_set_db_version(struct sqlite3 *db, int version);
static cl_status_t db_srr(struct sqlite3 *db, struct sqlite3_stmt *stmt);
static void db_gen_loc_name(reg_id_t id, char *buf, size_t len);
static cl_status_t db_reg_parse_and_set_device(struct entity_registry *reg, struct sqlite3_stmt *stmt);
static cl_status_t db_reg_parse_and_set_loc(struct entity_registry *reg, struct sqlite3_stmt *stmt);

static cl_status_t db_ensure_schema(struct sqlite3 *db);
static cl_status_t db_query_int(struct sqlite3 *db, const char *sql, int *out_val);
static cl_status_t db_apply_migration(struct sqlite3 *db, const struct db_migration *m);
static cl_status_t db_backup_file(struct sqlite3 *src_db, int current_ver);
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
		DB_TRY(db_ensure_schema(ctx->handle));
		return CL_OK;
	}

	DB_TRY(db_exec_sql(ctx->handle, "PRAGMA journal_mode = WAL;"));
	DB_TRY(db_ensure_schema(ctx->handle));

	REG_TRY(reg_create(&ctx->reg, db_get_max_devices(), db_get_max_locs()));
	DB_TRY(db_load_tables_from_db(ctx));

	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, "INSERT INTO locations VALUES (?, ?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->insert_location_stmt, NULL));
	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, "INSERT INTO devices VALUES (?, ?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->insert_device_stmt, NULL));
	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, "INSERT OR IGNORE INTO climate_logs (device_id, temperature, humidity, timestamp, sensor_failed) VALUES (?, ROUND(?, 1), ROUND(?, 1), ?, ?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->insert_log_stmt, NULL));
	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, "DELETE FROM climate_logs WHERE timestamp < unixepoch('now', ?);", -1, SQLITE_PREPARE_PERSISTENT, &ctx->purge_device_stmt, NULL));

	ctx->last_purge_time = time(NULL);

	LOG_INFO("DB file: %s, batch size: %d, retention time: %s, maximum devices: %d, maximum locations: %d", db_file, db_get_batch_limit(), DB_RETENTION_PERIOD, db_get_max_devices(), db_get_max_locs());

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
	sqlite3_finalize(ctx->purge_device_stmt);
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

static cl_status_t db_exec_sql(struct sqlite3 *db, const char *sql) {
	SQL_TRY(db, sqlite3_exec(db, sql, NULL, NULL, NULL));
	return CL_OK;
}

static cl_status_t db_srr(struct sqlite3 *db, struct sqlite3_stmt *stmt) {
	int rc = sqlite3_step(stmt);
	cl_status_t status = db_check_sqlite_rc(db, rc);
	sqlite3_reset(stmt);
	return status;
}

static cl_status_t db_set_db_version(struct sqlite3 *db, int version) {
	char sql[64];
	snprintf(sql, sizeof(sql), "PRAGMA user_version = %d;", version);
	SQL_TRY(db, sqlite3_exec(db, sql, NULL, NULL, NULL));
	return CL_OK;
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
	if (now_t - ctx->last_purge_time > 3600) {
		sqlite3_bind_text(ctx->purge_device_stmt, 1, DB_RETENTION_PERIOD, -1, SQLITE_STATIC);
		DB_TRY(db_srr(ctx->handle, ctx->purge_device_stmt));
		ctx->last_purge_time = now_t;
	} else {
		LOG_DEBUG("Purging? Not yet! (%ld)", now_t - ctx->last_purge_time);
	}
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

static cl_status_t db_check_foreign_keys(struct sqlite3 *db) {
	struct sqlite3_stmt *stmt = NULL;
	DB_TRY(db_prepare_stmt(db, &stmt, "PRAGMA foreign_key_check;"));

	int rc = sqlite3_step(stmt);
	if (rc == SQLITE_ROW) {
		const unsigned char *tbl = sqlite3_column_text(stmt, 0);
		sqlite3_int64 rowid = sqlite3_column_int64(stmt, 1);
		LOG_ERR("Foreign key violation after migration in table '%s' (rowid=%lld)",
		        tbl ? (const char *)tbl : "unknown", (long long)rowid);
		sqlite3_finalize(stmt);
		return CL_ERR;
	}
	sqlite3_finalize(stmt);
	return (rc == SQLITE_DONE) ? CL_OK : db_check_sqlite_rc(db, rc);
}

static cl_status_t db_apply_migration(struct sqlite3 *db, const struct db_migration *m) {
	LOG_INFO("Migrating database schema from v%d to v%d...", m->from_ver, m->to_ver);

	DB_TRY(db_exec_sql(db, "PRAGMA foreign_keys = OFF;"));
	if (db_exec_sql(db, "BEGIN IMMEDIATE TRANSACTION;") != CL_OK) {
		db_exec_sql(db, "PRAGMA foreign_keys = ON;");
		return CL_ERR;
	}

	if (db_exec_sql(db, m->sql) != CL_OK ||
	    db_check_foreign_keys(db) != CL_OK ||
	    db_set_db_version(db, m->to_ver) != CL_OK) {
		db_exec_sql(db, "ROLLBACK;");
		db_exec_sql(db, "PRAGMA foreign_keys = ON;");
		return CL_ERR;
	}

	DB_TRY(db_exec_sql(db, "COMMIT;"));
	DB_TRY(db_exec_sql(db, "PRAGMA foreign_keys = ON;"));
	return CL_OK;
}

static cl_status_t db_query_int(struct sqlite3 *db, const char *sql, int *out_val) {
	struct sqlite3_stmt *stmt = NULL;
	DB_TRY(db_prepare_stmt(db, &stmt, sql));

	int rc = sqlite3_step(stmt);
	if (rc != SQLITE_ROW) {
		sqlite3_finalize(stmt);
		return db_check_sqlite_rc(db, rc);
	}
	*out_val = sqlite3_column_int(stmt, 0);
	sqlite3_finalize(stmt);
	return CL_OK;
}

static cl_status_t db_ensure_schema(struct sqlite3 *db) {
	int ver = 0;
	DB_TRY(db_query_int(db, "PRAGMA user_version;", &ver));

	if (ver > DB_VER) {
		LOG_ERR("Database version (%d) is newer than supported (%d)", ver, DB_VER);
		return CL_ERR;
	}

	if (sqlite3_db_readonly(db, "main") == 1) {
		if (ver != DB_VER) {
			LOG_ERR("Database schema version mismatch (got v%d, expected v%d). Run daemon first.", ver, DB_VER);
			return CL_ERR;
		}
		return CL_OK;
	}

	/* Brand-new database vs legacy unversioned v0 database */
	if (ver == 0) {
		int table_count = 0;
		DB_TRY(db_query_int(db, "SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%';", &table_count));
		if (table_count == 0) {
			LOG_INFO("Initializing fresh database schema v%d", DB_VER);
			DB_TRY(db_exec_sql(db, "BEGIN IMMEDIATE TRANSACTION;"));
			if (db_exec_sql(db, LATEST_SCHEMA_SQL) != CL_OK ||
			    db_set_db_version(db, DB_VER) != CL_OK) {
				db_exec_sql(db, "ROLLBACK;");
				return CL_ERR;
			}
			DB_TRY(db_exec_sql(db, "COMMIT;"));
			DB_TRY(db_exec_sql(db, "PRAGMA foreign_keys = ON;"));
			return CL_OK;
		}
	}

	/* Back up existing database once before running any schema migrations */
	if (ver < DB_VER) {
		DB_TRY(db_backup_file(db, ver));
	}

	/* Walk forward through sequential migrations until ver == DB_VER */
	size_t count = sizeof(MIGRATIONS) / sizeof(MIGRATIONS[0]);
	while (ver < DB_VER) {
		bool stepped = false;
		for (size_t i = 0; i < count; i++) {
			if (MIGRATIONS[i].from_ver == ver) {
				DB_TRY(db_apply_migration(db, &MIGRATIONS[i]));
				ver = MIGRATIONS[i].to_ver;
				stepped = true;
				break;
			}
		}
		if (!stepped) {
			LOG_ERR("No migration path found from v%d to v%d", ver, DB_VER);
			return CL_ERR;
		}
	}

	DB_TRY(db_exec_sql(db, "PRAGMA foreign_keys = ON;"));
	return CL_OK;
}

static cl_status_t db_backup_file(struct sqlite3 *src_db, int current_ver) {
	const char *db_path = sqlite3_db_filename(src_db, "main");
	if (!db_path || db_path[0] == '\0') { return CL_OK; } /* Skip in-memory or temp DBs */

	char bak_path[512];
	int n = snprintf(bak_path, sizeof(bak_path), "%s.v%d.bak", db_path, current_ver);
	if (n < 0 || (size_t)n >= sizeof(bak_path)) {
		LOG_ERR("Backup path too long for '%s'", db_path);
		return CL_ERR_INVALID_ARG;
	}

	struct sqlite3 *dest_db = NULL;
	SQL_TRY(dest_db, sqlite3_open_v2(bak_path, &dest_db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL));

	sqlite3_backup *bak = sqlite3_backup_init(dest_db, "main", src_db, "main");
	if (!bak) {
		cl_status_t err = db_check_sqlite_rc(dest_db, sqlite3_errcode(dest_db));
		sqlite3_close_v2(dest_db);
		return err;
	}

	int rc = sqlite3_backup_step(bak, -1);
	sqlite3_backup_finish(bak);

	if (rc != SQLITE_DONE) {
		cl_status_t err = db_check_sqlite_rc(dest_db, rc);
		sqlite3_close_v2(dest_db);
		return err;
	}

	sqlite3_close_v2(dest_db);
	LOG_INFO("Created pre-migration backup: %s", bak_path);
	return CL_OK;
}

