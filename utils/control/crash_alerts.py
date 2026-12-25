"""Preview or deliver crash alerts once or continuously under a process manager."""
import argparse
import contextlib
import fcntl
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import signal
import sqlite3
import stat
import sys
import threading
import time

REPORT_MAX_BYTES = 1024 * 1024
REPORT_CHUNK_BYTES = 1800
REPORT_NAME = re.compile(r"crash-([0-9a-f]{32})\.log\Z")
LEGACY_REPORT_NAME = re.compile(r"crash_([A-Za-z0-9_-]{1,31})_([0-9]{1,10})\.log\Z")
REPORT_COMPLETE = b"[HS] Crash report complete"


def alerts(directory, since, now):
    for path in sorted(directory.iterdir()):
        if path.suffix != ".rec":
            continue
        info = path.lstat()
        if not stat.S_ISREG(info.st_mode) or info.st_mtime < since:
            continue
        with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), "rb") as stream:
            if not stat.S_ISREG(os.fstat(stream.fileno()).st_mode):
                continue
            while True:
                line = stream.readline(4097)
                if not line:
                    break
                if len(line) > 4096 or not line.endswith(b"\n"):
                    while line and not line.endswith(b"\n"):
                        line = stream.readline(4097)
                    continue
                try:
                    row = json.loads(line)
                except (ValueError, RecursionError):
                    continue
                if not isinstance(row, dict):
                    continue
                pid, stamp, signal = (row.get(k) for k in ("pid", "time", "signal"))
                if not all(type(v) is int for v in (pid, stamp, signal)):
                    continue
                if not (0 < pid <= 0xffffffff and since <= stamp <= now and 0 < signal < 128):
                    continue
                kind = row.get("thread_kind")
                if kind not in ("zone", "host", "network", "job", "db"):
                    kind = "unknown"
                # One crash record per process. Only the local receipt uses the PID.
                yield (stamp, pid), {
                    "content": f"Hailstone zone process crashed <t:{stamp}:F> (signal {signal}, {kind} thread).",
                    "allowed_mentions": {"parse": []},
                }


def read_destination(path):
    with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), "rb") as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_mode & 0o077 or info.st_uid != os.geteuid():
            raise ValueError("Expected a private file")
        url = stream.read(513)
    if len(url) > 512:
        raise ValueError("Invalid destination")
    match = re.fullmatch(rb"https://discord\.com(/api/webhooks/[0-9]{1,24}/[A-Za-z0-9_.-]{16,256})\r?\n?", url)
    if not match:
        raise ValueError("Invalid destination")
    return match[1].decode("ascii")


def deliver(destination, payload):
    # Fixed HTTPS origin, no redirects, proxies or response body logging.
    with contextlib.closing(http.client.HTTPSConnection("discord.com", timeout=8)) as connection:
        connection.request("POST", destination + "?wait=true", json.dumps(payload),
                           {"Content-Type": "application/json"})
        if connection.getresponse().status not in (200, 204):
            raise OSError("Delivery failed")


def poll(directory, state, destination=None):
    now = int(time.time())
    with contextlib.closing(sqlite3.connect(state, timeout=1)) as db:
        since, = db.execute("SELECT start FROM activation").fetchone()
        sent = 0
        for (stamp, pid), payload in alerts(directory, since, now):
            with db:
                delivered = db.execute("SELECT 1 FROM receipts WHERE stamp=? AND pid=?",
                                       (stamp, pid)).fetchone()
            if delivered:
                continue
            if destination is None:
                print(json.dumps(payload))
            else:
                deliver(destination, payload)
                with db:
                    db.execute("INSERT OR IGNORE INTO receipts VALUES (?, ?, ?)", (stamp, pid, now))
            sent += 1
            if sent >= 5:
                break
        return sent


def initialize(state):
    # Never reset an existing checkpoint or silently replay old crashes.
    os.close(os.open(state, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600))
    with contextlib.closing(sqlite3.connect(state)) as db, db:
        db.execute("CREATE TABLE activation (start INTEGER NOT NULL)")
        db.execute("CREATE TABLE receipts (stamp INTEGER, pid INTEGER, delivered INTEGER, PRIMARY KEY(stamp,pid))")
        start = int(time.time()) + 1
        db.execute("INSERT INTO activation VALUES (?)", (start,))
        db.execute("CREATE TABLE report_activation (start INTEGER NOT NULL)")
        db.execute("INSERT INTO report_activation VALUES (?)", (start,))


