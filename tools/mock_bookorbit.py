"""Local BookOrbit contract fixture; synthetic books, no production credentials."""
import argparse
from datetime import datetime, timedelta, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
from pathlib import Path
import re
import struct
import time
import zlib
import zipfile
from threading import Lock
from urllib.parse import parse_qs

TOKEN = "local-development-only"


def epub(number):
    """Deterministic EPUB with identifiable paragraphs for position experiments."""
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w") as archive:
        def put(name, content):
            archive.writestr(zipfile.ZipInfo(name, (2026, 9, 28, 0, 0, 0)), content)
        put("mimetype", "application/epub+zip")
        put("META-INF/container.xml", '<?xml version="1.0"?><container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="book.opf" media-type="application/oebps-package+xml"/></rootfiles></container>')
        put("book.opf", f'''<?xml version="1.0"?><package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="id"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:identifier id="id">urn:pb-bo:test:{number}</dc:identifier><dc:title>Тестовая книга {number}</dc:title><dc:language>ru</dc:language><dc:creator>Локальный стенд</dc:creator><meta property="dcterms:modified">2026-09-28T00:00:00Z</meta></metadata><manifest><item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/><item id="chapter" href="chapter.xhtml" media-type="application/xhtml+xml"/></manifest><spine><itemref idref="chapter"/></spine></package>''')
        put("nav.xhtml", '<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"><head><title>Оглавление</title></head><body><nav epub:type="toc"><ol><li><a href="chapter.xhtml">Проверка позиции</a></li></ol></nav></body></html>')
        paragraphs = "".join(f'<p id="p{i}">Книга {number}, абзац {i:03d}. Это контрольный фрагмент для проверки чтения на PocketBook. Запомните номер абзаца перед закрытием книги и сравните его после повторного открытия.</p>' for i in range(1, 81))
        put("chapter.xhtml", f'<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Тестовая книга {number}</title></head><body><h1>Тестовая книга {number}</h1>{paragraphs}</body></html>')
    return out.getvalue()


def changed_epub():
    output = io.BytesIO()
    with zipfile.ZipFile(io.BytesIO(epub(1))) as original, zipfile.ZipFile(output, "w") as archive:
        for name in original.namelist():
            raw = original.read(name)
            if name == "chapter.xhtml":
                raw = raw.replace(b"</body>", b"<p>A longer replacement edition.</p></body>")
            archive.writestr(zipfile.ZipInfo(name, (2026, 9, 28, 0, 0, 0)), raw)
    return output.getvalue()


def alternate_file(mode):
    """Keep the edition metadata and download for file 101 in sync."""
    if mode == "record_progress_at_2":
        from audit_fixtures import archive
        return archive()  # The EPUB in fixtures/download_records/current.
    if mode == "audit_zip_file":
        from audit_fixtures import ordinary_zip
        return ordinary_zip()
    if mode == "audit_new_file":
        return changed_epub()
    if mode == "audit_shifted":
        output = io.BytesIO()
        with zipfile.ZipFile(io.BytesIO(epub(1))) as source, zipfile.ZipFile(output, "w") as target:
            for entry in source.infolist():
                raw = source.read(entry)
                if entry.filename == "chapter.xhtml":
                    raw = raw.replace(b"</h1>", b"</h1><p>New opening paragraph.</p>", 1)
                target.writestr(entry, raw)
        return output.getvalue()
    return None


def cover(number):
    """Small deterministic PNG cover; no image library needed by the fixture."""
    w, h = 160, 240
    def chunk(kind, data):
        return struct.pack(">I", len(data))+kind+data+struct.pack(">I", zlib.crc32(kind+data))
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        for x in range(w):
            border = x < 10 or x >= w-10 or y < 10 or y >= h-10
            stripe = 65 < y < 80 or 90 < y < 99 or (x//20+y//20+number) % 7 == 0
            rows.extend((35, 35, 35) if border else ((100+number*30, 90, 80) if stripe else (230, 222, 200)))
    return b"\x89PNG\r\n\x1a\n"+chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))+chunk(b"IDAT", zlib.compress(bytes(rows)))+chunk(b"IEND", b"")


BOOKS = [{"id": i, "title": f"Тестовая книга {i}", "authors": ["Локальный стенд"],
          "hasCover": i != 3, "coverVersion": "1",
          "files": [{"id": 100+i, "format": "epub", "role": "primary", "sizeBytes": len(epub(i))}]}
         for i in range(1, 4)]


