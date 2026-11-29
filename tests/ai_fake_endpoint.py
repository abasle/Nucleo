#!/usr/bin/env python3
"""A fake of mff-ai's internal endpoint for Nucleo's AI link (contract: docs/ai-link.md §5), for tests only.

    tests/ai_fake_endpoint.py PORT TOKEN_FILE LOG_FILE

POST /api/ai/internal/complete and GET /api/ai/internal/status, Bearer token from TOKEN_FILE. Every request is
logged to LOG_FILE (JSON lines; image data replaced by its size). Behaviour is driven by markers in guard_text:
UNSAFE -> 422 guard_refused; BUSY -> 503 busy once per request_id; BADJSON -> invalid JSON on the first try;
NUM_UNSUPPORTED -> a number not in the context; SLOW -> 3 s delay. POST /fake/mode {"no_vision": bool}.
"""
import base64, json, re, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PORT, TOKEN, LOG = int(sys.argv[1]), open(sys.argv[2]).read().strip(), sys.argv[3]
mode = {"no_vision": False}
seen_busy = set()
lock = threading.Lock()
PURPOSE = re.compile(r"^nucleo:[A-Za-z0-9._@-]{1,80}$")
IDS = re.compile(r"^[A-Za-z0-9._:@/-]{1,200}$")


def log(entry):
    with lock, open(LOG, "a") as f:
        f.write(json.dumps(entry) + "\n")


def strip_images(body):
    out = json.loads(json.dumps(body))
    for m in out.get("messages", []):
        if isinstance(m.get("content"), list):
            for p in m["content"]:
                if p.get("type") == "image_url":
                    url = p["image_url"]["url"]
                    head, data = url.split(",", 1)
                    raw = base64.b64decode(data)
                    p["image_url"] = {"type": head, "bytes": len(raw), "png_size": png_size(raw)}
    return out


def png_size(raw):
    if raw[:8] == b"\x89PNG\r\n\x1a\n":
        return [int.from_bytes(raw[16:20], "big"), int.from_bytes(raw[20:24], "big")]
    if raw[:3] == b"\xff\xd8\xff":  # JPEG: find the SOF0/SOF2 marker
        i = 2
        while i < len(raw) - 9:
            if raw[i] != 0xFF:
                i += 1
                continue
            marker = raw[i + 1]
            if marker in (0xC0, 0xC1, 0xC2):
                return [int.from_bytes(raw[i + 7:i + 9], "big"), int.from_bytes(raw[i + 5:i + 7], "big")]
            i += 2 + int.from_bytes(raw[i + 2:i + 4], "big")
    return None


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def answer(self, status, obj, headers=None):
        data = json.dumps(obj).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def err(self, status, code, msg, details=None, headers=None):
        self.answer(status, {"error": {"code": code, "message": msg, "details": details or {}}}, headers)

    def authed(self):
        return self.headers.get("Authorization") == "Bearer " + TOKEN

    def do_GET(self):
        ok = self.authed()
        log({"path": self.path, "auth": ok})
        if not ok:
            return self.err(401, "unauthorized", "no or wrong token")
        if self.path == "/api/ai/internal/status":
            kinds = ["text"] if mode["no_vision"] else ["text", "vision"]
            return self.answer(200, {"model": "qwen", "kinds": kinds, "switching": False, "lane": {"running": 0, "waiting": 0, "max": 2}})
        self.err(404, "not_found", "no such path")

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
        if self.path == "/fake/mode":
            mode.update(body)
            return self.answer(200, mode)
        ok = self.authed()
        log({"path": self.path, "auth": ok, "body": strip_images(body)})
        if not ok:
            return self.err(401, "unauthorized", "no or wrong token")
        if self.path != "/api/ai/internal/complete":
            return self.err(404, "not_found", "no such path")
        for f in ("purpose", "user", "job", "request_id", "model", "messages", "guard_text", "max_tokens", "wait_s"):
            if f not in body:
                return self.err(400, "bad_request", f"{f} is required", {"field": f})
        if not PURPOSE.match(body["purpose"]) or not IDS.match(body["job"]) or not IDS.match(body["request_id"]):
            return self.err(400, "bad_request", "purpose, job or request_id malformed", {"field": "purpose"})
        if body["messages"][0]["role"] != "system" or body["max_tokens"] > 16384:
            return self.err(400, "bad_request", "messages or max_tokens", {"field": "messages"})
        g = body["guard_text"]
        if "SLOW" in g:
            time.sleep(3)
        if "UNSAFE" in g:
            return self.err(422, "guard_refused", "refused by the guard", {"stage": "question", "categories": ["Violent"]})
        kind = body["model"]["kind"]
        if kind == "vision" and mode["no_vision"]:
            return self.err(409, "model_unavailable", "the loaded model has no vision", {"loaded": "deepseek", "kind": "vision"})
        if "BUSY" in g:
            with lock:
                first = body["request_id"] not in seen_busy
                seen_busy.add(body["request_id"])
            if first:
                return self.err(503, "busy", "waited too long", {"retry_after_s": 1, "reason": "waited"}, {"Retry-After": "1"})
        user_text = ""
        images = []
        for m in body["messages"]:
            if m["role"] != "user":
                continue
            if isinstance(m["content"], str):
                user_text += m["content"]
            else:
                for p in m["content"]:
                    if p["type"] == "text":
                        user_text += p["text"]
                        mm = re.match(r"Image (\d+) ", p["text"])
                        if mm:
                            images.append(int(mm.group(1)))
        retried = any(m["role"] == "assistant" for m in body["messages"])
        if body.get("json"):
            if "BADJSON" in g and not retried:
                text = "this is not JSON"
            elif kind == "vision":
                text = json.dumps({"images": [{"image": n, "description": "A fake description.", "category": "clear", "confidence": "low"} for n in images]})
            else:
                text = json.dumps({"ok": True})
        else:
            text = "The job is described in [C1]."
            if "NUM_UNSUPPORTED" in g:
                text += " It used 987.654 units [C1]."
        self.answer(200, {"text": text, "model": "qwen", "finish_reason": "stop",
                          "tokens": {"in": len(user_text) // 4 + 10, "out": len(text) // 4 + 1},
                          "guard": [{"stage": "question", "result": "safe", "categories": []},
                                    {"stage": "answer", "result": "safe", "categories": []}],
                          "scan": {"applied": True, "redactions": 0},
                          "timing": {"queue_ms": 1, "first_token_ms": 2, "total_ms": 3}, "request_id": body["request_id"]})


ThreadingHTTPServer(("127.0.0.1", PORT), H).serve_forever()
