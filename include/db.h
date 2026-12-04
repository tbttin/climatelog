#ifndef DB_H_INCLUDED
#define DB_H_INCLUDED

#include "sensor.h"

typedef enum db_mode {
	DB_MODE_CLI = 0,
	DB_MODE_DAEMON,
} db_mode_t;

typedef enum db_status {
	DB_OK = 0,
	DB_ID_ALREADY_EXISTS,
	DB_ID_NOT_FOUND,

	DB_ERR,
	DB_ERR_NOMEM,
	DB_ERR_OUT_OF_RANGE,
	DB_ERR_INVALID_ID,
	DB_ERR_INVALID_ARGS,
	DB_ERR_INVALID_STR,
	DB_ERR_BUF_TOO_SMALL,
	DB_ERR_POOL_FULL,
	DB_ERR_NULL_PTR,
	DB_ERR_BUSY,
	DB_ERR_FILE_NOT_FOUND,
	DB_ERR_PERM,
} db_status_t;

struct db_context;

db_status_t db_init(struct db_context **out_ctx, db_mode_t mode);
db_status_t db_flush(struct db_context *ctx);
db_status_t db_ingest_log(struct db_context *ctx, const struct climate_log *log);
const char *db_strstt(db_status_t s);
void db_close(struct db_context *ctx);

#endif /* DB_H_INCLUDED */
