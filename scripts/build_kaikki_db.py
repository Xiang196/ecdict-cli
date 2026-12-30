#!/usr/bin/env python3
"""Build a compact, normalized SQLite database from Kaikki.org English Wiktionary JSONL."""

from __future__ import annotations

import argparse
import gzip
import json
import os
import re
import sqlite3
import sys
import time
from pathlib import Path
from typing import Iterable, TextIO

WHITESPACE_RE = re.compile(r"\s+")
SKIP_TAGS = {
    "alt-of",
    "form-of",
    "inflection-of",
    "obsolete",
    "archaic",
}
USEFUL_TAGS = {
    "countable",
    "uncountable",
    "transitive",
    "intransitive",
    "informal",
    "formal",
    "slang",
    "colloquial",
    "figurative",
    "idiomatic",
    "literary",
    "humorous",
    "derogatory",
    "offensive",
    "archaic",
    "obsolete",
    "rare",
    "dated",
    "US",
    "UK",
    "British",
    "American",
    "Australia",
    "Canada",
    "computing",
    "mathematics",
    "medicine",
    "law",
    "finance",
    "economics",
    "physics",
    "chemistry",
    "biology",
    "music",
    "sports",
    "military",
    "nautical",
    "grammar",
    "linguistics",
    "philosophy",
    "politics",
    "religion",
    "plural",
    "attributive",
    "predicative",
    "comparable",
    "not-comparable",
}


def clean_text(s: str) -> str:
    return WHITESPACE_RE.sub(" ", s).strip()


def strip_word(s: str) -> str:
    return "".join(ch.lower() for ch in s if ch.isascii() and ch.isalnum())


def extract_nyms(items: Iterable[dict], self_lower: str, limit: int = 8) -> str:
    seen: set[str] = set()
    out: list[str] = []
    for item in items:
        if not isinstance(item, dict):
            continue
        w = item.get("word")
        if not isinstance(w, str):
            continue
        w = clean_text(w)
        if not w or len(w) > 64:
            continue
        low = w.lower()
        if low == self_lower or low in seen:
            continue
        seen.add(low)
        out.append(w)
        if len(out) >= limit:
            break
    return ", ".join(out)


def extract_ipa(sounds: list) -> str:
    if not isinstance(sounds, list):
        return ""
    fallback = ""
    for s in sounds:
        if not isinstance(s, dict):
            continue
        ipa = s.get("ipa")
        if not isinstance(ipa, str) or not ipa.strip():
            continue
        ipa = clean_text(ipa)
        tags = s.get("tags") or []
        if any(t in ("General-American", "US", "Received-Pronunciation", "UK") for t in tags):
            return ipa
        if not fallback:
            fallback = ipa
    return fallback


def format_gloss(glosses: list) -> str:
    cleaned = [clean_text(g) for g in glosses if isinstance(g, str) and g.strip()]
    if not cleaned:
        return ""
    if len(cleaned) == 1:
        return cleaned[0]
    if cleaned[-1].startswith(cleaned[0]):
        return cleaned[-1]
    return f"{cleaned[0]} — {cleaned[-1]}"


def pick_examples(raw_examples: list, max_examples: int = 5) -> list[tuple[str, str]]:
    if not isinstance(raw_examples, list) or not raw_examples:
        return []

    scored: list[tuple[tuple[int, int, int], str, str]] = []
    seen: set[str] = set()

    for idx, ex in enumerate(raw_examples):
        if not isinstance(ex, dict):
            continue
        text = ex.get("text")
        if not isinstance(text, str):
            continue
        text = clean_text(text)
        if len(text) < 8:
            continue
        key = text.lower()
        if key in seen:
            continue
        seen.add(key)

        ex_type = ex.get("type") or ""
        ref = clean_text(ex.get("ref") or "") if isinstance(ex.get("ref"), str) else ""
        if len(ref) > 120:
            ref = ref[:117].rstrip() + "..."

        is_quote = 1 if ex_type == "quotation" else 0
        too_long = 1 if len(text) > 240 else 0
        if len(text) > 360:
            # Skip massive multi-sentence archaic quotes when truncating would be noisy,
            # unless we keep a clipped fallback at lowest priority.
            text = text[:357].rstrip() + "..."
            too_long = 2

        # Prefer concise editorial examples, then concise quotations.
        length_penalty = abs(len(text) - 90)
        scored.append(((is_quote, too_long, length_penalty + idx), text, ref))

    scored.sort(key=lambda x: x[0])
    return [(t, r) for _, t, r in scored[:max_examples]]


