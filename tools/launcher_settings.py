"""settings.ini for the launcher, the table its Settings tab is drawn from, and the launcher's languages."""
from __future__ import annotations

import json
from pathlib import Path
import re

SETTING_LINE = re.compile(r"\s*([a-z0-9_]+)\s*=\s*(.*?)\s*$")
# The Settings tab of the page and of the launcher's window (tools/launcher/): "columns" of cards, one row per line of
# settings.ini. A row without a control named (choice, range, select, number, text) is an on/off switch; "and" is a
# second number on the same row. A setting the table does not name appears under "Other", as text. The limits are the
# game's own. "default": the game's value when settings.ini lacks the line (a setting newer than the file). "buttons":
# the PS2 buttons in the order of settings.ini (key_up...), with what the game uses them for.
# launcher_language and discord are the launcher's own settings (launcher.json, see Launcher.settings).
TABLE = Path(__file__).with_name("launcher_settings.json").read_text(encoding="utf-8")
# The launcher's languages are the game's, in its order: English, which the launcher's text is written in, and one file
# per other language in launcher_languages/, named by the language's two-letter code (fr.json): {"name": the language's
# name in that language, "text": {English text: translation}}. A text the file lacks stays in English; {} stands for
# what changes in a text (a folder, a number). The page and the window translate their own words with the same table,
# which comes with the state.
LANGUAGES = {"en": {"name": "English", "text": {}}} | {
    code: json.loads(Path(__file__).with_name("launcher_languages").joinpath(f"{code}.json").read_text(encoding="utf-8"))
    for code in ("fr", "de", "es", "it")}


def translate(text: str, words: dict[str, str]) -> str:
    """`text` in a language: its line in `words`, or a line where {} stands for what changes (a folder, a number,
    itself translated when `words` has it); `text` itself, in English, when `words` has neither."""
    if not text or text in words:
        return words.get(text, text)
    for english in sorted((key for key in words if "{}" in key), key=len, reverse=True):  # the most precise first
        if match := re.fullmatch(re.escape(english).replace(r"\{\}", "(.*?)"), text, re.S):
            pieces = words[english].split("{}")
            return pieces[0] + "".join(words.get(part, part) + piece for part, piece in zip(match.groups(), pieces[1:]))
    return text


def settings_table(words: dict[str, str]) -> dict:
    """launcher_settings.json in a language, with the launcher's languages to choose from."""
    table, say = json.loads(TABLE), lambda text: words.get(text, text)
    for group in (group for column in table["columns"] for group in column):
        group["title"] = say(group["title"])
        for row in group["rows"]:
            row.update({key: say(row[key]) for key in ("label", "help") if key in row})
            if row["key"] == "launcher_language":
                row["select"] = [language["name"] for language in LANGUAGES.values()]
    table["buttons"] = [[name, *map(say, texts)] for name, *texts in table["buttons"]]
    return table


def default_settings() -> list[dict]:
    """The settings the table gives a default for, as parse_settings returns them."""
    return [{"key": row["key"], "value": row["default"]} for column in json.loads(TABLE)["columns"]
            for group in column for row in group["rows"] if "default" in row]


def parse_settings(text: str) -> list[dict]:
    """settings.ini in file order: {"comment": text} for a block of comment lines,
    {"key": k, "value": v} for a setting."""
    items: list[dict] = []
    in_comment = False
    for line in text.splitlines():
        stripped = line.strip()
        if stripped.startswith("#"):
            comment = stripped.lstrip("#").strip()
            if in_comment:
                items[-1]["comment"] += " " + comment
            else:
                items.append({"comment": comment})
        elif match := SETTING_LINE.match(line):
            items.append({"key": match.group(1), "value": match.group(2)})
        in_comment = stripped.startswith("#")
    return items


def apply_settings(text: str, values: dict[str, str]) -> str:
    """The same file with new values; comments, order and unknown lines are kept. A setting the file lacks (one newer
    than the file) is added at its end."""
    lines, found = [], set()
    for line in text.splitlines():
        match = SETTING_LINE.match(line)
        if match and not line.lstrip().startswith("#") and match.group(1) in values:
            line = f"{match.group(1)} = {values[match.group(1)]}"
            found.add(match.group(1))
        lines.append(line)
    lines += [f"{key} = {value}" for key, value in values.items() if key not in found]
    return "\n".join(lines) + "\n"
