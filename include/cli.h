#ifndef CLI_H_INCLUDED
#define CLI_H_INCLUDED

#include "db.h"
#include "status.h"

struct cli_args {
	int num;
	const char *location;
};

cl_status_t db_cli_tail(struct db_context *ctx, const struct cli_args *args);
cl_status_t db_cli_print_status(struct db_context *pdb, const struct cli_args *unused);
cl_status_t db_cli_analytics(struct db_context *ctx, const struct cli_args *args);

#endif /* CLI_H_INCLUDED */