def filter_tags(tags: list) -> str:
    if not isinstance(tags, list):
        return ""
    kept: list[str] = []
    seen: set[str] = set()
    for t in tags:
        if not isinstance(t, str):
            continue
        if t in USEFUL_TAGS and t not in seen:
            seen.add(t)
            kept.append(t)
            if len(kept) >= 4:
                break
    return ", ".join(kept)


def open_input(path: str) -> TextIO:
    if path == "-":
        return sys.stdin
    if path.endswith(".gz"):
        return gzip.open(path, "rt", encoding="utf-8", errors="replace")
    return open(path, "r", encoding="utf-8", errors="replace")


def init_db(conn: sqlite3.Connection) -> None:
    conn.executescript(
        """
        PRAGMA journal_mode = OFF;
        PRAGMA synchronous = OFF;
        PRAGMA cache_size = -131072;
        PRAGMA temp_store = MEMORY;

        DROP TABLE IF EXISTS examples;
        DROP TABLE IF EXISTS senses;
        DROP TABLE IF EXISTS entries;

        CREATE TABLE entries (
            id        INTEGER PRIMARY KEY,
            word      TEXT NOT NULL COLLATE NOCASE,
            sw        TEXT NOT NULL COLLATE NOCASE,
            pos       TEXT NOT NULL,
            ipa       TEXT,
            etymology TEXT,
            synonyms  TEXT,
            antonyms  TEXT
        );

        CREATE TABLE senses (
            id        INTEGER PRIMARY KEY,
            entry_id  INTEGER NOT NULL,
            sense_idx INTEGER NOT NULL,
            gloss     TEXT NOT NULL,
            tags      TEXT,
            synonyms  TEXT,
            antonyms  TEXT
        );

        CREATE TABLE examples (
            id       INTEGER PRIMARY KEY,
            sense_id INTEGER NOT NULL,
            ex_idx   INTEGER NOT NULL,
            text     TEXT NOT NULL,
            ref      TEXT
        );
        """
    )