def pdf():
    objects = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
               b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 600] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>",
               b"<< /Length 50 >>\nstream\nBT /F1 18 Tf 40 520 Td (BookOrbit PDF test) Tj ET\nendstream",
               b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
    data = bytearray(b"%PDF-1.4\n"); offsets = [0]
    for i, obj in enumerate(objects, 1):
        offsets.append(len(data)); data.extend(f"{i} 0 obj\n".encode()+obj+b"\nendobj\n")
    start = len(data)
    data.extend(f"xref\n0 {len(offsets)}\n0000000000 65535 f \n".encode())
    for offset in offsets[1:]:
        data.extend(f"{offset:010d} 00000 n \n".encode())
    data.extend(f"trailer\n<< /Size {len(offsets)} /Root 1 0 R >>\nstartxref\n{start}\n%%EOF\n".encode())
    return bytes(data)


def fb2():
    return ('<?xml version="1.0" encoding="utf-8"?><FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0">'
            '<description><title-info><genre>science</genre><author><first-name>BookOrbit</first-name><last-name>Test</last-name></author>'
            '<book-title>Проверка FB2</book-title><lang>ru</lang></title-info></description><body><section><title><p>Проверка формата</p></title>'
            '<p>Это отдельный файл FB2. Скачанный EPUB должен остаться на устройстве.</p></section></body></FictionBook>').encode()


EXTRA_FILES = {201: ("pdf", pdf()), 202: ("fb2", fb2()), 203: ("epub", epub(1)), 204: ("pdf", pdf()), 205: ("m4b", b"synthetic audio, download only")}


def library_books():
    books = [dict(book, files=list(book["files"])) for book in BOOKS]
    books[0].update(title="Очень длинное название тестовой книги для проверки переноса на две строки",
                    readStatus={"status": "reading"}, readingProgress=37.5)
    books[0]["files"][0] = dict(books[0]["files"][0], filename="Первое издание.epub")
    books[1].update(authors=[], readStatus={"status": "read"}, readingProgress=100)
    books[2].update(readStatus={"status": "reading"}, readingProgress="42")
    books[0]["files"] += [{"id": i, "format": fmt, "role": "content",
                           "filename": "Другое издание.epub" if i == 203 else f"Тестовая книга.{fmt}", "sizeBytes": len(raw)}
                           for i, (fmt, raw) in EXTRA_FILES.items() if i != 204]
    books[0]["files"] += [{"id": 900, "format": "opf", "role": "supplementary", "sizeBytes": 100}]
    books[1]["files"] = [{"id": 204, "format": "pdf", "role": "primary", "sizeBytes": len(pdf())}]
    for i in range(4, 24):
        books.append({"id": i, "title": f"Книга коллекции {i}", "authors": ["Автор коллекции"], "hasCover": False,
                      "files": [{"id": 100+i, "format": "epub", "role": "primary", "sizeBytes": len(epub(i))}]})
    books[3].update(readStatus={"status": "rereading"}, readingProgress=0)
    books[4].update(readStatus={"status": "reading"}, readingProgress=None)
    books[5].update(readStatus={"status": "reading"}, readingProgress=-1)
    books[6].update(readStatus={"status": "reading"}, readingProgress=101)
    return books


COLLECTIONS = [{"id": 11, "name": "К прочтению", "mediaType": "books", "bookCount": 2, "isOwner": True, "description": "Книги для следующего чтения"},
               {"id": 12, "name": "Общая библиотека", "mediaType": "books", "bookCount": 23, "isOwner": False},
               {"id": 13, "name": "Пустая коллекция", "mediaType": "books", "bookCount": 0, "isOwner": True},
               {"id": 14, "name": "Подкасты", "mediaType": "podcasts", "bookCount": 0, "isOwner": True}]


RATINGS = {"rating_half": {"rating": 5, "ratingExact": 4.5},
           "rating_whole": {"rating": 3},
           "rating_clear": {"rating": None, "ratingExact": None},
           "rating_fallback": {"rating": 2, "ratingExact": None}}
MERGES = {"book_merged", "book_merged_missing", "book_merged_changed"}
PROGRESS = "/api/v1/reading-progress"
FIXED_TIME = "2026-01-01T00:00:00.001Z"


