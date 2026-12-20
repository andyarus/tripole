"""Перенос архива «Три полюса» через локальный HTTP API."""
import argparse
import http.client
import json
import tempfile
from pathlib import Path

MAX_BODY = 8 * 1024 * 1024


def request(port, fmt, body=None):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=30)
    try:
        if body is None:
            conn.request("GET", f"/api/v1/export?format={fmt}")
        else:
            conn.request("POST", "/api/v1/import", body,
                         {"Content-Type": "application/json; charset=utf-8"})
        response = conn.getresponse()
        data = response.read()
        if response.status != (200 if body is None else 201):
            try:
                message = json.loads(data)["error"]
            except (ValueError, KeyError, TypeError):
                message = response.reason
            raise ValueError(f"HTTP {response.status} — {message}")
        expected = "text/csv" if body is None and fmt == "csv" else "application/json"
        if response.headers.get_content_type() != expected:
            raise ValueError("Неверный формат ответа сервиса")
        return data
    finally:
        conn.close()


def export_file(port, path, fmt, force):
    data = request(port, fmt)
    if force:
        # Preserve the original if a disk error interrupts the new write.
        out = tempfile.NamedTemporaryFile(dir=path.parent, delete=False)
        temp = Path(out.name)
        try:
            with out:
                out.write(data)
            temp.replace(path)
        finally:
            temp.unlink(missing_ok=True)
    else:
        with path.open("xb") as out:
            out.write(data)
    print(f"Архив сохранён в {path} ({len(data)} байт)")


def import_file(port, path, fmt):
    with path.open("rb") as source:
        raw = source.read(MAX_BODY + 1)
    if len(raw) > MAX_BODY:
        raise ValueError("Размер файла превышает 8 МиБ")
    # Decode bytes directly to keep CRLF inside CSV fields.
    obj = {"format": fmt, "data": raw.decode("utf-8-sig")}
    body = json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    if len(body) > MAX_BODY:
        raise ValueError("Размер запроса с архивом превышает 8 МиБ")
    result = json.loads(request(port, fmt, body))
    if not isinstance(result, dict) or type(result.get("imported")) is not int:
        raise ValueError("Сервис не подтвердил число импортированных измерений")
    print(f"Импортировано измерений — {result['imported']}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=8030, help="порт сервиса, по умолчанию 8030")
    commands = parser.add_subparsers(dest="command", required=True)
    export = commands.add_parser("export", help="сохранить архив в JSON или CSV")
    export.add_argument("--force", action="store_true", help="заменить существующий файл")
    load = commands.add_parser("import", help="загрузить архив в базу сервиса")
    for command in (export, load):
        command.add_argument("file", type=Path, help="файл .json или .csv")
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error("--port должен быть в диапазоне 1..65535")
    fmt = args.file.suffix.lower().lstrip(".")
    if fmt not in ("json", "csv"):
        parser.error("укажите имя файла с расширением .json или .csv")
    try:
        if args.command == "export":
            export_file(args.port, args.file, fmt, args.force)
        else:
            import_file(args.port, args.file, fmt)
    except FileExistsError:
        parser.exit(1, f"{args.file} уже существует. Для замены укажите --force.\n")
    except (ValueError, OSError, http.client.HTTPException) as exc:
        parser.exit(1, f"Ошибка обмена — {exc}\n")


if __name__ == "__main__":
    main()
