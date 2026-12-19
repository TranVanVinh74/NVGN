import sqlite3
from contextlib import closing


class SampleStore:
    def __init__(self, path):
        self.path = path
        with closing(self.connect()) as db:
            db.execute("PRAGMA journal_mode=WAL")
            db.execute("""
                CREATE TABLE IF NOT EXISTS samples (
                    device_id TEXT NOT NULL,
                    boot_id TEXT NOT NULL,
                    seq INTEGER NOT NULL,
                    ts INTEGER NOT NULL,
                    temperature_c REAL NOT NULL,
                    humidity_pct REAL NOT NULL,
                    received_at REAL NOT NULL,
                    PRIMARY KEY (device_id, boot_id, seq)
                )
            """)
            db.execute("""
                CREATE TABLE IF NOT EXISTS comparison_batches (
                    device_id TEXT NOT NULL,
                    boot_id TEXT NOT NULL,
                    seq INTEGER NOT NULL,
                    PRIMARY KEY (device_id, boot_id, seq)
                )
            """)
            db.execute("CREATE INDEX IF NOT EXISTS samples_by_time ON samples (ts)")
            db.commit()

    def connect(self):
        connection = sqlite3.connect(self.path, timeout=5)
        connection.row_factory = sqlite3.Row
        return connection

    def store(self, samples, received_at):
        rows = [{**sample, "received_at": received_at} for sample in samples]
        with closing(self.connect()) as connection, connection:
            cursor = connection.executemany("""
                INSERT INTO samples VALUES (
                    :device_id, :boot_id, :seq, :ts, :temperature_c, :humidity_pct, :received_at
                )
                ON CONFLICT (device_id, boot_id, seq) DO NOTHING
            """, rows)
            return cursor.rowcount

    def store_comparison(self, first_sample):
        with closing(self.connect()) as connection, connection:
            cursor = connection.execute("""
                INSERT INTO comparison_batches VALUES (:device_id, :boot_id, :seq)
                ON CONFLICT (device_id, boot_id, seq) DO NOTHING
            """, first_sample)
            return cursor.rowcount

    def latest(self):
        with closing(self.connect()) as connection:
            row = connection.execute("SELECT * FROM samples ORDER BY ts DESC, rowid DESC LIMIT 1").fetchone()
            return dict(row) if row else None

    def recent(self):
        with closing(self.connect()) as connection:
            rows = connection.execute("""
                SELECT ts, temperature_c, humidity_pct FROM samples ORDER BY ts DESC, rowid DESC LIMIT 180
            """).fetchall()
            return [tuple(row) for row in reversed(rows)]
