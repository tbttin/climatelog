#include <stdbool.h>
#include <stdlib.h>
#include "db_internal.h"
#include "cli.h"
#include "console_log.h"

struct climate_data {
	double temp;
	double humid;
	time_t timestamp;
	char *location;
	int device_id;
	bool sensor_failed;
};

static void cli_print_data(struct climate_data);

db_status_t db_cli_tail(struct db_context *ctx, const struct cli_args *args) {
	const char *sql = "\
		SELECT c.device_id, l.name, c.temperature, c.humidity, c.timestamp, c.sensor_failed \
		FROM climate_logs c \
		LEFT JOIN devices d ON c.device_id = d.hardware_id \
		LEFT JOIN locations l ON d.location_id = l.id \
		ORDER BY c.timestamp DESC LIMIT ? \
		;";
	struct sqlite3_stmt *stmt;
	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, sql, -1, SQLITE_PREPARE_NORMALIZE, &stmt, NULL));

	sqlite3_bind_int(stmt, 1, args->num);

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

	return DB_OK;
}

db_status_t db_cli_print_status(struct db_context *ctx, const struct cli_args *unused) {
	(void)unused;
	struct sqlite3_stmt *stmt = NULL;
	const char *sql =
		"SELECT COUNT(*),"
		"COALESCE(SUM(sensor_failed), 0)," /* SUM() returns NULL */
		"(SELECT COUNT(*) FROM devices) FROM climate_logs;";

	SQL_TRY(ctx->handle, sqlite3_prepare_v3(ctx->handle, sql, -1, 0, &stmt, NULL));
	db_status_t status = db_check_sqlite_rc(ctx->handle, sqlite3_step(stmt));
	if (status != DB_OK) {
		sqlite3_finalize(stmt);
		return status;
	}

	LOG_INFO("Devices: %d | Records: %d | Failed records: %d", sqlite3_column_int(stmt, 2), sqlite3_column_int(stmt, 0), sqlite3_column_int(stmt, 1));

	sqlite3_finalize(stmt);
	return DB_OK;
}

void cli_print_data(struct climate_data d) {
	char time_buf[32];
	strftime(time_buf, sizeof time_buf, "%Y-%m-%d_%H:%M:%S", localtime(&d.timestamp));
	LOG_INFO("dev_id=%3d, loc=%s, temp=%.1f, humid=%.1f, status=%s, timestamp=%s",
		 d.device_id, d.location ? d.location : "Unknown", d.temp, d.humid, d.sensor_failed ? "Failed" : "Ok", time_buf);
}

