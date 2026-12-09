#include <stdbool.h>
#include <stdlib.h>
#include "cli.h"
#include "db_internal.h"

struct climate_data {
	double temp;
	double humid;
	time_t timestamp;
	char *location;
	int device_id;
	bool sensor_failed;
};

static void cli_print_data(struct climate_data);

cl_status_t db_cli_tail(struct db_context *ctx, const struct cli_args *args) {
	const char *sql = args->location
		? "SELECT c.device_id, l.name, c.temperature, c.humidity, c.timestamp, c.sensor_failed "
		  "FROM climate_logs c "
		  "JOIN devices d ON c.device_id = d.hardware_id "
		  "JOIN locations l ON d.location_id = l.id "
		  "WHERE l.name = ?1 "
		  "ORDER BY c.timestamp DESC LIMIT ?2;"
		: "SELECT c.device_id, l.name, c.temperature, c.humidity, c.timestamp, c.sensor_failed "
		  "FROM climate_logs c "
		  "LEFT JOIN devices d ON c.device_id = d.hardware_id "
		  "LEFT JOIN locations l ON d.location_id = l.id "
		  "ORDER BY c.timestamp DESC LIMIT ?1;";

	struct sqlite3_stmt *stmt = NULL;
	DB_TRY(db_prepare_stmt(ctx->handle, &stmt, sql));

	if (args->location) {
		sqlite3_bind_text(stmt, 1, args->location, -1, SQLITE_STATIC);
		sqlite3_bind_int(stmt, 2, args->num);
	} else {
		sqlite3_bind_int(stmt, 1, args->num);
	}

	int rc;
	while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
		struct climate_data d = {
			.device_id = sqlite3_column_int(stmt, 0),
			.location = (char *)sqlite3_column_text(stmt, 1),
			.temp = sqlite3_column_double(stmt, 2),
			.humid = sqlite3_column_double(stmt, 3),
			.timestamp = sqlite3_column_int64(stmt, 4),
			.sensor_failed = sqlite3_column_int(stmt, 5),
		};
		cli_print_data(d);
	}

	sqlite3_finalize(stmt);
	if (rc != SQLITE_DONE) { return db_check_sqlite_rc(ctx->handle, rc); }
	return CL_OK;
}

cl_status_t db_cli_analytics(struct db_context *ctx, const struct cli_args *args) {
	const char *sql =
		"SELECT l.name, COUNT(DISTINCT d.hardware_id), "
		"  COUNT(CASE WHEN c.sensor_failed = 0 THEN 1 END), "
		"  COALESCE(SUM(c.sensor_failed), 0), "
		"  MIN(CASE WHEN c.sensor_failed = 0 THEN c.temperature END), "
		"  AVG(CASE WHEN c.sensor_failed = 0 THEN c.temperature END), "
		"  MAX(CASE WHEN c.sensor_failed = 0 THEN c.temperature END), "
		"  MIN(CASE WHEN c.sensor_failed = 0 THEN c.humidity END), "
		"  AVG(CASE WHEN c.sensor_failed = 0 THEN c.humidity END), "
		"  MAX(CASE WHEN c.sensor_failed = 0 THEN c.humidity END) "
		"FROM locations l "
		"JOIN devices d ON d.location_id = l.id "
		"LEFT JOIN climate_logs c ON c.device_id = d.hardware_id "
		"WHERE (?1 IS NULL OR l.name = ?1) "
		"GROUP BY l.id, l.name "
		"ORDER BY l.name ASC;";

	struct sqlite3_stmt *stmt = NULL;
	DB_TRY(db_prepare_stmt(ctx->handle, &stmt, sql));

	if (args->location) {
		sqlite3_bind_text(stmt, 1, args->location, -1, SQLITE_STATIC);
	} else {
		sqlite3_bind_null(stmt, 1);
	}

	int rc;
	int rows = 0;
	while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
		rows++;
		const char *loc = (const char *)sqlite3_column_text(stmt, 0);
		int devs = sqlite3_column_int(stmt, 1);
		int valid = sqlite3_column_int(stmt, 2);
		int faults = sqlite3_column_int(stmt, 3);

		if (valid == 0) {
			LOG_INFO("loc=%-26s | devs=%2d | samples=0 | faults=%d | no valid telemetry", loc, devs, faults);
			continue;
		}

		double min_t = sqlite3_column_double(stmt, 4);
		double avg_t = sqlite3_column_double(stmt, 5);
		double max_t = sqlite3_column_double(stmt, 6);
		double min_h = sqlite3_column_double(stmt, 7);
		double avg_h = sqlite3_column_double(stmt, 8);
		double max_h = sqlite3_column_double(stmt, 9);

		LOG_INFO("loc=%-26s | devs=%2d | samples=%5d | faults=%2d | temp=%.1f/%.1f/%.1fC | humid=%.1f/%.1f/%.1f%%",
		         loc, devs, valid, faults, min_t, avg_t, max_t, min_h, avg_h, max_h);
	}

	sqlite3_finalize(stmt);
	if (rc != SQLITE_DONE) { return db_check_sqlite_rc(ctx->handle, rc); }
	if (args->location && rows == 0) {
		LOG_WARN("No matching location found for '%s'", args->location);
		return CL_NOT_FOUND;
	}
	return CL_OK;
}

cl_status_t db_cli_print_status(struct db_context *ctx, const struct cli_args *unused) {
	(void)unused;
	struct sqlite3_stmt *stmt = NULL;
	const char *sql =
		"SELECT COUNT(*),"
		"COALESCE(SUM(sensor_failed), 0)," /* SUM() returns NULL */
		"(SELECT COUNT(*) FROM devices),"
		"(SELECT COUNT(*) FROM locations)"
		"FROM climate_logs;";
	DB_TRY(db_prepare_stmt(ctx->handle, &stmt, sql));

	int rc = sqlite3_step(stmt);
	if (rc != SQLITE_ROW) { return db_check_sqlite_rc(ctx->handle, rc); }

	int record = sqlite3_column_int(stmt, 0);
	int failed_record = sqlite3_column_int(stmt, 1);
	int device = sqlite3_column_int(stmt, 2);
	int location = sqlite3_column_int(stmt, 3);
	LOG_INFO("Records: %d | Failed records: %d | Devices: %d | Locations: %d", record, failed_record, device, location);

	sqlite3_finalize(stmt);
	return CL_OK;
}

static void cli_print_data(struct climate_data d) {
	char time_buf[32] = "Invalid time";
	struct tm now = { 0 };
	if (localtime_r(&d.timestamp, &now) != NULL) {
		strftime(time_buf, sizeof(time_buf), "%Y-%m-%d_%H:%M:%S", &now);
	}
	LOG_INFO("dev_id=%3d, loc=%s, temp=%.1f, humid=%.1f, status=%s, timestamp=%s",
		 d.device_id, d.location ? d.location : "Unknown", d.temp, d.humid, d.sensor_failed ? "Failed" : "Ok", time_buf);
}

