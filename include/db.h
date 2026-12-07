#ifndef DB_H_INCLUDED
#define DB_H_INCLUDED

#include "sensor.h"
#include "status.h"

typedef enum db_mode {
	DB_MODE_CLI = 0,
	DB_MODE_DAEMON,
} db_mode_t;

struct db_context;

cl_status_t db_init(struct db_context **out_ctx, db_mode_t mode);
cl_status_t db_flush(struct db_context *ctx);
cl_status_t db_ingest_log(struct db_context *ctx, const struct climate_log *log);
void db_close(struct db_context *ctx);

#endif /* DB_H_INCLUDED */
