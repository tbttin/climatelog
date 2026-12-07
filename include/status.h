#ifndef STATUS_H_INCLUDED
#define STATUS_H_INCLUDED

typedef enum cl_status {
	/* Normal control-flow states */
	CL_OK = 0,
	CL_NOT_FOUND,
	CL_EXISTS,

	/* Argument & capacity errors */
	CL_ERR,
	CL_ERR_INVALID_ARG,   /* NULL pointer, ID == 0, empty/overlong string, bad CLI arg */
	CL_ERR_OUT_OF_RANGE,  /* ID exceeds configured max ceiling */
	CL_ERR_FULL,          /* Internal pool or buffer capacity reached */
	CL_ERR_NOMEM,         /* Allocation failure */

	/* Storage & OS errors */
	CL_ERR_BUSY,          /* Database locked or busy */
	CL_ERR_NOT_OPEN,      /* Missing database file or cannot open */
	CL_ERR_PERM,          /* Read-only or permission denied */
} cl_status_t;

const char *cl_strstt(cl_status_t status);

#endif /* STATUS_H_INCLUDED */