def ensure_watch_state(state):
    """Create a fresh no-backfill checkpoint or validate the existing private DB."""
    parent = state.parent.stat(follow_symlinks=False)
    if (not stat.S_ISDIR(parent.st_mode) or parent.st_uid != os.geteuid() or parent.st_mode & 0o077):
        raise ValueError("Invalid receipt directory")
    try:
        info = state.lstat()
    except FileNotFoundError:
        try:
            initialize(state)
        except FileExistsError:
            pass
        info = state.lstat()
    if (not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or info.st_mode & 0o077 or
            info.st_uid != os.geteuid()):
        raise ValueError("Invalid receipt file")


def prepare_report_state(state):
    """Add report receipts and establish a no-backfill cutoff on older databases."""
    with contextlib.closing(sqlite3.connect(state, timeout=1)) as db, db:
        db.execute("CREATE TABLE IF NOT EXISTS report_activation (start INTEGER NOT NULL)")
        db.execute("CREATE TABLE IF NOT EXISTS report_receipts "
                   "(report_id TEXT PRIMARY KEY, delivered INTEGER NOT NULL)")
        db.execute("CREATE TABLE IF NOT EXISTS report_chunks "
                   "(report_id TEXT, digest TEXT, chunk_index INTEGER, delivered INTEGER, "
                   "PRIMARY KEY(report_id,digest,chunk_index))")
        db.execute("INSERT INTO report_activation SELECT ? WHERE NOT EXISTS "
                   "(SELECT 1 FROM report_activation)", (int(time.time()) + 1,))


@contextlib.contextmanager
def polling_lock(state):
    """Prevent overlapping pollers without holding SQLite locks during network I/O."""
    path = Path(str(state) + ".poll.lock")
    fd = os.open(path, os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600)
    try:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or info.st_uid != os.geteuid() or info.st_mode & 0o077:
            raise ValueError("Invalid poll lock")
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield
    finally:
        os.close(fd)


def report_ids(directory):
    """List safe supervised and legacy report identities without following links."""
    flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC
    try:
        logs_dir = os.open(directory.parent, flags)
    except (FileNotFoundError, NotADirectoryError):
        return ()
    try:
        try:
            report_dir = os.open("crashes", flags, dir_fd=logs_dir)
        except (FileNotFoundError, NotADirectoryError):
            return ()
        try:
            names = os.listdir(report_dir)
            reports = []
            for name in names:
                supervised = REPORT_NAME.fullmatch(name)
                legacy = LEGACY_REPORT_NAME.fullmatch(name)
                if not supervised and not legacy:
                    continue
                try:
                    info = os.stat(name, dir_fd=report_dir, follow_symlinks=False)
                except OSError:
                    continue
                if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
                    continue
                report_id = supervised.group(1) if supervised else (
                    f"legacy:{name}:{info.st_dev}:{info.st_ino}:{info.st_size}:{info.st_mtime_ns}")
                reports.append((report_id, name))
        finally:
            os.close(report_dir)
    finally:
        os.close(logs_dir)
    return tuple(sorted(reports))


def read_report(directory, report_id, since, filename=None):
    """Read one complete supervised or legacy crash report safely."""
    if filename is None and re.fullmatch(r"[0-9a-f]{32}", report_id):
        filename = f"crash-{report_id}.log"
    if filename is None or not (REPORT_NAME.fullmatch(filename) or LEGACY_REPORT_NAME.fullmatch(filename)):
        return None
    flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC
    try:
        logs_dir = os.open(directory.parent, flags)
    except (FileNotFoundError, NotADirectoryError):
        return None
    try:
        try:
            report_dir = os.open("crashes", flags, dir_fd=logs_dir)
        except (FileNotFoundError, NotADirectoryError):
            return None
    finally:
        os.close(logs_dir)
    try:
        file_flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC
        try:
            fd = os.open(filename, file_flags, dir_fd=report_dir)
        except OSError:
            return None
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            os.close(fd)
            return None
    finally:
        os.close(report_dir)
    with os.fdopen(fd, "rb") as stream:
        info = os.fstat(stream.fileno())
        if info.st_mtime < since:
            return None
        data = stream.read(REPORT_MAX_BYTES + 2)
        tail_start = max(0, info.st_size - 512)
        tail = os.pread(stream.fileno(), 512, tail_start)
        after = os.fstat(stream.fileno())
        if (after.st_size, after.st_mtime_ns) != (info.st_size, info.st_mtime_ns):
            return None
    marker_at = tail.rfind(REPORT_COMPLETE)
    if marker_at < 0 or tail[marker_at + len(REPORT_COMPLETE):].strip():
        return None
    marker_line_start = tail.rfind(b"\n", 0, marker_at) + 1
    body_end = tail_start + marker_line_start
    body = data[:min(body_end, len(data))].rstrip(b"\r\n")
    truncated = body_end > REPORT_MAX_BYTES + 2 or len(body) > REPORT_MAX_BYTES
    text = body[:REPORT_MAX_BYTES].decode("utf-8", "replace").rstrip("\r\n")
    if truncated:
        text += "\n[report truncated at 1 MiB by HS Control]"
    return text


