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

cl_status_t db_cli_tail(struct db_context *ctx, const struct cli_args *args) {
	const char *sql = "\
		SELECT c.device_id, l.name, c.temperature, c.humidity, c.timestamp, c.sensor_failed \
		FROM climate_logs c \
		LEFT JOIN devices d ON c.device_id = d.hardware_id \
		LEFT JOIN locations l ON d.location_id = l.id \
		ORDER BY c.timestamp DESC LIMIT ? \
		;";
	struct sqlite3_stmt *stmt = NULL;
	DB_TRY(db_prepare_stmt(ctx->handle, &stmt, sql));

	int rc;
	sqlite3_bind_int(stmt, 1, args->num);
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

void cli_print_data(struct climate_data d) {
	char time_buf[32] = "Invalid time";
	struct tm now = { 0 };
	if (localtime_r(&d.timestamp, &now) != NULL) {
		strftime(time_buf, sizeof(time_buf), "%Y-%m-%d_%H:%M:%S", &now);
	}
	LOG_INFO("dev_id=%3d, loc=%s, temp=%.1f, humid=%.1f, status=%s, timestamp=%s",
		 d.device_id, d.location ? d.location : "Unknown", d.temp, d.humid, d.sensor_failed ? "Failed" : "Ok", time_buf);
}

