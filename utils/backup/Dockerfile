# The backup container (docs/server/hot-patch-ops.md 12.3, slice D5-10): MariaDB's own client tools
# (mariadb-binlog, mariadb-dump, mariadb-backup) at the server's version, plus restic and rsync for the LAN copy.
# The restore test (restore_test.sh, slice D5-11) starts the image's own mariadbd as a throwaway scratch server.
# No cloud tooling: the owner's answer 4.28/4.29 is a second SSD plus a LAN copy only.
#
# Built by `utils/backup/hs-backup.sh build` as hailstorm-backup:11.8. Runs hs-backupd, not MariaDB.
FROM mariadb:11.8

RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        restic rsync openssh-client jq zstd ca-certificates util-linux \
 && rm -rf /var/lib/apt/lists/*

# The user the container runs as (compose `user:`, BACKUP_UID/GID in .env) must exist in /etc/passwd: ssh refuses to
# run for a uid without an entry. hs-backup.sh build passes the installing user's ids.
ARG BACKUP_UID=1000
ARG BACKUP_GID=1000
RUN (getent group "$BACKUP_GID" >/dev/null || groupadd -g "$BACKUP_GID" hsbackup) \
 && (getent passwd "$BACKUP_UID" >/dev/null || useradd -u "$BACKUP_UID" -g "$BACKUP_GID" -M -d /run/hs-backup -s /usr/sbin/nologin hsbackup)

COPY lib.sh binlog_stream.sh dump.sh ship.sh retention.sh check_gtids.sh restore_test.sh hs-backupd /opt/hs-backup/
RUN chmod 0755 /opt/hs-backup/*.sh /opt/hs-backup/hs-backupd

ENV PATH=/opt/hs-backup:$PATH \
    HS_BACKUP_CONF=/etc/hs-backup/backup.conf

# MariaDB's entrypoint would start a server: this container only runs the tools.
ENTRYPOINT []
CMD ["/opt/hs-backup/hs-backupd"]
