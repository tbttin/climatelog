#ifndef CONFIG_H_INCLUDED
#define CONFIG_H_INCLUDED

/* Climate simulation limits */
#define TEMP_MIN 15
#define TEMP_MAX 35
#define HUMID_MIN 40
#define HUMID_MAX 90

/* Database settings */
#ifndef CLIMATELOG_DB_FILE
#define CLIMATELOG_DB_FILE "/var/lib/climatelog/climatelog.db"
#endif
#define SQLITE_TIMEOUT_BUSY 2000

#define DB_DEVICE_ID_MAX 512
#define DB_LOCATION_ID_MAX 64
#define DB_EXIT_ON_DB_INVALID_INDEX 1
#define DB_RETENTION_PERIOD "-30 days"
#define DB_BATCH_LIMIT 60

/* TODO: Move some setting to actual config file */

#endif
