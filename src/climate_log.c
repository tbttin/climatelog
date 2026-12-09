#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include "db.h"
#include "cli.h"
#include "console_log.h"

#define MAX_CLI_JOBS 3

bool verbose = false;
static volatile sig_atomic_t keep_running = 1;

struct cli_job {
	cl_status_t (*handler)(struct db_context *, const struct cli_args *);
	struct cli_args args;
};

static void handle_signal(int sig) { (void)sig; keep_running = 0; }
static void setup_signals(void);
static cl_status_t parse_positive_int(const char *str, int *num);
static cl_status_t parse_cli(int argc, char *argv[], struct cli_job jobs[static MAX_CLI_JOBS + 1]);
static cl_status_t run_cli(int argc, char *argv[], db_mode_t *mode);
static cl_status_t handle_daemon(void);

static void setup_signals(void) {
	struct sigaction sa = { .sa_handler = handle_signal };
	if (sigaction(SIGINT, &sa, NULL) < 0 || sigaction(SIGTERM, &sa, NULL) < 0) {
		LOG_ERR("Can NOT register system signal handler");
		exit(EXIT_FAILURE);
	}
}

static cl_status_t parse_positive_int(const char *str, int *num) {
	long l_num;
	char *endptr = NULL;
	errno = 0;

	l_num = strtol(str, &endptr, 10);
	if (*endptr != '\0' || endptr == str || l_num < 1 || l_num > INT_MAX || errno) { return CL_ERR_INVALID_ARG; }

	*num = (int)l_num;
	return CL_OK;
}

static cl_status_t parse_cli(int argc, char *argv[], struct cli_job jobs[static MAX_CLI_JOBS + 1]) {
	int job_count = 0;
	int opt;
	uint32_t seen_opts_m = 0;
	const char *location_filter = NULL;

	while ((opt = getopt(argc, argv, "vast:l:h")) != -1) {
		if (opt >= 'a' && opt <= 'z') {
			uint32_t opt_bit = 1U << (opt - 'a');
			if (seen_opts_m & opt_bit) {
				LOG_ERR("Duplicate option: \"-%c\"", opt);
				return CL_ERR_INVALID_ARG;
			}
			seen_opts_m |= opt_bit;
		}

		switch (opt) {
			case 's':
				jobs[job_count++].handler = db_cli_print_status;
				break;
			case 'a':
				jobs[job_count++].handler = db_cli_analytics;
				break;
			case 't': {
				int num;
				cl_status_t status;

				if ((status = parse_positive_int(optarg, &num)) != CL_OK) {
					LOG_ERR("Option -t has an invalid argument \"%s\". It must be a positive number", optarg);
					return status;
				}

				jobs[job_count++] = (struct cli_job){ .handler = db_cli_tail, .args = { .num = num } };
				break;
			}
			case 'l':
				if (!optarg || optarg[0] == '\0') {
					LOG_ERR("Option -l requires a non-empty location name");
					return CL_ERR_INVALID_ARG;
				}
				location_filter = optarg;
				break;
			case 'v':
				verbose = true;
				break;
			case 'h':
			default:
				LOG_ERR("Usage: %s [-s] [-a] [-t <num>] [-l <location>] [-v] [-h]\n"
					"-s              Print short status\n"
					"-a              Print per-location MIN/AVG/MAX analytics\n"
					"-t <num>        Print last <num> recent records\n"
					"-l <location>   Filter -t or -a output by location name\n"
					"-v              Print verbose debug output\n"
					"-h              Print usage",
					argv[0]);
				return CL_ERR_INVALID_ARG;
		}
	}

	if (optind < argc) {
		LOG_ERR("Unexpected argument: \"%s\"", argv[optind]);
		return CL_ERR_INVALID_ARG;
	}

	if (location_filter && job_count == 0) {
		LOG_ERR("Option -l must be combined with -t or -a");
		return CL_ERR_INVALID_ARG;
	}

	for (int i = 0; i < job_count; i++) {
		jobs[i].args.location = location_filter;
	}

	return CL_OK;
}

static cl_status_t run_cli(int argc, char *argv[], db_mode_t *mode) {
	struct cli_job jobs[MAX_CLI_JOBS + 1] = { 0 };

	cl_status_t status = parse_cli(argc, argv, jobs);
	if (status != CL_OK) { return status; }

	if (jobs[0].handler != NULL) {
		*mode = DB_MODE_CLI;
		struct db_context *pdb = NULL;
		if ((status = db_init(&pdb, *mode)) != CL_OK) {
			LOG_ERR("Error: %s. Failed to init database mode %d", cl_strstt(status), *mode);
			db_close(pdb);
			return status;
		}

		for (int i = 0; jobs[i].handler != NULL; i++) {
			if ((status = jobs[i].handler(pdb, &jobs[i].args)) != CL_OK) {
				db_close(pdb);
				return status;
			}
		}
		db_close(pdb);
	}
	return CL_OK;
}

static cl_status_t handle_daemon(void) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	srand(time(NULL));

	struct db_context *pdb = NULL;
	cl_status_t status;
	if ((status = db_init(&pdb, DB_MODE_DAEMON)) != CL_OK) {
		LOG_ERR("Error: %s. Failed to init database mode %d", cl_strstt(status), DB_MODE_DAEMON);
		db_close(pdb);
		return status;
	}

	while (keep_running) {
		struct climate_log log;
		gen_climate_log(&log);

		if ((status = db_ingest_log(pdb, &log)) != CL_OK) {
			db_close(pdb);
			return status;
		}

		struct timespec ts = { .tv_sec = 1, .tv_nsec = 0 };
		nanosleep(&ts, NULL);
	}

	db_close(pdb);
	LOG_INFO("Clean exit completed");
	return CL_OK;
}

int main(int argc, char *argv[]) {
	db_mode_t mode = DB_MODE_DAEMON;

	if (run_cli(argc, argv, &mode) != CL_OK) { return EXIT_FAILURE; }
	if (mode == DB_MODE_CLI) { return EXIT_SUCCESS; }

	setup_signals();
	if (handle_daemon() != CL_OK) { return EXIT_FAILURE; }

	return EXIT_SUCCESS;
}

