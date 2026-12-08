#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <assert.h>
#include <sqlite3.h>
#include "db.h"
#include "cli.h"
#include "config.h"

bool verbose = false;

static void cleanup_db_files(const char *path) {
	char buf[256];
	unlink(path);
	snprintf(buf, sizeof(buf), "%s-wal", path);
	unlink(buf);
	snprintf(buf, sizeof(buf), "%s-shm", path);
	unlink(buf);
	snprintf(buf, sizeof(buf), "%s.v0.bak", path);
	unlink(buf);
	snprintf(buf, sizeof(buf), "%s.v2.bak", path);
	unlink(buf);
}

static void setup_test_db(const char *path) {
	cleanup_db_files(path);
	assert(setenv("CLIMATELOG_DB_FILE", path, 1) == 0);
}

static void exec_raw_sql(const char *path, const char *sql) {
	sqlite3 *raw = NULL;
	assert(sqlite3_open(path, &raw) == SQLITE_OK);
	char *err = NULL;
	int rc = sqlite3_exec(raw, sql, NULL, NULL, &err);
	if (rc != SQLITE_OK) {
		fprintf(stderr, "Raw SQL failed: %s\n", err ? err : "unknown");
		sqlite3_free(err);
		assert(rc == SQLITE_OK);
	}
	sqlite3_close(raw);
}