def build_db(input_path: str, output_path: str, max_examples: int = 5) -> None:
    out_file = Path(output_path)
    out_file.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = str(out_file) + ".tmp"
    if os.path.exists(tmp_path):
        os.remove(tmp_path)

    conn = sqlite3.connect(tmp_path)
    init_db(conn)
    cur = conn.cursor()

    entry_id = 0
    sense_id = 0
    example_id = 0
    lines_read = 0
    skipped = 0
    start_ts = time.monotonic()

    entries_batch: list[tuple] = []
    senses_batch: list[tuple] = []
    examples_batch: list[tuple] = []

    def flush() -> None:
        if entries_batch:
            cur.executemany(
                "INSERT INTO entries (id, word, sw, pos, ipa, etymology, synonyms, antonyms) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?)",
                entries_batch,
            )
            entries_batch.clear()
        if senses_batch:
            cur.executemany(
                "INSERT INTO senses (id, entry_id, sense_idx, gloss, tags, synonyms, antonyms) "
                "VALUES (?, ?, ?, ?, ?, ?, ?)",
                senses_batch,
            )
            senses_batch.clear()
        if examples_batch:
            cur.executemany(
                "INSERT INTO examples (id, sense_id, ex_idx, text, ref) "
                "VALUES (?, ?, ?, ?, ?)",
                examples_batch,
            )
            examples_batch.clear()
        conn.commit()

    with open_input(input_path) as fh:
        for raw_line in fh:
            lines_read += 1
            raw_line = raw_line.strip()
            if not raw_line:
                continue
            try:
                obj = json.loads(raw_line)
            except json.JSONDecodeError:
                skipped += 1
                continue

            lang_code = obj.get("lang_code")
            if lang_code and lang_code != "en":
                skipped += 1
                continue

            word = obj.get("word")
            if not isinstance(word, str):
                skipped += 1
                continue
            word = clean_text(word)
            if not word or len(word) > 128:
                skipped += 1
                continue

            raw_senses = obj.get("senses")
            if not isinstance(raw_senses, list) or not raw_senses:
                skipped += 1
                continue

            word_lower = word.lower()
            parsed_senses: list[tuple[str, str, str, str, list[tuple[str, str]]]] = []
            for s in raw_senses:
                if not isinstance(s, dict):
                    continue
                glosses = s.get("glosses") or s.get("raw_glosses") or []
                gloss = format_gloss(glosses)
                if not gloss:
                    continue
                stags = filter_tags(s.get("tags") or [])
                ssyn = extract_nyms(s.get("synonyms") or [], word_lower, limit=6)
                sant = extract_nyms(s.get("antonyms") or [], word_lower, limit=6)
                exs = pick_examples(s.get("examples") or [], max_examples=max_examples)
                parsed_senses.append((gloss, stags, ssyn, sant, exs))

            if not parsed_senses:
                skipped += 1
                continue

            pos = clean_text(str(obj.get("pos") or "unknown"))
            sw = strip_word(word)
            ipa = extract_ipa(obj.get("sounds") or [])
            etym = obj.get("etymology_text")
            if isinstance(etym, str):
                etym = clean_text(etym)
                if len(etym) > 800:
                    etym = etym[:797].rstrip() + "..."
            else:
                etym = ""

            esyn = extract_nyms(obj.get("synonyms") or [], word_lower, limit=8)
            eant = extract_nyms(obj.get("antonyms") or [], word_lower, limit=8)

            entry_id += 1
            entries_batch.append((entry_id, word, sw, pos, ipa, etym, esyn, eant))

            for s_idx, (gloss, stags, ssyn, sant, exs) in enumerate(parsed_senses, start=1):
                sense_id += 1
                senses_batch.append((sense_id, entry_id, s_idx, gloss, stags, ssyn, sant))
                for ex_idx, (ex_text, ex_ref) in enumerate(exs, start=1):
                    example_id += 1
                    examples_batch.append((example_id, sense_id, ex_idx, ex_text, ex_ref))

            if len(entries_batch) >= 20000:
                flush()
                elapsed = time.monotonic() - start_ts
                print(
                    f"[kaikki] lines={lines_read:,} entries={entry_id:,} "
                    f"senses={sense_id:,} examples={example_id:,} ({elapsed:.1f}s)",
                    file=sys.stderr,
                    flush=True,
                )

    flush()
    print("[kaikki] Creating indexes...", file=sys.stderr, flush=True)
    conn.executescript(
        """
        CREATE INDEX idx_entries_word   ON entries(word COLLATE NOCASE);
        CREATE INDEX idx_entries_sw     ON entries(sw COLLATE NOCASE);
        CREATE INDEX idx_senses_entry   ON senses(entry_id);
        CREATE INDEX idx_examples_sense ON examples(sense_id);
        ANALYZE;
        """
    )
    conn.commit()
    conn.close()

    os.replace(tmp_path, out_file)
    elapsed = time.monotonic() - start_ts
    size_mb = out_file.stat().st_size / (1024 * 1024)
    print(
        f"[kaikki] Done in {elapsed:.1f}s: entries={entry_id:,}, senses={sense_id:,}, "
        f"examples={example_id:,}, skipped={skipped:,}, db={size_mb:.1f} MB -> {out_file}",
        file=sys.stderr,
    )


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Convert Kaikki.org English JSONL(.gz) into a normalized SQLite database."
    )
    parser.add_argument("input", help="Path to .jsonl, .jsonl.gz, or '-' for stdin")
    parser.add_argument(
        "-o",
        "--output",
        default=str(Path.home() / ".local" / "share" / "ecdict" / "kaikki-en.db"),
        help="Output SQLite database path",
    )
    parser.add_argument(
        "--max-examples",
        type=int,
        default=5,
        help="Max examples stored per sense (default: 5)",
    )
    args = parser.parse_args()
    build_db(args.input, args.output, max_examples=args.max_examples)


if __name__ == "__main__":
    main()
