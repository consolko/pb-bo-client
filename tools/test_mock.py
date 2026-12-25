"""Run with python3 tools/test_mock.py. No third-party packages."""
from contextlib import contextmanager
import io
from http.client import RemoteDisconnected
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import threading
import unittest
from urllib.error import HTTPError
from urllib.request import Request, urlopen
import zipfile

from mock_bookorbit import make_server, epub, TOKEN
from fixture_position import resolve


@contextmanager
def local_api():
    with tempfile.TemporaryDirectory() as directory:
        fault = Path(directory)/"fault"
        server = make_server(port=0, fault_file=fault)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()

        def request(path, data=None, token=TOKEN, method=None):
            req = Request(f"http://127.0.0.1:{server.server_port}/api/v1/{path}", method=method,
                          data=json.dumps(data).encode() if data is not None else None,
                          headers={"Content-Type": "application/json", "Authorization": f"Bearer {token}"})
            return urlopen(req, timeout=3)

        try:
            yield request, fault
        finally:
            server.shutdown()
            server.server_close()
            thread.join()


def text_write(file_id, edited_at="1970-01-01T00:00:00.000Z", offset=22):
    return {"fileId": file_id, "kind": "text", "percentage": 20, "editedAt": edited_at,
            "text": {"cfi": f"epubcfi(/6/2!/4/{offset}/1)", "page": None}}


