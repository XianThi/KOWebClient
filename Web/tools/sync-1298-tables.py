#!/usr/bin/env python3
"""
KnightOnline-Godot converted/tables -> KOWebClient/data_1298 senkronizasyonu.
1298 statik tablolarini (items, item_ext, item_ext_exact, skills, texts)
Data.db yanindaki data_1298/ klasorune kopyalar.
"""
import argparse
import json
import pathlib
import shutil

DEFAULT_SRC = pathlib.Path(r"C:\Users\SMTSYLK\Desktop\KnightOnline-Godot\converted\tables")
DEFAULT_DST = pathlib.Path(__file__).resolve().parents[2] / "data_1298"
FILES = [
    "items.json",
    "item_ext.json",
    "item_ext_exact.json",
    "skills.json",
    "quests.json",
    "texts.json",
]


def main() -> None:
    parser = argparse.ArgumentParser(description="1298 statik oyun tablolarini KOWebClient/data_1298 klasorune kopyalar.")
    parser.add_argument("--src", type=pathlib.Path, default=DEFAULT_SRC)
    parser.add_argument("--dst", type=pathlib.Path, default=DEFAULT_DST)
    args = parser.parse_args()

    if not args.src.is_dir():
        raise SystemExit(f"Kaynak klasor bulunamadi: {args.src}")

    args.dst.mkdir(parents=True, exist_ok=True)
    for name in FILES:
        src_file = args.src / name
        if not src_file.is_file():
            raise SystemExit(f"Eksik tablo dosyasi: {src_file}")
        # JSON gecerliligini dogrula
        with src_file.open("r", encoding="utf-8") as fh:
            data = json.load(fh)
        dst_file = args.dst / name
        shutil.copy2(src_file, dst_file)
        count = len(data["main"]) if name == "skills.json" and isinstance(data, dict) and "main" in data else len(data)
        print(f"[ok] {name}: {count} kayit ({dst_file.stat().st_size:,} bayt)")


if __name__ == "__main__":
    main()