def clean_report(text):
    """Match Spire's line cleanup while leaving report content otherwise intact.

    Spire v6 splits on LF only (Go's strings.Split) and trims each line
    (strings.TrimSpace); splitlines() would also break on U+2028/U+0085.
    """
    cleaned = []
    for line in text.split("\n"):
        marker = line.find("[Crash]")
        if marker >= 0:
            line = line[marker + len("[Crash]"):]
        cleaned.append(line.strip())
    return "\n".join(cleaned)


def split_report_text(text, max_bytes):
    """Split on Unicode boundaries while respecting Discord's byte budget."""
    chunks, current, used = [], [], 0
    for char in text:
        size = len(char.encode("utf-8"))
        if used + size > max_bytes and current:
            chunks.append("".join(current))
            current, used = [], 0
        current.append(char)
        used += size
    if current:
        chunks.append("".join(current))
    return chunks


def report_payloads(text, report_id, server_name="Hailstone"):
    if re.fullmatch(r"[0-9a-f]{32}", report_id):
        filename = f"crash-{report_id}.log"
    elif REPORT_NAME.fullmatch(report_id) or LEGACY_REPORT_NAME.fullmatch(report_id):
        filename = report_id
    else:
        raise ValueError("Invalid report identifier")
    if not re.fullmatch(r"[\w .()-]{1,100}", server_name, re.UNICODE):
        raise ValueError("Invalid server label")
    cleaned = clean_report(text).replace("`", "\\`")
    header = f"Crash Report | Server [{server_name}] File [{filename}]"
    # Escaping backticks can nearly double a 1 MiB report, so reserve five chunk digits.
    prefix_size = len(f"**{header}** **Chunk** [99999]\n```bash\n".encode("utf-8"))
    body_size = REPORT_CHUNK_BYTES - prefix_size - len(b"\n```")
    if body_size < 1:
        raise ValueError("Server label leaves no room for report content")
    chunks = split_report_text(cleaned, body_size)
    for index, body in enumerate(chunks, 1):
        content = f"**{header}** **Chunk** [{index}]\n```bash\n{body}\n```"
        yield {"content": content, "allowed_mentions": {"parse": []}}


def poll_reports(directory, state, destination, limit=5, server_name="Hailstone"):
    """Deliver completed reports in bounded batches and persist each sent chunk."""
    sent = 0
    prepare_report_state(state)
    with contextlib.closing(sqlite3.connect(state, timeout=1)) as db:
        since, = db.execute("SELECT start FROM report_activation LIMIT 1").fetchone()
        for report_id, filename in report_ids(directory):
            with db:
                if db.execute("SELECT 1 FROM report_receipts WHERE report_id=?", (report_id,)).fetchone():
                    continue
            text = read_report(directory, report_id, since, filename)
            if text is None or not text.strip():
                continue
            payloads = list(report_payloads(text, filename, server_name))
            digest = hashlib.sha256("\0".join(payload["content"] for payload in payloads)
                                    .encode("utf-8")).hexdigest()
            with db:
                db.execute("DELETE FROM report_chunks WHERE report_id=? AND digest<>?", (report_id, digest))
            complete = True
            for index, payload in enumerate(payloads):
                with db:
                    done = db.execute(
                        "SELECT 1 FROM report_chunks WHERE report_id=? AND digest=? AND chunk_index=?",
                        (report_id, digest, index)).fetchone()
                if done:
                    continue
                if sent >= limit:
                    complete = False
                    break
                deliver(destination, payload)
                with db:
                    db.execute("INSERT OR IGNORE INTO report_chunks VALUES (?, ?, ?, ?)",
                               (report_id, digest, index, int(time.time())))
                sent += 1
            if complete:
                with db:
                    db.execute("INSERT OR IGNORE INTO report_receipts VALUES (?, ?)",
                               (report_id, int(time.time())))
            if sent >= limit:
                break
    return sent