def progress_entry(file_id, cfi=None, percentage=0, *, page=None, seconds=None, stamp=None):
    if stamp is None and (cfi or percentage or page or seconds is not None):
        stamp = FIXED_TIME
    return {"fileId": file_id, "percentage": percentage, "updatedAt": stamp,
            "text": {"cfi": cfi, "page": page, "updatedAt": stamp},
            "narration": {"seconds": seconds, "fragment": None, "sectionIndex": None, "percentage": None,
                          "updatedAt": stamp if seconds is not None else None},
            "kobo": {"source": None, "type": None, "value": None, "contentPercent": None},
            "koreader": None}


def server_time(value):
    return datetime.fromisoformat(value.replace("Z", "+00:00"))


def next_time(entry):
    # A deterministic server clock also makes writes in the same millisecond reproducible.
    stamp = server_time(entry["updatedAt"] or FIXED_TIME) + timedelta(milliseconds=1)
    return stamp.isoformat(timespec="milliseconds").replace("+00:00", "Z")


def valid_text_write(write):
    # The client may send only its exact text coordinate, never another reader's fields.
    if not isinstance(write, dict) or set(write) != {"fileId", "kind", "percentage", "editedAt", "text"}:
        return False
    text = write["text"]
    if (type(write["fileId"]) is not int or write["fileId"] <= 0 or write["kind"] != "text"
            or type(write["percentage"]) not in (int, float) or not 0 <= write["percentage"] <= 100
            or not isinstance(text, dict) or set(text) != {"cfi", "page"} or text["page"] is not None
            or not isinstance(text["cfi"], str) or not 1 <= len(text["cfi"]) <= 2000
            or not isinstance(write["editedAt"], str)):
        return False
    try:
        return server_time(write["editedAt"]).tzinfo is not None
    except ValueError:
        return False


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        # Never log bodies, passwords or Authorization headers.
        print(fmt % args, flush=True)

    def send(self, code, data, content_type="application/json"):
        raw = json.dumps(data, ensure_ascii=False).encode() if content_type == "application/json" else data
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        try:
            self.wfile.write(raw)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def book_page(self, mode, books, page, size):
        if mode in ("page_shrink", "page_shrink_error", "page_shrink_twice"):
            if mode == "page_shrink_error" and page == 0:
                return self.send(503, {})
            books = books[:12 if mode == "page_shrink_twice" and page == 2 else 2]
        items = books[page*size:(page+1)*size]
        response = {"items": items, "total": len(books), "page": page, "size": size}
        if mode.startswith("page_bad_"):
            # Invalid pages must never update even their first (well-formed) row.
            if items:
                items[0] = dict(items[0], title="Rejected metadata", hasCover=False)
            if mode == "page_bad_duplicate" and len(items) >= 2:
                items[-1] = items[0]
            elif mode == "page_bad_id" and len(items) >= 2:
                items[-1] = dict(items[-1], id=1.5)
            elif mode == "page_bad_fraction":
                response["total"] = len(books) + 0.5
            elif mode == "page_bad_overflow":
                response["total"] = 2**31
            elif mode == "page_bad_size":
                response["size"] = size + 1
            elif mode == "page_bad_number":
                response["page"] = page + 0.5
            elif mode == "page_bad_short":
                response["items"] = items[:-1]
            elif mode == "page_bad_extra":
                response["total"] = 0
        return self.send(200, response)

    def route(self, body):
        path = self.path.split("?", 1)[0]
        with self.server.count_lock:
            key = self.command + " " + (self.path if path == PROGRESS else path)
            if path == PROGRESS and self.command == "PUT":
                self.server.progress_writes.append(body)
                if self.server.count_file:
                    writes_file = self.server.count_file.with_name("progress-writes.json")
                    temporary = writes_file.with_suffix(".tmp")
                    temporary.write_text(json.dumps(self.server.progress_writes))
                    temporary.replace(writes_file)
            self.server.counts[key] = self.server.counts.get(key, 0) + 1
            self.server.request_order.append(key)
            if self.server.count_file:
                temporary = self.server.count_file.with_suffix(".tmp")
                temporary.write_text(json.dumps(self.server.counts))
                temporary.replace(self.server.count_file)
                order_file = self.server.count_file.with_name("request-order.json")
                temporary = order_file.with_suffix(".tmp")
                temporary.write_text(json.dumps(self.server.request_order))
                temporary.replace(order_file)
        fault = self.server.fault_file
        mode = fault.read_text().strip() if fault and fault.exists() else ""
        if mode == "audit_catalog_error" and path == "/api/v1/books/query":
            return self.send(503, {})
        if mode == "bad_catalog_json" and path == "/api/v1/books/query":
            return self.send(200, b"not JSON", "text/plain")
        if mode == "audit_put401" and key == "PUT " + PROGRESS:
            fault.write_text("audit_refresh_race")
            return self.send(401, {})
        if ((mode == "job_download401" and path == "/api/v1/books/files/101/download") or
                (mode == "job_progress401" and key == "GET " + PROGRESS + "?fileId=101") or
                (mode == "job_metadata401" and path == "/api/v1/books/1")):
            fault.write_text("hold_refresh")
            return self.send(401, {})
        if ((mode == "hold_refresh" and path == "/api/v1/auth/refresh") or
                (mode == "hold_app_info" and path == "/api/v1/app-info") or
                (mode == "hold_metadata" and path == "/api/v1/books/1") or
                (mode == "hold_progress" and key == "GET " + PROGRESS + "?fileId=101")):
            marker = mode.removeprefix("hold_") + "_waiting"
            fault.write_text(marker)
            deadline = time.monotonic() + 10
            while fault.read_text().strip() == marker:
                if time.monotonic() >= deadline:
                    return self.send(503, {})
                time.sleep(0.01)
            release = fault.read_text().strip()
            if release == "release_with_error":
                return self.send(503, {})
            if mode in ("hold_refresh", "hold_progress") and release == "expired":
                return self.send(401, {})
            if mode == "hold_app_info":
                mode = release
        if path == "/api/v1/auth/login" and self.command == "POST":
            if (body.get("username"), body.get("password"), body.get("clientKind")) != ("demo", "demo", "native"):
                return self.send(401, {"message": "Use demo / demo on this local fixture"})
            if mode == "bad_auth": return self.send(200, {"accessToken": TOKEN, "refreshToken": "invalid"})
            if mode == "relogin": fault.write_text("")
            expiry = (datetime.now(timezone.utc)+timedelta(hours=1)).isoformat()
            return self.send(200, {"accessToken": TOKEN, "refreshToken": "0"*64, "accessTokenExpiresAt": expiry, "refreshTokenExpiresAt": expiry, "user": {"id": 1, "username": "demo"}})
        if path in ("/api/v1/auth/refresh", "/api/v1/auth/logout") and self.command == "POST":
            if mode == "audit_refresh_race":
                self.server.progress[101] = progress_entry(101, "epubcfi(/6/2!/4/82/1)", 40)
                fault.write_text("")
            if mode == "slow_refresh":
                time.sleep(0.5)
                fault.write_text("")
            if mode in ("expired", "relogin") or not re.fullmatch(r"[0-9a-f]{64}", str(body.get("refreshToken", ""))):
                return self.send(401, {})
            if mode == "error":
                return self.send(503, {})
            if path.endswith("logout"):
                return self.send(200, {})
            if mode == "renew":
                fault.write_text("")
            self.server.refresh_count += 1
            return self.send(200, {"accessToken": TOKEN, "refreshToken": f"{self.server.refresh_count:064x}"})
        if path == "/api/v1/app-info" and self.command == "GET":
            if mode == "app_info_error":
                return self.send(503, {})
            if mode == "app_info_bad_json":
                return self.send(200, b'{"version":', "text/plain")
            versions = {"app_info_old": "3.12.0", "app_info_new": "3.14.0", "app_info_invalid": "unknown"}
            features = ["half-star-ratings", "book-merge"]
            if mode != "app_info_missing":
                features.append("reading-progress")
            return self.send(200, {"version": versions.get(mode, "3.13.0"), "features": features,
                                   "updateAvailable": None, "latestVersion": None, "maxUploadSizeMb": 100})
        if self.headers.get("Authorization") != f"Bearer {TOKEN}":
            return self.send(401, {"message": "Unauthorized"})
        if mode in ("expired", "renew", "always401", "relogin"):
            return self.send(401, {"message": "Expired session"})
        if mode == "slow_refresh" and path.endswith("/download"):
            return self.send(401, {"message": "Expired session"})
        if mode.startswith("book_file_policy_") and path in ("/api/v1/books/query", "/api/v1/books/1"):
            case = mode.removeprefix("book_file_policy_")
            file = {"id": 101, "format": "EPUB", "role": "primary"}
            sizes = {"null": None, "negative": -1, "fraction": 1.5, "string": "42", "zero": 0,
                     "limit": 100 * 1024 * 1024, "over": 100 * 1024 * 1024 + 1}
            if case in sizes:
                file["sizeBytes"] = sizes[case]
            if case == "unknown":
                file["format"] = "unknown"
            if case == "different_format":
                file["format"] = "FB2"
            if case == "supplementary":
                file["role"] = "supplementary"
            if case == "second":
                file["id"] = 102
            if case in ("stream_limit", "stream_over"):
                file.update(id=205, format="m4b")
            book = {"id": 1, "title": "File policy", "authors": [], "hasCover": False,
                    "files": [] if case == "empty" else [file]}
            if case == "duplicate":
                book["files"].append(dict(file, role="supplementary"))
            if path.endswith("/query"):
                return self.send(200, {"items": [book], "total": 1, "page": 0, "size": 10})
            return self.send(200, book)
        if mode in ("book_file_policy_stream_limit", "book_file_policy_stream_over") and path == "/api/v1/books/files/205/download" and self.command == "GET":
            over = mode.endswith("_over")
            chunk = (b"B" if over else b"A") * (1024 * 1024)
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(100 * len(chunk) + int(over)))
            self.end_headers()
            try:
                for _ in range(100):
                    self.wfile.write(chunk)
                if over:
                    self.wfile.write(b"B")
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        thumbnail = re.fullmatch(r"/api/v1/books/([1-3])/thumbnail", path)
        if thumbnail and self.command == "GET":
            if mode == "hold_cover" and thumbnail[1] == "1":
                fault.write_text("cover_waiting")
                deadline = time.monotonic() + 10
                while fault.read_text().strip() == "cover_waiting" and time.monotonic() < deadline:
                    time.sleep(0.01)
            if thumbnail[1] == "3" or (mode in ("cover_removed", "cover_404") and thumbnail[1] == "1"):
                return self.send(404, {"message": "No cover"})
            return self.send(200, cover(4 if mode == "cover_changed" and thumbnail[1] == "1" else int(thumbnail[1])), "image/png")
        if mode == "error":
            return self.send(503, {"message": "Simulated outage"})
        if path == "/api/v1/collections" and self.command == "GET":
            if mode == "bad_collections":
                return self.send(200, {"items": COLLECTIONS})
            if mode == "collections_without_media_type":
                return self.send(200, [{key: value for key, value in item.items() if key != "mediaType"}
                                       for item in COLLECTIONS if item["mediaType"] == "books"])
            return self.send(200, COLLECTIONS)
        collection = re.fullmatch(r"/api/v1/collections/(\d+)/books", path)
        if collection and self.command == "GET":
            params = parse_qs(self.path.partition("?")[2])
            page, size = int(params.get("page", ["0"])[0]), int(params.get("size", ["10"])[0])
            if int(collection[1]) not in (11, 12, 13):
                return self.send(404, {})
            books = library_books() if collection[1] == "12" else library_books()[:1]+library_books()[2:3] if collection[1] == "11" else []
            if mode == "encoded_search":
                books = [dict(book, title="C++ + пробел % %2B & ? # =") for book in books]
            q = params.get("q", [""])[0].casefold()
            books = [book for book in books if q in (book["title"]+" "+" ".join(book["authors"])).casefold()]
            if mode == "encoded_search":
                books = [dict(book, title=params.get("q", [""])[0]) for book in books]
            return self.book_page(mode, books, page, size)
        detail = re.fullmatch(r"/api/v1/books/(\d+)", path)
        if detail and self.command == "GET":
            if mode == "detail_error":
                return self.send(503, {})
            book_id = int(detail[1])
            if book_id == 1 and mode == "book_missing":
                return self.send(404, {})
            if book_id == 1 and mode in MERGES:
                return self.send(404, {"errorCode": "BOOK_MERGED", "errorMeta": {"targetBookId": 77}})
            merged = book_id == 77 and mode in MERGES
            books = [book for book in library_books() if book["id"] == (1 if merged else book_id)]
            if not books:
                return self.send(404, {})
            book = dict(books[0], authors=[{"id": 1, "name": "Локальный стенд", "sortName": None}],
                        description="<p>Аннотация книги. <b>Выбор формата</b> сохраняет остальные загрузки.</p><p>Второй абзац.</p>",
                        subtitle="Проверка подробностей", publisher="Тестовое издательство", publishedYear=2026,
                        language="ru", pageCount=240, isbn13="9780000000000", libraryName="Тестовая библиотека",
                        genres=["Научная фантастика"], tags=["Тест"], rating=4, personalNote="Личная заметка из BookOrbit",
                        collections=[{"id": 11, "name": "К прочтению"}],
                        seriesName="Проверка серии", seriesIndex="2.5")
            if book_id == 1 and mode in RATINGS:
                book.update(RATINGS[mode])
            if merged:
                files = book["files"][1:]
                if mode != "book_merged_missing":
                    files.append(book["files"][0])
                book.update(id=77, title="Merged book", files=files)
            # The basic catalog exposes EPUB 102, whereas the richer fixture
            # has PDF 204. Keep detail metadata consistent for basic repair tests.
            if book["id"] == 2 and mode != "features":
                book["files"] = list(BOOKS[1]["files"]) + [dict(entry, role="content") for entry in book["files"]]
            if mode == "long_ui":
                book.update(title="Очень длинное название книги "*20, authors=[{"name":"Автор с длинным именем "+str(i)} for i in range(8)],
                            genres=["Жанр "+str(i) for i in range(50)], publisher="Длинное издательство "*20)
            if book_id == 1 and (raw := alternate_file(mode)) is not None:
                book["files"] = [dict(entry, sizeBytes=len(raw)) if entry["id"] == 101 else entry for entry in book["files"]]
            if mode == "record_patch":
                book["serverOnly"] = "outside offline schema"
                book["files"] = [dict(entry, serverOnly=True) for entry in book["files"]]
            book.pop("readingProgress", None)  # Real detail API has no book-level percentage.
            if any(entry["id"] in self.server.progress for entry in book["files"]):
                book["readStatus"] = {"status": "reading"}
            if mode in ("completed_without_cfi", "completed_without_progress") and book["id"] == 1:
                book["readStatus"] = {"status": "read"}
            if mode == "bad_files":
                book["files"] = [{"id": 201, "format": "../pdf", "role": "primary", "sizeBytes": 1}]
            return self.send(200, book)
        extra = re.fullmatch(r"/api/v1/books/files/(20[1-5])/download", path)
        if extra and self.command == "GET":
            fmt, raw = EXTRA_FILES[int(extra[1])]
            if mode == "invalid_content": raw = b"x"*len(raw)
            if fmt == "pdf":
                if mode == "pdf_padding": raw = b"%PDF-" + b" " * (len(raw) - 5)
                if mode == "pdf_bad_xref": raw = raw.replace(b"\nxref\n", b"\nxxxx\n")
                if mode == "pdf_truncated": raw = raw[:-12]
                if mode == "pdf_revised": raw = raw.replace(b"PDF test", b"PDF edit")
                if mode == "pdf_updated": raw = raw.replace(b"PDF test", b"PDF next")
            return self.send(200, raw, {"pdf":"application/pdf", "fb2":"application/xml", "epub":"application/epub+zip"}.get(fmt, "application/octet-stream"))
        if path == "/api/v1/books/query" and self.command == "POST":
            if mode == "malformed":
                return self.send(200, b'{"items":', "text/plain")
            page, size = body.get("pagination", {}).get("page"), body.get("pagination", {}).get("size")
            if type(page) is not int or page < 0 or type(size) is not int or not 1 <= size <= 100:
                return self.send(400, {"message": "Invalid pagination"})
            query = body.get("q", "")
            if not isinstance(query, str) or len(query) > 200:
                return self.send(400, {"message": "Invalid query"})
            query = query.casefold()
            catalog = library_books() if mode in ("features", "tabs_remove_anchor") or mode.startswith("page_shrink") else BOOKS
            items = [dict(book) for book in catalog if query in book["title"].casefold()]
            if mode in RATINGS:
                for book in items:
                    if book["id"] == 1:
                        book.update(RATINGS[mode])
            if mode == "record_patch":
                items = [{"id": 1, "files": BOOKS[0]["files"], "readingProgress": None, "serverOnly": True}]
            if mode == "tabs_remove_anchor":
                items = [book for book in items if book["id"] != 17]
            if mode == "cover_removed":
                for book in items:
                    if book["id"] == 1:
                        book["hasCover"] = False
            if mode == "cover_changed":
                for book in items:
                    if book["id"] == 1:
                        book["coverVersion"] = "2"
            if mode in ("cover_unknown", "cover_404"):
                for book in items:
                    if book["id"] == 1:
                        book.pop("coverVersion", None)
            return self.book_page(mode, items, page, size)
        if path == PROGRESS:
            if self.command == "GET":
                return self.read_progress(mode, fault)
            if self.command == "PUT" and self.path == path:
                return self.write_progress(mode, fault, body)
        match = re.fullmatch(r"/api/v1/books/files/(10[1-3])/download", path)
        if match and self.command == "GET":
            if mode == "missing_remote" and match[1] == "101":
                return self.send(404, {})
            if mode == "html_error" and match[1] == "101":
                return self.send(200, b"<html>Login required</html>", "text/html")
            raw = epub(9 if mode in ("changed", "book_merged_changed") and match[1] == "101" else int(match[1])-100)
            if match[1] == "101":
                raw = alternate_file(mode) or raw
            if mode == "slow":
                self.send_response(200)
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                try:
                    for offset in range(0, len(raw), 256):
                        self.wfile.write(raw[offset:offset+256])
                        self.wfile.flush()
                        time.sleep(0.05)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return
            if mode == "truncated":
                self.send_response(200)
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw[:100])
                self.close_connection = True
                return
            return self.send(200, raw, "application/epub+zip")
        return self.send(404, {"message": "Route not implemented by local fixture"})

    def read_progress(self, mode, fault):
        match = re.fullmatch(r"(fileId|bookId)=([1-9]\d*)", self.path.partition("?")[2])
        if not match:
            return self.send(400, {})
        if mode == "audit_read401":
            fault.write_text("")
            return self.send(401, {})
        if mode in ("slow_progress", "confirm_wait"):
            time.sleep(0.4)
        if mode == "confirm_error":
            return self.send(503, {})
        number = int(match[2])
        if match[1] == "bookId":
            merged = number == 77 and mode in MERGES
            book = next((book for book in library_books() if book["id"] == (1 if merged else number)), None)
            if not book:
                return self.send(404, {})
            # Return the primary file last to catch code that assumes the first item is primary.
            ids = [file["id"] for file in sorted(book["files"], key=lambda entry: entry["role"] == "primary")]
            if merged and mode == "book_merged_missing":
                ids.remove(101)
            if number == 2 and mode != "features":
                ids.append(102)
        else:
            ids = [number]
            self.prepare_progress(number, mode, fault)
        items = [self.server.progress.get(file_id, progress_entry(file_id)) for file_id in ids]
        if mode == "fb2_boundary" and ids == [202]:
            # Only this response points into the gap between the title and the paragraph.
            items = [progress_entry(202, "epubcfi(/6/2!/4/2/3:0)", 20)]
        if mode == "progress_wrong_file":
            items[0] = dict(items[0], fileId=9999)
        if mode == "progress_bad_entry":
            items[0] = dict(items[0], text={k: v for k, v in items[0]["text"].items() if k != "updatedAt"})
        if mode == "progress_missing":
            items = []
        return self.send(200, {"items": items})

    def prepare_progress(self, file_id, mode, fault):
        progress = self.server.progress
        at = re.fullmatch(r"(?:record_)?progress_at_(\d+)(_seconds)?", mode)
        if at:
            progress[file_id] = progress_entry(file_id, f"epubcfi(/6/2!/4/{at[1]}/1)", 40,
                                               seconds=12.5 if at[2] else None)
        elif mode in ("progress_remote", "progress_other", "confirm_changed_get"):
            offset = {"progress_remote": 62, "progress_other": 82, "confirm_changed_get": 88}[mode]
            progress[file_id] = progress_entry(file_id, f"epubcfi(/6/2!/4/{offset}/1)", 50 if offset == 88 else 40)
            fault.write_text("")
        elif mode == "progress_metadata":
            progress[file_id]["updatedAt"] = next_time(progress[file_id])
            fault.write_text("")
        elif mode == "progress_percentage_zero":
            progress[file_id]["percentage"] = 0
            fault.write_text("")
        elif mode == "fb2_remote" and file_id == 202:
            progress[file_id] = progress_entry(file_id, "epubcfi(/6/2!/4/2/2/2/1:0)", 0)
            progress[101] = progress_entry(101, "epubcfi(/6/2!/4/62/1)", 63)
        elif mode == "fb2_restore" and file_id == 202:
            progress[file_id] = progress_entry(file_id, "epubcfi(/6/2!/4/2/4/1:4)", 45)
        elif mode == "progress_range":
            progress[file_id] = progress_entry(file_id, "epubcfi(/6/2!/4,/42/1:0,/48/1:20)", 25)
            fault.write_text("")
        elif mode == "progress_page":
            current = progress.get(file_id, progress_entry(file_id))
            progress[file_id] = progress_entry(file_id, current["text"]["cfi"], current["percentage"], page=37)
            fault.write_text("")
        elif mode == "progress_page_conflict":
            progress[file_id] = progress_entry(file_id, "epubcfi(/6/2!/4/82/1)", 40, page=37)
            fault.write_text("")
        elif mode == "progress_without_cfi" or (mode == "completed_without_cfi" and file_id == 101):
            progress[file_id] = progress_entry(file_id, None, 25)
        elif mode == "progress_empty" or (mode == "completed_without_progress" and file_id == 101):
            progress.pop(file_id, None)
            if mode == "progress_empty":
                fault.write_text("")

    def write_progress(self, mode, fault, body):
        if mode == "reject_put_before_save":
            return self.send(503, {})
        writes = body.get("writes")
        if (set(body) != {"writes"} or not isinstance(writes, list) or not 1 <= len(writes) <= 25
                or not all(valid_text_write(write) for write in writes)
                or len({write["fileId"] for write in writes}) != len(writes)):
            return self.send(400, {})
        results = []
        for index, write in enumerate(writes):
            file_id = write["fileId"]
            current = self.server.progress.get(file_id, progress_entry(file_id))
            raced = mode == "progress_superseded" or (mode == "progress_mixed" and index % 2)
            if raced:
                current = progress_entry(file_id, "epubcfi(/6/2!/4/88/1)", 50, stamp=next_time(current))
            if raced or (current["updatedAt"] and server_time(current["updatedAt"]) > server_time(write["editedAt"])):
                status = "superseded"
            else:
                status = "saved"
                stamp = next_time(current)
                current = dict(current, percentage=write["percentage"], updatedAt=stamp,
                               text=dict(write["text"], updatedAt=stamp))
            self.server.progress[file_id] = current
            results.append({"fileId": file_id, "status": status, "progress": current})
        if mode in ("uncertain_put", "lost_put_response"):
            fault.write_text("confirm_error")
            if mode == "lost_put_response":
                self.close_connection = True
                self.connection.shutdown(2)
                self.connection.close()
                return
            return self.send(503, {})
        if mode == "progress_incomplete":
            results.pop()
        if mode == "progress_saved_mismatch":
            first = results[0]["progress"]
            results[0]["progress"] = dict(first, text=dict(first["text"], cfi="epubcfi(/6/2!/4/88/1)"))
        follow_up = {"slow_confirm": "confirm_wait", "confirm_changed": "confirm_changed_get",
                     "audit_confirm401": "audit_read401"}
        if mode in follow_up:
            fault.write_text(follow_up[mode])
        return self.send(200, {"results": results})

    def do_GET(self):
        self.route({})

    def do_POST(self):
        self.route_json()

    def do_PUT(self):
        self.route_json()

    def route_json(self):
        try:
            size = int(self.headers.get("Content-Length", "0"))
            if not 0 < size <= 65536:
                raise ValueError("Invalid size")
            body = json.loads(self.rfile.read(size))
            if not isinstance(body, dict):
                raise ValueError("Expected object")
        except (ValueError, UnicodeError):
            return self.send(400, {"message": "Invalid JSON body"})
        self.route(body)


def make_server(host="127.0.0.1", port=8765, fault_file=None):
    server = ThreadingHTTPServer((host, port), Handler)
    server.fault_file = fault_file
    server.refresh_count = 0
    server.progress = {}
    server.progress_writes = []
    server.count_lock = Lock()
    server.counts = {}
    server.request_order = []
    server.count_file = fault_file.with_name("requests.json") if fault_file else None
    return server


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--fault-file", type=Path)
    args = parser.parse_args()
    with make_server(args.host, args.port, args.fault_file) as server:
        print(f"LOCAL FIXTURE http://{args.host}:{server.server_port}; demo / demo", flush=True)
        server.serve_forever()