class FixtureTest(unittest.TestCase):
    def test_position_reader_uses_read_only_wal(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/"reader.db"
            with sqlite3.connect(path) as writer:
                writer.execute("PRAGMA journal_mode=WAL")
                writer.executescript("CREATE TABLE folders(id INTEGER, name TEXT); CREATE TABLE files(id INTEGER, folder_id INTEGER, filename TEXT, book_id INTEGER); CREATE TABLE books_settings(bookid INTEGER, profileid INTEGER, position TEXT, position_ts INTEGER, cpage INTEGER, npage INTEGER, opentime INTEGER);")
                writer.execute("INSERT INTO folders VALUES(1, '/books')")
                writer.execute("INSERT INTO files VALUES(1, 1, '101.epub', 2)")
                writer.execute("INSERT INTO books_settings VALUES(2, 1, 'known-cfi', 1, 1, 20, 1)")
                writer.commit()
                result = subprocess.run([sys.executable, str(Path(__file__).with_name("inspect_position.py")), str(path), "--filename", "101.epub"],
                                        capture_output=True, text=True, check=True)
                self.assertEqual(json.loads(result.stdout)[0]["position"], "known-cfi")
                with sqlite3.connect(path.resolve().as_uri()+"?mode=ro", uri=True) as reader:
                    with self.assertRaises(sqlite3.OperationalError):
                        reader.execute("DELETE FROM files")

    def test_observed_fixture_positions(self):
        first = resolve(epub(1), "pbr:/webkit?##epubcfi(/6/2!/4/14/1:65)")
        self.assertEqual(first["paragraph"], "p6")
        self.assertTrue(first["after"].startswith("на PocketBook."))
        self.assertEqual(resolve(epub(1), "epubcfi(/6/2!/4/20/1)")["paragraph"], "p9")
        self.assertEqual(resolve(epub(1), "epubcfi(/6/2!/4/26/1)")["paragraph"], "p12")
        for invalid in ("epubcfi(/6/2!/4/3/1)", "epubcfi(/6/2!/4/26/1:9999)",
                        "epubcfi(/6/4!/4/26/1)", "epubcfi(/6/2!/4/26[p12]/1)"):
            with self.assertRaises(ValueError):
                resolve(epub(1), invalid)

    def test_contract_and_failures(self):
        with local_api() as (request, fault):
            with request("auth/login", {"username": "demo", "password": "demo", "clientKind": "native"}) as response:
                self.assertEqual(json.load(response)["accessToken"], TOKEN)
            query = {"sort": [], "pagination": {"page": 0, "size": 2}}
            with request("books/query", query) as response:
                result = json.load(response)
            self.assertEqual(result["total"], 3)
            self.assertEqual(len(result["items"]), 2)
            self.assertIsInstance(result["items"][0]["authors"][0], str)
            with request("books/2") as response:
                detail = json.load(response)
            self.assertIn(102, [entry["id"] for entry in detail["files"]])
            with request("books/files/101/download") as response:
                data = response.read()
            self.assertEqual(data, epub(1))
            with zipfile.ZipFile(io.BytesIO(data)) as archive:
                self.assertEqual(archive.namelist()[0], "mimetype")
                self.assertEqual(archive.read("mimetype"), b"application/epub+zip")
                self.assertIn(b'p80', archive.read("chapter.xhtml"))
            with self.assertRaises(HTTPError) as error:
                request("books/query", query, token="wrong")
            self.assertEqual(error.exception.code, 401)
            fault.write_text("error")
            with self.assertRaises(HTTPError) as error:
                request("books/query", query)
            self.assertEqual(error.exception.code, 503)
            fault.write_text("malformed")
            with request("books/query", query) as response:
                with self.assertRaises(ValueError):
                    json.load(response)

    def test_catalog_limits_ratings_and_merges(self):
        with local_api() as (request, fault):
            query = {"pagination": {"page": 0, "size": 10}}
            with request("books/query", dict(query, q="я"*200)) as response:
                self.assertEqual(json.load(response)["items"], [])
            with self.assertRaises(HTTPError) as error:
                request("books/query", dict(query, q="я"*201))
            self.assertEqual(error.exception.code, 400)
            for mode, rating, exact in [("rating_half", 5, 4.5), ("rating_whole", 3, "missing"),
                                        ("rating_fallback", 2, None), ("rating_clear", None, None)]:
                fault.write_text(mode)
                with request("books/query", query) as response:
                    first = json.load(response)["items"][0]
                with request("books/1") as response:
                    detail = json.load(response)
                for book in (first, detail):
                    self.assertEqual(book["rating"], rating)
                    self.assertEqual(book.get("ratingExact", "missing"), exact)
            for mode in ("book_missing", "book_merged", "book_merged_missing", "book_merged_changed"):
                fault.write_text(mode)
                with self.assertRaises(HTTPError) as error:
                    request("books/1")
                self.assertEqual(error.exception.code, 404)
                reason = json.load(error.exception)
                if mode == "book_missing":
                    self.assertNotIn("errorCode", reason)
                    continue
                self.assertEqual(reason, {"errorCode": "BOOK_MERGED", "errorMeta": {"targetBookId": 77}})
                with request("books/77") as response:
                    merged = json.load(response)
                self.assertEqual(merged["id"], 77)
                ids = [file["id"] for file in merged["files"]]
                self.assertNotEqual(ids[0], 101)
                self.assertEqual(101 in ids, mode != "book_merged_missing")
                with request("books/files/101/download") as response:
                    data = response.read()
                self.assertEqual(len(data), len(epub(1)))
                self.assertEqual(data == epub(1), mode != "book_merged_changed")

    def test_server_features_after_login_and_refresh(self):
        with local_api() as (request, fault):
            for mode, version, supported in [("app_info_old", "3.12.0", True), ("app_info_missing", "3.13.0", False),
                                              ("app_info_new", "3.14.0", True), ("app_info_invalid", "unknown", True),
                                              ("audit_put401", "3.13.0", True), ("", "3.13.0", True)]:
                fault.write_text(mode)
                with request("auth/login", {"username": "demo", "password": "demo", "clientKind": "native"}) as response:
                    refresh = json.load(response)["refreshToken"]
                with request("app-info") as response:
                    info = json.load(response)
                self.assertEqual(info["version"], version)
                self.assertEqual("reading-progress" in info["features"], supported)
                with request("auth/refresh", {"refreshToken": refresh}) as response:
                    self.assertIn("accessToken", json.load(response))
                with request("app-info") as response:
                    self.assertEqual(json.load(response), info)
            fault.write_text("app_info_error")
            with self.assertRaises(HTTPError) as error:
                request("app-info")
            self.assertEqual(error.exception.code, 503)

    def test_progress_get_put_and_races(self):
        with local_api() as (request, fault):
            def read():
                with request("reading-progress?fileId=101") as response:
                    entry, = json.load(response)["items"]
                    return entry

            def write(value):
                with request("reading-progress", {"writes": [value]}, method="PUT") as response:
                    result, = json.load(response)["results"]
                    self.assertEqual(result["fileId"], 101)
                    return result

            for query in ("", "?fileId=101&bookId=1", "?fileId=0", "?fileId=101&fileId=102"):
                with self.assertRaises(HTTPError) as error:
                    request("reading-progress" + query)
                self.assertEqual(error.exception.code, 400)
            empty = read()
            self.assertEqual(empty, {"fileId": 101, "percentage": 0, "updatedAt": None, "koreader": None,
                                     "text": {"cfi": None, "page": None, "updatedAt": None},
                                     "narration": {"seconds": None, "fragment": None, "sectionIndex": None,
                                                   "percentage": None, "updatedAt": None},
                                     "kobo": {"source": None, "type": None, "value": None, "contentPercent": None}})
            first = write(text_write(101))
            self.assertEqual(first["status"], "saved")
            seen = read()
            self.assertEqual(first["progress"], seen)
            self.assertEqual(seen["text"]["cfi"], text_write(101)["text"]["cfi"])
            self.assertEqual(seen["updatedAt"], seen["text"]["updatedAt"])
            self.assertTrue(seen["updatedAt"].endswith("Z"))
            with request("reading-progress?bookId=1") as response:
                items = json.load(response)["items"]
            self.assertEqual([entry["fileId"] for entry in items], [201, 202, 203, 205, 900, 101])
            self.assertEqual(items[-1], seen)
            self.assertEqual(items[1], dict(empty, fileId=202))
            same_time = write(text_write(101, seen["updatedAt"], 24))
            self.assertEqual(same_time["status"], "saved")
            stale = write(text_write(101, seen["updatedAt"], 26))
            self.assertEqual(stale["status"], "superseded")
            self.assertEqual(stale["progress"], same_time["progress"])
            self.assertEqual(read(), same_time["progress"])
            fault.write_text("progress_superseded")
            raced = write(text_write(101, same_time["progress"]["updatedAt"], 28))
            self.assertEqual(raced["status"], "superseded")
            self.assertEqual(raced["progress"]["text"]["cfi"], "epubcfi(/6/2!/4/88/1)")
            self.assertEqual(read(), raced["progress"])
            fault.write_text("progress_empty")
            self.assertEqual(read(), empty)
            self.assertEqual(write(text_write(101))["status"], "saved")
            self.assertEqual(read()["text"]["cfi"], text_write(101)["text"]["cfi"])

    def test_batch_contract(self):
        with local_api() as (request, fault):
            def put(writes):
                with request("reading-progress", {"writes": writes}, method="PUT") as response:
                    return json.load(response)["results"]

            writes = [text_write(i) for i in range(101, 127)]
            invalid = [[], writes, [writes[0], writes[0]], [dict(writes[0], kind="narration")],
                       [dict(writes[0], percentage=True)], [dict(writes[0], fileId=0)],
                       [dict(writes[0], editedAt="bad")], [{k: v for k, v in writes[0].items() if k != "editedAt"}],
                       [dict(writes[0], text={"cfi": "x"*2001, "page": None})]]
            for batch in invalid:
                with self.assertRaises(HTTPError) as error:
                    put(batch)
                self.assertEqual(error.exception.code, 400)
            fault.write_text("progress_mixed")
            results = put(writes[:25])
            self.assertEqual([result["fileId"] for result in results], list(range(101, 126)))
            for index, result in enumerate(results):
                self.assertEqual(result["status"], "superseded" if index % 2 else "saved")
                self.assertEqual(result["progress"]["fileId"], result["fileId"])
                wanted = text_write(101, offset=88 if index % 2 else 22)["text"]["cfi"]
                self.assertEqual(result["progress"]["text"]["cfi"], wanted)
            self.assertEqual(json.loads(fault.with_name("progress-writes.json").read_text())[-1], {"writes": writes[:25]})
            fault.write_text("progress_incomplete")
            self.assertEqual(put([writes[-1]]), [])
            with request("reading-progress?fileId=126") as response:
                self.assertEqual(json.load(response)["items"][0]["text"]["cfi"], writes[-1]["text"]["cfi"])

    def test_uncertain_writes(self):
        with local_api() as (request, fault):
            stamp = "1970-01-01T00:00:00.000Z"
            for index, mode in enumerate(("uncertain_put", "lost_put_response")):
                progress = text_write(101, stamp, 22 + 2 * index)
                fault.write_text(mode)
                with self.assertRaises(HTTPError if mode == "uncertain_put" else RemoteDisconnected):
                    request("reading-progress", {"writes": [progress]}, method="PUT")
                self.assertEqual(fault.read_text(), "confirm_error")
                with self.assertRaises(HTTPError) as error:
                    request("reading-progress?fileId=101")
                self.assertEqual(error.exception.code, 503)
                fault.write_text("")
                with request("reading-progress?fileId=101") as response:
                    entry, = json.load(response)["items"]
                self.assertEqual(entry["text"]["cfi"], progress["text"]["cfi"])
                stamp = entry["updatedAt"]
                self.assertEqual(json.loads(fault.with_name("request-order.json").read_text())[-3:], [
                    "PUT /api/v1/reading-progress", "GET /api/v1/reading-progress?fileId=101",
                    "GET /api/v1/reading-progress?fileId=101"])
            fault.write_text("audit_put401")
            with self.assertRaises(HTTPError) as error:
                request("reading-progress", {"writes": [text_write(101, stamp)]}, method="PUT")
            self.assertEqual(error.exception.code, 401)
            self.assertEqual(len(json.loads(fault.with_name("progress-writes.json").read_text())), 3)
            with request("auth/refresh", {"refreshToken": "0"*64}) as response:
                self.assertIn("accessToken", json.load(response))
            with request("reading-progress?fileId=101") as response:
                self.assertEqual(json.load(response)["items"][0]["text"]["cfi"], "epubcfi(/6/2!/4/82/1)")


if __name__ == "__main__":
    unittest.main()