static int query_raw_int(const char *path, const char *sql) {
	sqlite3 *raw = NULL;
	assert(sqlite3_open_v2(path, &raw, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK);
	sqlite3_stmt *stmt = NULL;
	assert(sqlite3_prepare_v2(raw, sql, -1, &stmt, NULL) == SQLITE_OK);
	assert(sqlite3_step(stmt) == SQLITE_ROW);
	int val = sqlite3_column_int(stmt, 0);
	sqlite3_finalize(stmt);
	sqlite3_close(raw);
	return val;
}

static void test_fresh_init_and_cli_guards(void) {
	const char *path = "/tmp/test_climatelog_fresh.db";
	setup_test_db(path);

	struct db_context *ctx = NULL;

	/* 1. CLI mode must fail when DB does not exist */
	assert(db_init(&ctx, DB_MODE_CLI) == CL_NOT_FOUND);
	db_close(ctx);
	ctx = NULL;

	/* 2. Daemon mode initializes fresh v2 schema */
	assert(db_init(&ctx, DB_MODE_DAEMON) == CL_OK);
	db_close(ctx);
	ctx = NULL;

	assert(query_raw_int(path, "PRAGMA user_version;") == 3);
	assert(query_raw_int(path,
		"SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name IN ('locations','devices','climate_logs','climate_hourly');") == 4);

	/* 3. CLI mode succeeds on initialized v2 DB */
	assert(db_init(&ctx, DB_MODE_CLI) == CL_OK);
	assert(db_cli_print_status(ctx, NULL) == CL_OK);
	db_close(ctx);

	cleanup_db_files(path);
}

static void test_schema_version_guards(void) {
	const char *path = "/tmp/test_climatelog_ver.db";
	setup_test_db(path);

	/* Future version (v99) must be rejected in both modes */
	exec_raw_sql(path, "PRAGMA user_version = 99;");

	struct db_context *ctx = NULL;
	assert(db_init(&ctx, DB_MODE_CLI) == CL_ERR);
	db_close(ctx);
	ctx = NULL;

	assert(db_init(&ctx, DB_MODE_DAEMON) == CL_ERR);
	db_close(ctx);
	ctx = NULL;

	/* Unversioned v0 DB must be rejected in read-only CLI mode */
	exec_raw_sql(path, "PRAGMA user_version = 0;");
	assert(db_init(&ctx, DB_MODE_CLI) == CL_ERR);
	db_close(ctx);

	cleanup_db_files(path);
}

static void test_v0_to_v2_migration(void) {
	const char *path = "/tmp/test_climatelog_migrate.db";
	setup_test_db(path);

	/* Seed legacy v0 flat schema with whitespace, empty locations, and an orphaned log */
	const char *v0_seed =
		"PRAGMA user_version = 0;"
		"CREATE TABLE devices (hardware_id INTEGER PRIMARY KEY, location TEXT);"
		"CREATE TABLE climate_logs ("
		"  id INTEGER PRIMARY KEY, device_id INTEGER, temperature REAL,"
		"  humidity REAL, timestamp INTEGER, sensor_status INTEGER"
		");"
		"INSERT INTO devices VALUES (1, '  LAB_A  ');"
		"INSERT INTO devices VALUES (2, 'LAB_A');"
		"INSERT INTO devices VALUES (3, '   ');"
		"INSERT INTO climate_logs VALUES (10, 1, 22.5, 55.0, 1700000001, 0);"
		"INSERT INTO climate_logs VALUES (11, 2, 23.0, 56.0, 1700000002, 1);"
		"INSERT INTO climate_logs VALUES (12, 3, 21.0, 60.0, 1700000003, 0);"
		"INSERT INTO climate_logs VALUES (13, 999, 99.9, 99.9, 1700000004, 1);";
	exec_raw_sql(path, v0_seed);

	struct db_context *ctx = NULL;
	assert(db_init(&ctx, DB_MODE_DAEMON) == CL_OK);

	/* Verify version bumped, locations deduplicated ('LAB_A' + 'UNKNOWN'), and orphan log dropped */
	assert(query_raw_int(path, "PRAGMA user_version;") == 3);
	assert(query_raw_int(path, "SELECT COUNT(*) FROM locations;") == 2);
	assert(query_raw_int(path, "SELECT COUNT(*) FROM devices;") == 3);
	assert(query_raw_int(path, "SELECT COUNT(*) FROM climate_logs;") == 3);
	assert(query_raw_int(path, "SELECT COUNT(*) FROM pragma_foreign_key_check;") == 0);

	/* Verify pre-migration backup snapshot was created at v0 with all 4 original logs */
	assert(query_raw_int("/tmp/test_climatelog_migrate.db.v0.bak", "PRAGMA user_version;") == 0);
	assert(query_raw_int("/tmp/test_climatelog_migrate.db.v0.bak", "SELECT COUNT(*) FROM climate_logs;") == 4);

	/* Verify CLI read queries work seamlessly on migrated DB */
	struct cli_args args = { .num = 5 };
	assert(db_cli_print_status(ctx, NULL) == CL_OK);
	assert(db_cli_tail(ctx, &args) == CL_OK);

	db_close(ctx);
	cleanup_db_files(path);
}

static void test_v2_to_v3_migration(void) {
	const char *path = "/tmp/test_climatelog_v2_v3.db";
	setup_test_db(path);

	const char *v2_seed =
		"PRAGMA user_version = 2;"
		"CREATE TABLE locations (id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE CHECK(length(trim(name)) > 0));"
		"CREATE TABLE devices (hardware_id INTEGER PRIMARY KEY CHECK(hardware_id >= 1), location_id INTEGER NOT NULL,"
		"  FOREIGN KEY (location_id) REFERENCES locations(id) ON UPDATE CASCADE ON DELETE RESTRICT);"
		"CREATE TABLE climate_logs (id INTEGER PRIMARY KEY, device_id INTEGER NOT NULL, temperature REAL NOT NULL,"
		"  humidity REAL NOT NULL, timestamp INTEGER NOT NULL, sensor_failed INTEGER NOT NULL CHECK(sensor_failed IN (0, 1)),"
		"  FOREIGN KEY (device_id) REFERENCES devices(hardware_id) ON UPDATE CASCADE ON DELETE CASCADE);"
		"CREATE INDEX idx_logs_dev_ts ON climate_logs (device_id, timestamp);"
		"CREATE INDEX idx_logs_timestamp ON climate_logs (timestamp);"
		"INSERT INTO locations VALUES (1, 'FLOOR_1_LAB_ROOM_A');"
		"INSERT INTO devices VALUES (10, 1);"
		"INSERT INTO climate_logs VALUES (1, 10, 22.4, 54.0, 1700000100, 0);";
	exec_raw_sql(path, v2_seed);

	struct db_context *ctx = NULL;
	assert(db_init(&ctx, DB_MODE_DAEMON) == CL_OK);

	assert(query_raw_int(path, "PRAGMA user_version;") == 3);
	assert(query_raw_int(path, "SELECT COUNT(*) FROM locations WHERE name = 'floor_1_lab_room_a';") == 1);
	assert(query_raw_int(path, "SELECT COUNT(*) FROM climate_logs;") == 1);
	assert(query_raw_int(path, "SELECT COUNT(*) FROM pragma_foreign_key_check;") == 0);
	assert(query_raw_int(path, "SELECT COUNT(*) FROM sqlite_master WHERE type='index' AND name = 'idx_logs_dev_ts';") == 0);
	assert(query_raw_int(path, "SELECT COUNT(*) FROM sqlite_master WHERE type='index' AND name = 'idx_logs_dev_ts_cover';") == 1);
	assert(query_raw_int("/tmp/test_climatelog_v2_v3.db.v2.bak", "PRAGMA user_version;") == 2);

	db_close(ctx);
	cleanup_db_files(path);
}

static void test_batch_isolation_flush_and_oob_skip(void) {
	const char *path = "/tmp/test_climatelog_batch.db";
	setup_test_db(path);

	struct db_context *daemon_ctx = NULL;
	assert(db_init(&daemon_ctx, DB_MODE_DAEMON) == CL_OK);

	time_t now = time(NULL);

	/* Ingest 3 valid logs (under DB_BATCH_LIMIT) */
	for (int i = 1; i != 4; i++) {
		struct climate_log log = {
			.device_id = i,
			.temp = 24.5,
			.humid = 60.0,
			.timestamp = now + i,
			.sensor_failed = false,
		};
		assert(db_ingest_log(daemon_ctx, &log) == CL_OK);
	}

	/* Ingest out-of-range device ID: must warn and return CL_OK without breaking batch */
	struct climate_log oob_log = {
		.device_id = DB_DEVICE_ID_MAX + 50,
		.temp = 25.0,
		.humid = 50.0,
		.timestamp = now + 10,
		.sensor_failed = false,
	};
	assert(db_ingest_log(daemon_ctx, &oob_log) == CL_OK);

	/* Before flush: separate reader sees 0 uncommitted rows */
	assert(query_raw_int(path, "SELECT COUNT(*) FROM climate_logs;") == 0);

	/* Flush commits the 3 valid rows to disk */
	assert(db_flush(daemon_ctx) == CL_OK);
	assert(query_raw_int(path, "SELECT COUNT(*) FROM climate_logs;") == 3);
	assert(query_raw_int(path, "SELECT COUNT(*) FROM devices;") == 3);

	/* Reopen a fresh daemon context on the same DB to verify cache hydration from disk */
	db_close(daemon_ctx);
	daemon_ctx = NULL;

	assert(db_init(&daemon_ctx, DB_MODE_DAEMON) == CL_OK);
	struct climate_log repeat_log = {
		.device_id = 1,
		.temp = 26.2,
		.humid = 58.1,
		.timestamp = now + 20,
		.sensor_failed = true,
	};
	assert(db_ingest_log(daemon_ctx, &repeat_log) == CL_OK);
	db_close(daemon_ctx); /* db_close calls db_flush automatically */

	assert(query_raw_int(path, "SELECT COUNT(*) FROM climate_logs;") == 4);
	assert(query_raw_int(path, "SELECT COUNT(*) FROM devices;") == 3);

	cleanup_db_files(path);
}

static void test_retention_purge(void) {
	const char *path = "/tmp/test_climatelog_retention.db";
	setup_test_db(path);

	struct db_context *ctx = NULL;
	assert(db_init(&ctx, DB_MODE_DAEMON) == CL_OK);

	time_t now = time(NULL);
	/* Snap to the start of an hour 45 days ago so both old logs land in the exact same hour_ts bucket */
	time_t old_hour = ((now - (45 * 86400)) / 3600) * 3600;

	/* 1st log: 45 days old valid reading */
	struct climate_log old_valid = {
		.device_id = 1,
		.temp = 20.0,
		.humid = 50.0,
		.timestamp = old_hour + 10,
		.sensor_failed = false,
	};
	assert(db_ingest_log(ctx, &old_valid) == CL_OK);

	/* 2nd log: 45 days old sensor fault (must increment fault_cnt without skewing averages) */
	struct climate_log old_fault = {
		.device_id = 1,
		.temp = 99.0,
		.humid = 99.0,
		.timestamp = old_hour + 20,
		.sensor_failed = true,
	};
	assert(db_ingest_log(ctx, &old_fault) == CL_OK);

	/* Fill remaining slots up to DB_BATCH_LIMIT with current timestamps to trigger flush + purge */
	for (int i = 2; i != DB_BATCH_LIMIT; i++) {
		struct climate_log fresh_log = {
			.device_id = 1,
			.temp = 22.0,
			.humid = 55.0,
			.timestamp = now + i,
			.sensor_failed = false,
		};
		assert(db_ingest_log(ctx, &fresh_log) == CL_OK);
	}

	db_close(ctx);

	/* Only the (DB_BATCH_LIMIT - 2) fresh logs should remain in climate_logs */
	assert(query_raw_int(path, "SELECT COUNT(*) FROM climate_logs;") == DB_BATCH_LIMIT - 2);

	/* Both 45-day-old logs must be rolled up into 1 hourly bucket with fault excluded from averages */
	assert(query_raw_int(path, "SELECT COUNT(*) FROM climate_hourly;") == 1);
	assert(query_raw_int(path, "SELECT sample_cnt FROM climate_hourly;") == 2);
	assert(query_raw_int(path, "SELECT fault_cnt FROM climate_hourly;") == 1);
	assert(query_raw_int(path, "SELECT CAST(avg_temp * 10 AS INT) FROM climate_hourly;") == 200);
	assert(query_raw_int(path, "SELECT CAST(avg_humid * 10 AS INT) FROM climate_hourly;") == 500);

	cleanup_db_files(path);
}

int main(void) {
	test_fresh_init_and_cli_guards();
	test_schema_version_guards();
	test_v0_to_v2_migration();
	test_v2_to_v3_migration();
	test_batch_isolation_flush_and_oob_skip();
	test_retention_purge();

	printf("All database unit tests passed!\n");
	return 0;
}

