#include <stdio.h>
#include "db_internal.h"
#include "console_log.h"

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


static const char MIGRATE_V2_TO_V3_SQL[] =
	"CREATE TABLE locations_new ("
	"  id   INTEGER PRIMARY KEY,"
	"  name TEXT    NOT NULL UNIQUE COLLATE NOCASE CHECK(length(trim(name)) > 0)"
	") STRICT;"
	"INSERT INTO locations_new (id, name) SELECT id, name FROM locations;"
	"CREATE TABLE devices_new ("
	"  hardware_id INTEGER PRIMARY KEY CHECK(hardware_id >= 1),"
	"  location_id INTEGER NOT NULL,"
	"  FOREIGN KEY (location_id) REFERENCES locations_new(id) ON UPDATE CASCADE ON DELETE RESTRICT"
	") STRICT;"
	"INSERT INTO devices_new (hardware_id, location_id) SELECT hardware_id, location_id FROM devices;"
	"DROP TABLE devices;"
	"DROP TABLE locations;"
	"ALTER TABLE locations_new RENAME TO locations;"
	"ALTER TABLE devices_new RENAME TO devices;"
	"CREATE INDEX idx_devices_location ON devices (location_id);"
	"DROP INDEX IF EXISTS idx_logs_dev_ts;"
	"DROP INDEX IF EXISTS idx_logs_timestamp;"
	"CREATE INDEX idx_logs_dev_ts_cover ON climate_logs (device_id, timestamp, sensor_failed, temperature, humidity);"
	"CREATE INDEX idx_logs_timestamp ON climate_logs (timestamp, sensor_failed);"
	"CREATE TABLE climate_hourly ("
	"  device_id  INTEGER NOT NULL,"
	"  hour_ts    INTEGER NOT NULL,"
	"  min_temp   REAL,"
	"  max_temp   REAL,"
	"  avg_temp   REAL,"
	"  min_humid  REAL,"
	"  max_humid  REAL,"
	"  avg_humid  REAL,"
	"  sample_cnt INTEGER NOT NULL CHECK(sample_cnt >= 1),"
	"  fault_cnt  INTEGER NOT NULL CHECK(fault_cnt >= 0),"
	"  PRIMARY KEY (device_id, hour_ts),"
	"  FOREIGN KEY (device_id) REFERENCES devices(hardware_id) ON UPDATE CASCADE ON DELETE CASCADE"
	") STRICT, WITHOUT ROWID;"
	"CREATE TABLE device_stats ("
	"  device_id  INTEGER PRIMARY KEY,"
	"  sample_cnt INTEGER NOT NULL DEFAULT 0,"
	"  temp_mean  REAL    NOT NULL DEFAULT 0.0,"
	"  temp_m2    REAL    NOT NULL DEFAULT 0.0,"
	"  humid_mean REAL    NOT NULL DEFAULT 0.0,"
	"  humid_m2   REAL    NOT NULL DEFAULT 0.0,"
	"  updated_at INTEGER NOT NULL,"
	"  FOREIGN KEY (device_id) REFERENCES devices(hardware_id) ON UPDATE CASCADE ON DELETE CASCADE"
	") STRICT;";

static const struct db_migration MIGRATIONS[] = {
	{ .from_ver = 0, .to_ver = 2, .sql = MIGRATE_V0_TO_V2_SQL },
	{ .from_ver = 2, .to_ver = 3, .sql = MIGRATE_V2_TO_V3_SQL },
};

static const char LATEST_SCHEMA_SQL[] =
	"CREATE TABLE locations ("
	"  id   INTEGER PRIMARY KEY,"
	"  name TEXT    NOT NULL UNIQUE COLLATE NOCASE CHECK(length(trim(name)) > 0)"
	") STRICT;"
	"CREATE TABLE devices ("
	"  hardware_id INTEGER PRIMARY KEY CHECK(hardware_id >= 1),"
	"  location_id INTEGER NOT NULL,"
	"  FOREIGN KEY (location_id) REFERENCES locations(id) ON UPDATE CASCADE ON DELETE RESTRICT"
	") STRICT;"
	"CREATE INDEX idx_devices_location ON devices (location_id);"
	"CREATE TABLE climate_logs ("
	"  id            INTEGER PRIMARY KEY,"
	"  device_id     INTEGER NOT NULL,"
	"  temperature   REAL    NOT NULL,"
	"  humidity      REAL    NOT NULL,"
	"  timestamp     INTEGER NOT NULL,"
	"  sensor_failed INTEGER NOT NULL CHECK(sensor_failed IN (0, 1)),"
	"  FOREIGN KEY (device_id) REFERENCES devices(hardware_id) ON UPDATE CASCADE ON DELETE CASCADE"
	") STRICT;"
	"CREATE INDEX idx_logs_dev_ts_cover ON climate_logs (device_id, timestamp, sensor_failed, temperature, humidity);"
	"CREATE INDEX idx_logs_timestamp ON climate_logs (timestamp, sensor_failed);"
	"CREATE TABLE climate_hourly ("
	"  device_id  INTEGER NOT NULL,"
	"  hour_ts    INTEGER NOT NULL,"
	"  min_temp   REAL,"
	"  max_temp   REAL,"
	"  avg_temp   REAL,"
	"  min_humid  REAL,"
	"  max_humid  REAL,"
	"  avg_humid  REAL,"
	"  sample_cnt INTEGER NOT NULL CHECK(sample_cnt >= 1),"
	"  fault_cnt  INTEGER NOT NULL CHECK(fault_cnt >= 0),"
	"  PRIMARY KEY (device_id, hour_ts),"
	"  FOREIGN KEY (device_id) REFERENCES devices(hardware_id) ON UPDATE CASCADE ON DELETE CASCADE"
	") STRICT, WITHOUT ROWID;"
	"CREATE TABLE device_stats ("
	"  device_id  INTEGER PRIMARY KEY,"
	"  sample_cnt INTEGER NOT NULL DEFAULT 0,"
	"  temp_mean  REAL    NOT NULL DEFAULT 0.0,"
	"  temp_m2    REAL    NOT NULL DEFAULT 0.0,"
	"  humid_mean REAL    NOT NULL DEFAULT 0.0,"
	"  humid_m2   REAL    NOT NULL DEFAULT 0.0,"
	"  updated_at INTEGER NOT NULL,"
	"  FOREIGN KEY (device_id) REFERENCES devices(hardware_id) ON UPDATE CASCADE ON DELETE CASCADE"
	") STRICT;";

static const int DB_VER = 3;

static cl_status_t db_set_db_version(struct sqlite3 *db, int version);
static cl_status_t db_check_foreign_keys(struct sqlite3 *db);
static cl_status_t db_query_int(struct sqlite3 *db, const char *sql, int *out_val);
static cl_status_t db_apply_migration(struct sqlite3 *db, const struct db_migration *m);
static cl_status_t db_backup_file(struct sqlite3 *src_db, int current_ver);

cl_status_t db_ensure_schema(struct sqlite3 *db) {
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

static cl_status_t db_set_db_version(struct sqlite3 *db, int version) {
	char sql[64];
	snprintf(sql, sizeof(sql), "PRAGMA user_version = %d;", version);
	SQL_TRY(db, sqlite3_exec(db, sql, NULL, NULL, NULL));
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

