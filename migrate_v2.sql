-- migrate_v2.sql
-- Migrates ClimateLog schema from v0 (flat devices) to v2 (normalized locations + FKs)

.bail on

-- 1. Safety guard: Abort if already migrated (user_version != 0)
-- Dividing by 0 triggers a runtime error in SQLite when user_version != 0
SELECT 1 / (CASE WHEN (SELECT user_version FROM pragma_user_version) = 0 THEN 1 ELSE 0 END);

PRAGMA foreign_keys = OFF;

BEGIN TRANSACTION;

-- 2. Create normalized locations table
CREATE TABLE locations (
    id   INTEGER PRIMARY KEY AUTOINCREMENT,
    name TEXT    NOT NULL UNIQUE CHECK(length(trim(name)) > 0)
);

-- Populate locations from existing distinct device locations
INSERT INTO locations (name)
SELECT DISTINCT COALESCE(NULLIF(trim(location), ''), 'UNKNOWN')
FROM devices
ORDER BY location;

-- 3. Rebuild devices table with foreign key to locations
CREATE TABLE devices_new (
    hardware_id INTEGER PRIMARY KEY CHECK(hardware_id >= 1),
    location_id INTEGER NOT NULL,
    FOREIGN KEY (location_id) REFERENCES locations(id) ON UPDATE CASCADE ON DELETE RESTRICT
);

INSERT INTO devices_new (hardware_id, location_id)
SELECT d.hardware_id, l.id
FROM devices d
JOIN locations l ON COALESCE(NULLIF(trim(d.location), ''), 'UNKNOWN') = l.name;

DROP TABLE devices;
ALTER TABLE devices_new RENAME TO devices;

-- 4. Rebuild climate_logs table with foreign key to devices
CREATE TABLE climate_logs_new (
    id            INTEGER PRIMARY KEY,
    device_id     INTEGER NOT NULL,
    temperature   REAL    NOT NULL,
    humidity      REAL    NOT NULL,
    timestamp     INTEGER NOT NULL,
    sensor_failed INTEGER NOT NULL CHECK(sensor_failed IN (0, 1)),
    FOREIGN KEY (device_id) REFERENCES devices(hardware_id) ON UPDATE CASCADE ON DELETE CASCADE
);

-- Only copy logs that have a valid parent device
INSERT INTO climate_logs_new (id, device_id, temperature, humidity, timestamp, sensor_failed)
SELECT id, device_id, temperature, humidity, timestamp, sensor_status
FROM climate_logs
WHERE device_id IN (SELECT hardware_id FROM devices);

DROP TABLE climate_logs;
ALTER TABLE climate_logs_new RENAME TO climate_logs;

-- Recreate timestamp index for fast CLI tail queries and retention purges
CREATE INDEX idx_logs_timestamp ON climate_logs (timestamp);

-- 5. Verify zero broken foreign key references before committing
-- Triggers division by zero if any row exists in pragma_foreign_key_check
SELECT 1 / (CASE WHEN NOT EXISTS (SELECT 1 FROM pragma_foreign_key_check) THEN 1 ELSE 0 END);

-- 6. Stamp new schema version
PRAGMA user_version = 2;

COMMIT;

PRAGMA foreign_keys = ON;
VACUUM;

