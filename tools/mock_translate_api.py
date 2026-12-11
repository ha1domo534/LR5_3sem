#!/usr/bin/env python3
"""Локальная имитация MyMemory Translate API для проверки без выхода в интернет.

    python3 tools/mock_translate_api.py [порт]      (по умолчанию 8765)
    TRANSLATE_API_URL=http://127.0.0.1:8765 ./build/translator --engine api

Отвечает тем же JSON, что и настоящий сервис. Перевод условный: «[ru] текст».
Каждый третий запрос получает 503, чтобы было видно работу RetryDecorator.
Запросы длиннее 500 байт отклоняются, как у бесплатного тарифа.
"""
import json
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

COUNTER = {"n": 0}


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        url = urlparse(self.path)
        if url.path != "/get":
            self.send_error(404)
            return
        query = parse_qs(url.query)
        text = query.get("q", [""])[0]
        pair = query.get("langpair", [""])[0]
        COUNTER["n"] += 1
        if COUNTER["n"] % 3 == 0:
            self.reply(503, {"responseStatus": 503, "responseDetails": "SERVICE BUSY"})
            return
        if len(text.encode()) > 500:
            self.reply(200, {"responseData": {"translatedText": ""}, "responseStatus": 403,
                             "responseDetails": "QUERY LENGTH LIMIT EXCEEDED. MAX ALLOWED QUERY : 500 CHARS"})
            return
        target = pair.split("|")[-1]
        self.reply(200, {"responseData": {"translatedText": f"[{target}] {text}", "match": 1},
                         "responseStatus": 200, "responseDetails": ""})

    def reply(self, status, payload):
        body = json.dumps(payload, ensure_ascii=True).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, fmt, *args):
        sys.stderr.write("mock: " + (fmt % args) + "\n")


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8765
    print(f"Mock Translate API: http://127.0.0.1:{port}", flush=True)
    ThreadingHTTPServer(("127.0.0.1", port), Handler).serve_forever()
