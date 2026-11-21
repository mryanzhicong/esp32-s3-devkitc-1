"""Embed the running firmware version's entry from the RPM-style changelog."""
import argparse
from datetime import date
import json
from pathlib import Path
import re
import sys


MONTHS = "Jan Feb Mar Apr May Jun Jul Aug Sep Oct Nov Dec".split()


def read_release(changelog: str, version: str) -> tuple[str, list[str]]:
    heading = re.compile(
        r"^\* [A-Za-z]{3} ([A-Za-z]{3}) (\d{1,2}) (\d{4}) .* - "
        + re.escape(version) + r"[ \t]*$",
        re.MULTILINE,
    )
    entries = list(heading.finditer(changelog))
    if not entries:
        return "", []
    if len(entries) != 1:
        raise ValueError(f"multiple changelog entries for {version}")
    entry = entries[0]
    notes = []
    for line in changelog[entry.end():].splitlines():
        if line.startswith(("* ", "```")):
            break
        if line.startswith("- ") and line[2:].strip():
            notes.append(line[2:].strip())
    month, day, year = entry.groups()
    released_at = date(int(year), MONTHS.index(month) + 1, int(day)).isoformat()
    return released_at, notes


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("changelog", type=Path)
    parser.add_argument("version")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        released_at, notes = read_release(
            args.changelog.read_text(encoding="utf-8-sig"), args.version
        )
    except (OSError, ValueError) as error:
        parser.error(str(error))
    if not notes:
        print(f"No release notes for {args.version} in {args.changelog.name}", file=sys.stderr)

    response = {
        "action": "otaNotes",
        "ok": True,
        "version": args.version,
        "released_at": released_at if notes else "",
        "notes": notes,
    }
    args.output.write_text(
        json.dumps(response, ensure_ascii=False, separators=(",", ":")) + "\n",
        encoding="utf-8",
        newline="\n",
    )


if __name__ == "__main__":
    main()