def poll_once(directory, state, destination, include_reports=False, server_name="Hailstone"):
    """Deliver one bounded batch while holding the inter-process lock only for this poll."""
    with polling_lock(state):
        count = poll(directory, state, destination)
        if include_reports:
            count += poll_reports(directory, state, destination, server_name=server_name)
        return count


def watch(directory, state, destination_file, include_reports, server_name, interval, stop_event):
    """Continuously poll with fresh private destination reads and bounded retries."""
    last_error_logged = 0.0
    while not stop_event.is_set():
        try:
            destination = read_destination(destination_file)
            ensure_watch_state(state)
            count = poll_once(directory, state, destination, include_reports, server_name)
            if count:
                print(f"Delivered {count} alert(s)")
            last_error_logged = 0.0
        except (OSError, ValueError, sqlite3.Error, http.client.HTTPException, TypeError):
            now = time.monotonic()
            if not last_error_logged or now - last_error_logged >= 60:
                print("Crash alert check failed. Check private settings, receipts and delivery status.",
                      file=sys.stderr)
                last_error_logged = now
        if not stop_event.is_set():
            stop_event.wait(interval)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="local logs/crash directory")
    parser.add_argument("state", type=Path, help="receipt database in a private directory")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--initialize", action="store_true")
    mode.add_argument("--deliver", type=Path, metavar="URL_FILE", help="enable delivery with a private webhook file")
    parser.add_argument("--include-reports", action="store_true",
                        help="also deliver full logs/crashes reports in chunks; requires --deliver")
    parser.add_argument("--server-name", default="Hailstone",
                        help="safe label included in full crash-report messages (default: Hailstone)")
    parser.add_argument("--watch", action="store_true",
                        help="keep polling for new crash alerts until stopped")
    parser.add_argument("--interval", type=float, default=1.0,
                        help="seconds between --watch polls (default: 1, maximum: 60)")
    args = parser.parse_args()
    os.umask(0o077)
    try:
        if args.include_reports and not args.deliver:
            raise ValueError("Full reports require explicit delivery")
        if args.watch and not args.deliver:
            raise ValueError("Continuous polling requires explicit delivery")
        if args.watch and args.initialize:
            raise ValueError("Initialization cannot run in continuous mode")
        if args.watch and not 0.1 <= args.interval <= 60:
            raise ValueError("Invalid poll interval")
        if args.initialize:
            if not args.directory.is_dir():
                raise ValueError("Missing directory")
            initialize(args.state)
            return 0
        if args.watch:
            stop_event = threading.Event()
            def stop_watching(_signum, _frame):
                stop_event.set()

            previous_interrupt = signal.signal(signal.SIGINT, stop_watching)
            previous_terminate = signal.signal(signal.SIGTERM, stop_watching)
            try:
                watch(args.directory, args.state, args.deliver, args.include_reports,
                      args.server_name, args.interval, stop_event)
            finally:
                signal.signal(signal.SIGINT, previous_interrupt)
                signal.signal(signal.SIGTERM, previous_terminate)
            return 0
        if not args.directory.is_dir():
            raise ValueError("Missing directory")
        info = args.state.lstat()
        if not stat.S_ISREG(info.st_mode) or info.st_mode & 0o077 or info.st_uid != os.geteuid():
            raise ValueError("Invalid receipt file")
        target = read_destination(args.deliver) if args.deliver else None
        if args.include_reports:
            prepare_report_state(args.state)
        if target:
            count = poll_once(args.directory, args.state, target, args.include_reports, args.server_name)
        else:
            count = poll(args.directory, args.state)
        print(f"{'Delivered' if target else 'Previewed'} {count} alert(s)")
        return 0
    except (OSError, ValueError, sqlite3.Error, http.client.HTTPException, TypeError):
        print("Crash alert check failed. Check private settings, receipts and delivery status.", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
