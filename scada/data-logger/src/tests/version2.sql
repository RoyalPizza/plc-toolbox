-- A file as version 2 of the program made it, and something of everything in it.
-- The schema is taken from a file that program wrote: do not change it.
CREATE TABLE meta (key TEXT PRIMARY KEY, value) WITHOUT ROWID;
CREATE TABLE plcs (  id INTEGER PRIMARY KEY AUTOINCREMENT,  name TEXT NOT NULL UNIQUE COLLATE NOCASE,  address TEXT NOT NULL,  busy_percent INTEGER NOT NULL DEFAULT 0);
CREATE TABLE groups (  id INTEGER PRIMARY KEY AUTOINCREMENT,  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,  name TEXT NOT NULL COLLATE NOCASE,  period_ms INTEGER NOT NULL,  UNIQUE (plc_id, name));
CREATE TABLE tags (  id INTEGER PRIMARY KEY AUTOINCREMENT,  group_id INTEGER NOT NULL REFERENCES groups(id) ON DELETE CASCADE,  name TEXT NOT NULL COLLATE NOCASE,  error TEXT NOT NULL DEFAULT '',  UNIQUE (group_id, name));
CREATE TABLE deadbands (  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,  name TEXT NOT NULL COLLATE NOCASE,  amount REAL NOT NULL,  problem TEXT NOT NULL DEFAULT '',  PRIMARY KEY (plc_id, name)) WITHOUT ROWID;
CREATE TABLE alarms (  id INTEGER PRIMARY KEY AUTOINCREMENT,  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,  name TEXT NOT NULL COLLATE NOCASE,  kind INTEGER NOT NULL,  low REAL NOT NULL, high REAL NOT NULL,  deadband REAL NOT NULL,  delay_ms INTEGER NOT NULL,  severity INTEGER NOT NULL,  message TEXT NOT NULL,  problem TEXT NOT NULL DEFAULT '',  removed INTEGER NOT NULL DEFAULT 0);
CREATE TABLE points (  id INTEGER PRIMARY KEY,  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,  name TEXT NOT NULL COLLATE NOCASE,  type INTEGER NOT NULL,  UNIQUE (plc_id, name));
CREATE TABLE point_values (  point_id INTEGER NOT NULL REFERENCES points(id) ON DELETE CASCADE,  t INTEGER NOT NULL,  type INTEGER NOT NULL,  good INTEGER NOT NULL,  value,  PRIMARY KEY (point_id, t)) WITHOUT ROWID;
CREATE TABLE recent_values (  id INTEGER PRIMARY KEY,  point_id INTEGER NOT NULL,  t INTEGER NOT NULL,  type INTEGER NOT NULL,  good INTEGER NOT NULL,  value);
CREATE VIEW history AS   SELECT point_id, t, type, good, value FROM point_values  UNION ALL SELECT point_id, t, type, good, value FROM recent_values r  WHERE NOT EXISTS (SELECT 1 FROM point_values v WHERE v.point_id = r.point_id AND v.t = r.t);
CREATE TABLE alarm_events (  alarm_id INTEGER NOT NULL REFERENCES alarms(id) ON DELETE CASCADE,  began INTEGER NOT NULL,  value,  value_type INTEGER NOT NULL,  ended INTEGER,  end_seen INTEGER,  PRIMARY KEY (alarm_id, began)) WITHOUT ROWID;
CREATE INDEX alarm_events_began ON alarm_events(began);
CREATE INDEX alarm_events_on ON alarm_events(alarm_id) WHERE ended IS NULL;
CREATE TABLE plc_states (  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,  t INTEGER NOT NULL,  up INTEGER NOT NULL,  mode INTEGER NOT NULL,  error TEXT NOT NULL);
CREATE INDEX plc_states_plc ON plc_states(plc_id);
CREATE TABLE runs (  id INTEGER PRIMARY KEY AUTOINCREMENT,  started INTEGER NOT NULL,  alive INTEGER NOT NULL);

INSERT INTO meta VALUES ('kind', 'datalogger'), ('schema_version', 2), ('keep_days', 90);
INSERT INTO plcs (id, name, address) VALUES (1, 'P', 'nowhere'), (2, 'New', 'nowhere');
INSERT INTO groups VALUES (1, 1, 'G', 1000), (2, 2, 'G', 1000);
INSERT INTO tags VALUES (1, 1, 'Word', ''), (2, 1, 'Own.4', ''), (3, 1, 'Nope', 'no such tag'),
                        (4, 2, 'Later', '');
INSERT INTO points VALUES (1, 1, 'Word', 1), (2, 1, 'Own.4', 0);
INSERT INTO runs VALUES (1, 1000, 5000), (2, 9000, 20000);
-- bad at 3000 while it ran: the PLC. At 5001, just after the first run, and 20001: the logger.
INSERT INTO point_values VALUES (1, 2000, 1, 1, 7), (1, 3000, 1, 0, NULL), (1, 4000, 1, 1, 8),
                                (1, 5001, 1, 0, NULL), (1, 9500, 1, 1, 9);
INSERT INTO recent_values VALUES (1, 1, 20001, 1, 0, NULL);
-- Alarm 4 was removed, and its event kept.
INSERT INTO alarms VALUES (1, 1, 'Word', 2, 0, 5, 1, 250, 2, 'Too much', '', 0),
                          (5, 1, 'Word', 2, 0, 1234567.5, 0, 0, 1, '', '', 0),
                          (2, 1, 'Own.4', 0, 0, 0, 0, 0, 0, '', '', 0),
                          (3, 1, 'Pump.Speed', 4, 2, 8, 0, 0, 1, 'Speed', 'nothing by that name', 0),
                          (4, 1, 'Old', 0, 0, 0, 0, 0, 1, 'Was removed', '', 1);
-- Two open ones of alarm 2, which version 2 could leave behind.
INSERT INTO alarm_events VALUES (2, 4100, 1, 0, NULL, NULL), (2, 4200, 1, 0, NULL, NULL),
                                (1, 4000, 8, 1, NULL, NULL), (1, 2000, 7, 1, 3500, 1),
                                (4, 2500, 1, 0, 2600, 0);
INSERT INTO plc_states VALUES (1, 1000, 1, 1, ''), (1, 3000, 0, 0, 'no cable');
