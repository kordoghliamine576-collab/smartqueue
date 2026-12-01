#!/bin/sh
# Daily SQLite backup for the docker-compose deployment.
# Uses SQLite's online backup API, so it is safe while the server runs.
# Install on the VPS with:  crontab -e
#   17 3 * * *  cd /opt/smartqueue && ./scripts/backup.sh >> backups/backup.log 2>&1
set -eu

DEST="${BACKUP_DIR:-./backups}"
KEEP_DAYS="${KEEP_DAYS:-14}"
STAMP="$(date +%Y%m%d-%H%M%S)"

mkdir -p "$DEST"
docker compose exec -T app sqlite3 /data/smartqueue.db ".backup '/data/backup.tmp'"
docker compose cp app:/data/backup.tmp "$DEST/smartqueue-$STAMP.db"
docker compose exec -T app rm -f /data/backup.tmp
find "$DEST" -name 'smartqueue-*.db' -mtime +"$KEEP_DAYS" -delete
echo "$(date -Iseconds) backup written to $DEST/smartqueue-$STAMP.db"
