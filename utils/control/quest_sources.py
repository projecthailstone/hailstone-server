"""Prepare public GitHub Lua reference sources for local HS Control import."""

import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import zipfile
import zlib
from pathlib import Path
from urllib.error import HTTPError
from urllib.request import HTTPRedirectHandler, Request, build_opener

_MAX_Z = 128 << 20
_N = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,99}")


def source_url(repo: str, ref: str) -> str:
    owner = repo.split("/")
    if len(owner) != 2 or not all(_N.fullmatch(x) for x in owner):
        raise ValueError("invalid repo")
    parts = ref.split("/")
    if (len(ref) > 200 or len(parts) < 3 or parts[0] != "refs"
            or parts[1] not in ("heads", "tags")
            or ".." in ref or ref.endswith(".") or any(x.endswith(".lock") for x in parts[2:])
            or not all(_N.fullmatch(x) for x in parts[2:])):
        raise ValueError("invalid ref")
    return f"https://codeload.github.com/{repo}/zip/{ref}"


class _NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


def download(url: str, dest: Path) -> None:
    if not url.startswith("https://"):
        raise ValueError("HTTPS required")
    out = open(dest, "xb")  # outside try: an existing file is never removed
    try:
        with out:  # closes before the except block, so Windows can unlink
            try:
                resp = build_opener(_NoRedirect).open(Request(url), timeout=30)
            except HTTPError as e:
                e.close()
                raise ValueError(f"HTTP {e.code}") from None
            with resp:
                size = 0
                while chunk := resp.read(1 << 16):
                    size += len(chunk)
                    if size > _MAX_Z:
                        raise ValueError("download exceeds 128 MiB")
                    out.write(chunk)
                length = resp.headers.get("Content-Length")
                if length is not None and size != int(length):
                    raise ValueError("incomplete download")
    except BaseException:
        os.unlink(dest)
        raise


def _select(zf: zipfile.ZipFile, kind: str) -> dict[str, zipfile.ZipInfo]:
    roots, found = set(), {}
    for info in zf.infolist():
        name = info.orig_filename  # .filename is truncated at NUL
        is_dir = name.endswith("/")
        parts = (name[:-1] if is_dir else name).split("/")
        if (any(p in ("", ".", "..") or len(p.encode()) > 255 for p in parts)
                or any(c in "\\:" or ord(c) < 32 or 127 <= ord(c) < 160 for c in name)):
            raise ValueError("unsafe archive path")
        roots.add(parts[0])
        if len(roots) > 1 or (len(parts) < 2 and not is_dir):
            raise ValueError("invalid or mixed archive roots")
        if is_dir:
            continue
        rel = "/".join(parts[1:])
        if kind == "examples":
            wanted = rel.lower().endswith(".lua") and not any(p.startswith(".") for p in parts[1:])
        else:
            wanted = rel in ("zone/event_codes.h", "common/ruletypes.h") or (
                len(parts) == 3 and parts[1] == "zone"
                and rel.endswith(".cpp") and not parts[2].startswith("."))
        if not wanted:
            continue
        if stat.S_ISLNK(info.external_attr >> 16) or rel in found:
            raise ValueError("symlink or duplicate file")
        if info.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
            raise ValueError("unsupported compression")
        found[rel] = info
    if not 0 < len(found) <= 20000:
        raise ValueError("no files or too many files")
    if any("/".join(r.split("/")[:i]) in found for r in found for i in range(1, r.count("/") + 1)):
        raise ValueError("file/directory conflict")
    return found


