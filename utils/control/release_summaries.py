import argparse
import json
import re
import subprocess
import sys
import urllib.error
import urllib.request

LIMIT = 1_048_576
URL = "https://api.github.com/repos/projecthailstone/hailstone-server/releases/latest"
TARGET = r"HEAD|[a-f0-9]{40}"
ROW = r"[0-9]{4}-[0-9]{2}-[0-9]{2}\t[a-f0-9]{7,40}\t([^\x00-\x1f\x7f-\x9f]{1,1024})"


def validate_tag(tag: str) -> None:
    if not isinstance(tag, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}", tag):
        raise RuntimeError("invalid release tag name")


def latest_tag() -> str:
    request = urllib.request.Request(URL, headers={"Accept": "application/vnd.github+json"})
    with urllib.request.urlopen(request, timeout=10) as response:
        raw = response.read(LIMIT + 1)
    if len(raw) > LIMIT:
        raise RuntimeError("release JSON exceeds 1 MiB")
    data = json.loads(raw.decode("utf-8"))
    if not isinstance(data, dict):
        raise RuntimeError("release JSON is not an object")
    if data.get("draft") is not False or data.get("prerelease") is not False:
        raise RuntimeError("release draft and prerelease must both be false")
    validate_tag(data.get("tag_name"))
    return data["tag_name"]


def git(*args: str) -> bytes:
    output = subprocess.run(["git", *args], check=True, capture_output=True, timeout=30).stdout
    if len(output) > LIMIT:
        raise RuntimeError("git output exceeds 1 MiB")
    return output


def summaries(tag: str, target: str = "HEAD") -> str:
    validate_tag(tag)
    if not re.fullmatch(TARGET, target):
        raise RuntimeError("target must be HEAD or a full lowercase 40-hex SHA")
    if target != "HEAD" and git("cat-file", "-t", target) != b"commit\n":
        raise RuntimeError("target is not a commit")
    base = git("rev-parse", "--verify", f"refs/tags/{tag}^{{commit}}").decode().strip()
    end = git("rev-parse", "--verify", f"{target}^{{commit}}").decode().strip()
    git("merge-base", "--is-ancestor", base, end)
    text = git("log", "--no-merges", "--no-show-signature", "--encoding=UTF-8", "--abbrev=12",
               "--format=%cs%x09%h%x09%s", f"{base}..{end}").decode("utf-8")
    if text and not text.endswith("\n"):
        raise RuntimeError("incomplete git log output")
    for line in text.split("\n")[:-1]:
        row = re.fullmatch(ROW, line)
        if not row or not row[1].strip():
            raise RuntimeError("malformed commit row or unsupported subject")
    return text


def main() -> None:
    parser = argparse.ArgumentParser(description="Print release summaries as TSV.", allow_abbrev=False)
    parser.add_argument("--target", default="HEAD", help="HEAD or full lowercase commit SHA")
    args = parser.parse_args()
    if not re.fullmatch(TARGET, args.target):
        parser.error("--target must be HEAD or a full lowercase 40-hex SHA")
    try:
        tag = latest_tag()
        print(f"Using release tag {tag}", file=sys.stderr)
        sys.stdout.buffer.write(summaries(tag, args.target).encode("utf-8"))
    except urllib.error.HTTPError as error:
        sys.exit("No public release available. Choose a manual range." if error.code == 404
                 else f"GitHub request failed with HTTP {error.code}.")
    except subprocess.CalledProcessError as error:
        sys.exit(f"git {error.cmd[1]} failed. Check tag, target and history, or choose a manual range.")
    except subprocess.TimeoutExpired:
        sys.exit("git timed out.")
    except OSError:
        sys.exit("Network or system error. Check the connection and git installation.")
    except ValueError:
        sys.exit("Invalid JSON or UTF-8 data.")
    except RuntimeError as error:
        sys.exit(str(error))


if __name__ == "__main__":
    main()
