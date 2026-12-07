#include "status.h"

const char *cl_strstt(cl_status_t status) {
	switch (status) {
		case CL_OK:               return "OK";
		case CL_NOT_FOUND:       return "Not found";
		case CL_EXISTS:           return "Item already exists";
		case CL_ERR:              return "Internal error";
		case CL_ERR_INVALID_ARG:  return "Invalid argument";
		case CL_ERR_OUT_OF_RANGE: return "ID out of range";
		case CL_ERR_FULL:         return "Capacity full";
		case CL_ERR_NOMEM:        return "Out of memory";
		case CL_ERR_BUSY:         return "Database busy";
		case CL_ERR_NOT_OPEN:     return "Cannot open database";
		case CL_ERR_PERM:         return "Permission denied";
	}
	return "Unknown error";
}