def unpack(archive: Path, dest: Path, kind: str, legacy: bool = False) -> int:
    if kind not in ("definitions", "examples"):
        raise ValueError("invalid kind")
    if legacy and kind != "examples":
        raise ValueError("Windows-1252 conversion is for examples only")
    each, total = (12, 128) if kind == "definitions" else (2, 64)
    converted = written = 0
    try:
        with zipfile.ZipFile(archive) as zf:
            found = _select(zf, kind)
            sizes = [i.file_size for i in found.values()]
            if max(sizes) > each << 20 or sum(sizes) > total << 20:
                raise ValueError("size limit exceeded")
            for rel, info in found.items():
                with zf.open(info) as src:
                    data = src.read(info.file_size + 1)
                if len(data) != info.file_size:
                    raise ValueError("size mismatch")
                if kind == "examples":
                    try:
                        data.decode("utf-8")
                    except UnicodeDecodeError:
                        if not legacy:
                            raise ValueError("non-UTF-8 content. Pass --windows-1252 to convert") from None
                        data = data.decode("cp1252").encode("utf-8")
                        converted += 1
                written += len(data)
                if len(data) > each << 20 or written > total << 20:
                    raise ValueError("size limit exceeded after conversion")
                (dest / rel).parent.mkdir(parents=True, exist_ok=True)
                with open(dest / rel, "xb") as out:
                    out.write(data)
    except (zipfile.BadZipFile, zlib.error, EOFError, RuntimeError) as exc:
        raise ValueError("invalid archive") from exc
    if converted:
        print(f"converted {converted} file(s) from CP1252", file=sys.stderr)
    return len(found)


def main() -> None:
    import json

    output = None
    try:
        args = sys.argv[1:]
        dashboard = args[:1] == ["--dashboard"]
        if dashboard:
            args = args[1:]
        legacy = args[-1:] == ["--windows-1252"]
        if legacy:
            args = args[:-1]
        if (len(args) != 3 or args[0] not in ("definitions", "examples")
                or (legacy and args[0] != "examples")):
            raise ValueError(
                "usage: quest_sources.py definitions OWNER/NAME REF | "
                "examples OWNER/NAME REF [--windows-1252]"
            )
        kind, repo, ref = args
        url = source_url(repo, ref)
        limit = 16 * 1024 * 1024
        too_large = "dashboard payload exceeds 16 MiB limit"

        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / "archive"
            unpacked = Path(tmp) / "unpacked"
            unpacked.mkdir(mode=0o700)
            download(url, archive)
            unpack(archive, unpacked, kind, legacy=legacy)

            if not dashboard:
                output = Path(tempfile.mkdtemp(prefix="hs-quest-"))

            if kind == "definitions":
                script = Path(__file__).resolve().parents[2] / "hs-control/web/tools/export-quest-api.mjs"
                result = subprocess.run(
                    ["node", str(script), str(unpacked / "zone")],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    timeout=60,
                    check=True,
                )
                if not result.stdout:
                    raise RuntimeError("quest API exporter produced no output")
                if dashboard:
                    items = json.loads(result.stdout.decode("utf-8"))
                else:
                    (output / "reference.json").write_bytes(result.stdout)
            elif dashboard:
                # unpacked is itself the examples root (it is what gets moved below).
                files = sorted(
                    (path.relative_to(unpacked).as_posix(), path)
                    for path in unpacked.rglob("*")
                    if path.is_file()
                )
                items = []
                size = 0
                for name, path in files:
                    body = path.read_bytes()
                    size += len(body)
                    # Serialized JSON is never smaller than the raw bodies.
                    if size > limit:
                        raise ValueError(too_large)
                    # Strict decoding: fail rather than drop or alter a file.
                    items.append({"path": name, "body": body.decode("utf-8")})
            else:
                shutil.move(unpacked, output / "examples")

            if dashboard:
                if not isinstance(items, list) or not items:
                    raise ValueError(f"{kind} must be a nonempty JSON array")
                payload = json.dumps(
                    {"items": items},
                    ensure_ascii=False,
                    allow_nan=False,
                    separators=(",", ":"),
                ).encode("utf-8")
                if len(payload) > limit:
                    raise ValueError(too_large)

        # Emit only after the temporary directory has been removed successfully.
        if dashboard:
            sys.stdout.buffer.write(payload)
            sys.stdout.buffer.flush()
        else:
            print(output / ("examples" if kind == "examples" else "reference.json"), flush=True)
    except (Exception, KeyboardInterrupt) as error:
        print(f"error: {str(error) or type(error).__name__}", file=sys.stderr)
        if isinstance(error, subprocess.CalledProcessError):
            print(error.stderr.decode(errors="replace"), file=sys.stderr)
        if output is not None:
            try:
                shutil.rmtree(output)
            except OSError as cleanup_error:
                print(f"error: could not remove {output}: {cleanup_error}", file=sys.stderr)
        raise SystemExit(1)


if __name__ == "__main__":
    main()
