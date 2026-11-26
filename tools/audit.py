import argparse
import collections
import json
import pathlib
import re
import struct

ENGINE = pathlib.Path(__file__).resolve().parent.parent / "engine" / "src" / "gm"
LISTS = {
    "sounds": b"SOND", "sprites": b"SPRT", "backgrounds": b"BGND", "fonts": b"FONT", "objects": b"OBJT",
    "rooms": b"ROOM", "scripts": b"SCPT", "code": b"CODE", "shaders": b"SHDR", "audio": b"AUDO",
}


def u32(data, at):
    return struct.unpack_from("<I", data, at)[0]


def string_at(data, at):
    return data[at : at + u32(data, at - 4)].decode("utf-8", "replace") if at else ""


def chunks(data):
    if data[:4] != b"FORM":
        raise SystemExit("not a GameMaker data file")
    found = {}
    at = 8
    while at + 8 <= len(data):
        name, size = data[at : at + 4], u32(data, at + 4)
        found[name] = (at + 8, size)
        at += 8 + size
    return found


def entries(data, found, name):
    if name not in found or found[name][1] < 4:
        return []
    base = found[name][0]
    return [u32(data, base + 4 + i * 4) for i in range(u32(data, base))]


def texture_size(data, at):
    if data[at : at + 4] == b"\x89PNG":
        return struct.unpack_from(">II", data, at + 16)
    if data[at : at + 4] in (b"fioq", b"2zoq"):
        return struct.unpack_from("<HH", data, at + 4)
    return None


def textures(data, found):
    pointers = [p for p in entries(data, found, b"TXTR") if p]
    if not pointers:
        return {"pages": 0}
    stride = pointers[1] - pointers[0] if len(pointers) > 1 else 12
    sizes = [s for s in (texture_size(data, u32(data, p + stride - 4)) for p in pointers) if s]
    return {
        "pages": len(pointers),
        "max_w": max((w for w, h in sizes), default=0),
        "max_h": max((h for w, h in sizes), default=0),
        "rgba_mb": round(sum(w * h * 4 for w, h in sizes) / 2**20, 1),
        "dims": collections.Counter(f"{w}x{h}" for w, h in sizes).most_common(8),
    }


def engine_functions():
    names = set()
    for source in ENGINE.glob("*.cpp"):
        names.update(re.findall(r'\{\s*"([^"\n]+)",\s*[A-Za-z_\[&]', source.read_text(encoding="utf-8")))
    return names


def functions(data, found, known):
    if b"FUNC" not in found or found[b"FUNC"][1] < 4:
        return [], []
    base = found[b"FUNC"][0]
    scripts = {string_at(data, u32(data, p)) for p in entries(data, found, b"SCPT") if p}
    used = [string_at(data, u32(data, base + 4 + i * 12)) for i in range(u32(data, base))]
    return used, sorted(set(used) - scripts - known)


def header(data, found):
    base = found[b"GEN8"][0]
    return {
        "name": string_at(data, u32(data, base + 100)) or string_at(data, u32(data, base + 40)),
        "bytecode": data[base + 1],
        "version": ".".join(str(u32(data, base + at)) for at in (44, 48, 52, 56)),
        "window": f"{u32(data, base + 60)}x{u32(data, base + 64)}",
    }


def data_file(path, known):
    data = path.read_bytes()
    found = chunks(data)
    used, missing = functions(data, found, known)
    report = header(data, found)
    report["size_mb"] = round(len(data) / 2**20, 1)
    report["counts"] = {key: len(entries(data, found, name)) for key, name in LISTS.items()}
    report["textures"] = textures(data, found)
    report["functions"] = {"used": len(used), "missing": missing}
    return report


def ogg_info(data):
    if data[:4] != b"OggS":
        return None
    i = data.find(b"\x01vorbis")
    if i < 0:
        return None
    channels = data[i + 11]
    rate = struct.unpack_from("<I", data, i + 12)[0]
    last = data.rfind(b"OggS")
    granule = struct.unpack_from("<q", data, last + 6)[0]
    return {"channels": channels, "rate": rate, "seconds": granule / rate if rate else 0}


def streamed_audio(root):
    files = sorted(root.rglob("*.ogg"))
    seconds = 0
    rates = collections.Counter()
    for path in files:
        info = ogg_info(path.read_bytes())
        if info:
            seconds += info["seconds"]
            rates[(info["rate"], info["channels"])] += 1
    return {
        "files": len(files),
        "bytes": sum(path.stat().st_size for path in files),
        "seconds": round(seconds),
        "formats": [f"{rate}Hz/{channels}ch x{n}" for (rate, channels), n in rates.most_common()],
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("game")
    ap.add_argument("--out", default="_work/audit")
    args = ap.parse_args()
    root = pathlib.Path(args.game)
    out = pathlib.Path(args.out)
    out.mkdir(parents=True, exist_ok=True)

    paths = sorted(root.rglob("data.win"))
    if not paths:
        raise SystemExit(f"no data.win under {root}")
    known = engine_functions()
    movies = sorted(root.rglob("*.mp4"))
    report = {
        "data": {str(path.relative_to(root)): data_file(path, known) for path in paths},
        "streamed_audio": streamed_audio(root),
        "movies": {"files": len(movies), "bytes": sum(path.stat().st_size for path in movies)},
    }

    text = json.dumps(report, indent=1, ensure_ascii=False)
    (out / "report.json").write_text(text, encoding="utf-8")
    print(text)


if __name__ == "__main__":
    main()
