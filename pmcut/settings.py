import json, os, sys, logging
from dataclasses import asdict
from pathlib import Path


def data_dir() -> Path:
    base = os.environ.get("APPDATA") if sys.platform == "win32" else None
    d = Path(base) / "PatternMarkerCut" if base else Path.home() / ".patternmarkercut"
    d.mkdir(parents=True, exist_ok=True)
    return d


def setup_logging():
    logging.basicConfig(filename=str(data_dir() / "pmcut.log"), level=logging.INFO, encoding="utf-8",
                        format="%(asctime)s %(levelname)s %(message)s")


def load() -> dict:
    p = data_dir() / "settings.json"
    try:
        return json.loads(p.read_text(encoding="utf-8"))
    except Exception:
        return {}


def save(d: dict):
    (data_dir() / "settings.json").write_text(json.dumps(d, ensure_ascii=False, indent=1), encoding="utf-8")
