#!/usr/bin/env python3
"""A stand-in for Anthropic's Messages API, for testing nyrf's Claude client
without a key or a bill.

    python tools/mock_claude.py [--port 8787] [--log requests.jsonl] [--no-beta]

From inside QEMU's user network the host is 10.0.2.2, so in nyrf:

    claude base http://10.0.2.2:8787
    claude key sk-ant-test-0000000000000000
    claude hello there

It answers POST /v1/messages with "stream": true the way the real API does:
server-sent events, chunked, a signed thinking block first, then the text in
pieces, a little apart. The reply echoes the last user message, so a test can
see what arrived. Special keys and words:

    key "sk-ant-bad..."      401 authentication_error
    the word "overloaded"    529 overloaded_error, once, then a normal answer
    the word "refuse"        stop_reason "refusal"
    the word "long"          a reply of 200 pieces
    the word "code"          a fenced C code block in the reply
    the word "markdown"      an answer using most of Markdown: headings, lists,
                             a table, a quote, links, code in three languages
    the word "slow"          the pieces 0.3 s apart, to catch it streaming
    the word "ponder"        the thinking block has text in it, not only a
                             signature
    the word "drop"          the connection cut a dozen pieces into the reply,
                             as when the network goes away mid-stream
    an image block           described back: its media type, size and pixels
    --no-beta                400 for the server-side-fallback beta header

GET /v1/models answers 200 with one model for a good key (the app's "Test
and save"), 401 for a bad one. Two user messages in a row are joined into
one turn, as the real API does.

For the code editor (Code), the requests it makes are answered in kind:

    <CURSOR/> in the message an inline completion: plausible code for the
                             line the cursor is on, nothing else
    <SELECTION> ...          an inline edit: the selection rewritten as the
                             instruction asks (comments added, a fix)
    the word "explain"       an answer in Markdown - a heading, a list,
                             inline code, and a C block to apply
    "Say OK."                OK (the sign-in panel's test)

Every request body is appended to --log, one JSON object a line, so a test
can check what the client sent (thinking blocks echoed back unchanged, and
so on). Only the standard library is used.
"""

import argparse
import json
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

STATE = {"overloaded_once": set()}
LOCK = threading.Lock()


def complete(text):
    """An inline completion for the cursor in a <file> ... <CURSOR/> ... </file>."""
    before = text.split("<CURSOR/>")[0]
    line = before.split("\n")[-1]
    stripped = line.strip()
    indent = line[:len(line) - len(line.lstrip())]
    if stripped.endswith("printf("):
        return '"%s\\n", "done");'
    if stripped.endswith("for ("):
        return "int i = 0; i < count; i++) {"
    if stripped.endswith("return"):
        return " 0;"
    if stripped.endswith("="):
        return " 0;"
    if stripped == "" and "move_by(" in before:
        return ("move_by(&window, -5, -5);\n" + indent +
                'printf("back at %d,%d\\n", window.origin.x, window.origin.y);')
    if stripped == "":
        return 'printf("%d\\n", result);'
    if stripped.startswith("if ("):
        return ") {"
    words = stripped.split()
    last = words[-1] if words else ""
    if last.isidentifier():
        return "_count = 0;"
    return ""


def rewrite(text):
    """An inline edit: the part between <SELECTION> tags, as the instruction says."""
    sel = text.split("<SELECTION>")[1].split("</SELECTION>")[0]
    inst = text.split("Instruction:")[-1].strip() if "Instruction:" in text else ""
    lines = sel.split("\n")
    indent = ""
    for l in lines:
        if l.strip():
            indent = l[:len(l) - len(l.lstrip())]
            break
    low = inst.lower()
    if "comment" in low:
        out = []
        for l in lines:
            st = l.strip()
            ind = l[:len(l) - len(l.lstrip())]
            if st.startswith("static") or st.startswith("int ") or st.startswith("void "):
                out.append(ind + "/* " + st.split("(")[0].split()[-1] + ": what it does, in a sentence. */")
            elif st.startswith("return"):
                out.append(ind + "/* The answer. */")
            out.append(l)
        return "\n".join(out)
    if "fix" in low:
        fixed = sel.replace("= ;", "= 0;").replace("window.origin.;", "window.origin.x = 0;")
        if fixed == sel:
            fixed = indent + "/* fixed: " + inst[:60] + " */\n" + sel
        return fixed
    if "loop" in low or "for" in low:
        return (indent + "for (int i = 0; i < 3; i++) {\n" + indent + "    move_by(&window, 1, 1);\n" +
                indent + "}")
    return indent + "/* " + (inst[:70] or "edited") + " */\n" + sel


def explain(text):
    return """## What this does

It works on **rectangles** - a `rect_t` is a corner and a size - in three small functions:

- `area()` multiplies the width by the height;
- `contains()` checks that a point lies within the edges, *edges included*;
- `move_by()` shifts the corner in place, through the pointer.

A version of `contains()` that leaves the edges out:

```c
static int contains_strictly(const rect_t *r, const point_t *p)
{
    return p->x > r->origin.x && p->y > r->origin.y &&
           p->x < r->origin.x + r->w && p->y < r->origin.y + r->h;
}
```

> Passing `const rect_t *` rather than the struct itself is also what nyrf's `cc` needs: it does not pass structs by value.
"""


MARKDOWN = """# A tour of Markdown

Here is **bold**, *italic*, ***both***, ~~struck~~ and `inline code`, with a
[link to nyrf](https://example.com/nyrf) and a bare https://example.org/page.

## Lists

1. First, a numbered item
2. Second, with a nested list:
   - a bullet under it
   - and another, with **weight**
3. Third

- A bullet
  - nested once
    - and twice

> A block quote, which can run on
> over two lines, and holds *emphasis*.

### A table

| Model | Speed | Best for |
|:------|:-----:|---------:|
| Opus 5.5 | steady | hard problems |
| Sonnet 5.5 | fast | everyday work |
| Haiku 4.5 | fastest | quick answers |

```python
def greet(name):
    # Say hello, politely.
    return f"Hello, {name}!" if name else None
```

```js
const total = items.reduce((sum, x) => sum + x.price, 0); // all of them
```

```sh
make TOOLCHAIN=zig esp && echo "built"
```

---

That is the end of the tour.
"""


def png_size(data):
    if data[:8] == b"\x89PNG\r\n\x1a\n" and len(data) > 24:
        return int.from_bytes(data[16:20], "big"), int.from_bytes(data[20:24], "big")
    return None


def describe_images(body):
    import base64
    out = []
    for m in body.get("messages", []):
        c = m.get("content")
        if m.get("role") != "user" or not isinstance(c, list):
            continue
        for b in c:
            if isinstance(b, dict) and b.get("type") == "image":
                src = b.get("source", {})
                raw = base64.b64decode(src.get("data", ""))
                size = png_size(raw)
                dims = " (%dx%d)" % size if size else ""
                out.append("%s, %d bytes%s" % (src.get("media_type"), len(raw), dims))
    return out


def last_user_text(body):
    for m in reversed(body.get("messages", [])):
        if m.get("role") == "user":
            c = m.get("content")
            if isinstance(c, str):
                return c
            return " ".join(b.get("text", "") for b in c if isinstance(b, dict))
    return ""


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        sys.stderr.write("mock: " + fmt % args + "\n")

    def send_json(self, status, obj):
        data = json.dumps(obj).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(data)

    def error(self, status, kind, message):
        self.send_json(status, {"type": "error", "error": {"type": kind, "message": message},
                                "request_id": "req_mock"})

    def chunk(self, text):
        data = text.encode()
        self.wfile.write(b"%x\r\n" % len(data) + data + b"\r\n")
        self.wfile.flush()

    def event(self, name, obj):
        self.chunk("event: %s\ndata: %s\n\n" % (name, json.dumps(obj)))

    def do_GET(self):
        if not self.path.startswith("/v1/models"):
            return self.error(404, "not_found_error", "no such endpoint: " + self.path)
        key = self.headers.get("x-api-key", "")
        if not key or key.startswith("sk-ant-bad"):
            return self.error(401, "authentication_error", "invalid x-api-key")
        self.send_json(200, {"data": [{"type": "model", "id": "claude-opus-5-5", "display_name": "Claude Opus 5.5"}],
                             "has_more": False, "first_id": "claude-opus-5-5", "last_id": "claude-opus-5-5"})

    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(n)
        try:
            body = json.loads(raw)
        except ValueError:
            return self.error(400, "invalid_request_error", "the body is not JSON")
        if self.server.log:
            with LOCK, open(self.server.log, "a", encoding="utf-8", newline="\n") as f:
                f.write(json.dumps({"headers": {k.lower(): v for k, v in self.headers.items()},
                                    "body": body}) + "\n")
        if self.path != "/v1/messages":
            return self.error(404, "not_found_error", "no such endpoint: " + self.path)
        key = self.headers.get("x-api-key", "")
        if not key:
            return self.error(401, "authentication_error", "x-api-key header is required")
        if key.startswith("sk-ant-bad"):
            return self.error(401, "authentication_error", "invalid x-api-key")
        if self.headers.get("anthropic-version") != "2023-06-01":
            return self.error(400, "invalid_request_error", "anthropic-version header is required")
        beta = self.headers.get("anthropic-beta", "")
        if self.server.no_beta and beta:
            return self.error(400, "invalid_request_error",
                              "Unexpected value(s) `%s` for the `anthropic-beta` header." % beta)
        if not body.get("stream"):
            return self.error(400, "invalid_request_error", "this mock only streams")
        msgs = body.get("messages", [])
        if not msgs or msgs[0].get("role") != "user":
            return self.error(400, "invalid_request_error", "messages: the first must be a user's")
        for a, b in zip(msgs, msgs[1:]):
            if a.get("role") == b.get("role") == "assistant":
                return self.error(400, "invalid_request_error", "messages: two assistant turns in a row")
        # A thinking block sent back must be the one we signed.
        for m in msgs:
            if m.get("role") == "assistant" and isinstance(m.get("content"), list):
                for blk in m["content"]:
                    if blk.get("type") == "thinking" and not blk.get("signature", "").startswith("sig-mock-"):
                        return self.error(400, "invalid_request_error", "thinking block signature is invalid")
        text = last_user_text(body)
        if "overloaded" in text:
            with LOCK:
                first = text not in STATE["overloaded_once"]
                STATE["overloaded_once"].add(text)
            if first:
                return self.error(529, "overloaded_error", "Overloaded")

        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Transfer-Encoding", "chunked")
        self.send_header("Connection", "close")
        self.end_headers()
        model = body.get("model", "claude-opus-5-5")
        self.event("message_start", {"type": "message_start", "message": {
            "id": "msg_mock", "type": "message", "role": "assistant", "model": model, "content": [],
            "stop_reason": None, "usage": {"input_tokens": len(raw) // 4, "output_tokens": 1}}})
        self.event("ping", {"type": "ping"})
        self.event("content_block_start", {"type": "content_block_start", "index": 0,
                                           "content_block": {"type": "thinking", "thinking": ""}})
        if "ponder" in text:
            # Thinking with text in it, as a summarised block comes: for the
            # app's folded "What Claude thought".
            for piece in ("The person asked me to ponder. ", "A short answer will do; ",
                          "I will say what I was sent, and why."):
                self.event("content_block_delta", {"type": "content_block_delta", "index": 0,
                                                   "delta": {"type": "thinking_delta", "thinking": piece}})
        self.event("content_block_delta", {"type": "content_block_delta", "index": 0,
                                           "delta": {"type": "signature_delta", "signature": "sig-mock-%d" % len(msgs)}})
        self.event("content_block_stop", {"type": "content_block_stop", "index": 0})
        self.event("content_block_start", {"type": "content_block_start", "index": 1,
                                           "content_block": {"type": "text", "text": ""}})
        images = describe_images(body)
        delay = 0.3 if "slow" in text else self.server.delay
        if "<CURSOR/>" in text:
            reply = complete(text)
            pieces = [reply[i:i + 9] for i in range(0, len(reply), 9)] or [""]
        elif "<SELECTION>" in text:
            reply = rewrite(text)
            pieces = [reply[i:i + 12] for i in range(0, len(reply), 12)] or [""]
        elif text.strip().startswith("Say OK"):
            pieces = ["OK"]
        elif "explain" in text.lower():
            reply = explain(text)
            pieces = [reply[i:i + 6] for i in range(0, len(reply), 6)]
        elif "refuse" in text:
            pieces = ["I can't help with that."]
        elif "markdown" in text:
            pieces = [MARKDOWN[i:i + 9] for i in range(0, len(MARKDOWN), 9)]
        elif images:
            reply = "I see %d image%s: %s." % (len(images), "" if len(images) == 1 else "s", "; ".join(images))
            if text:
                reply += " You wrote: \u201c%s\u201d." % text
            pieces = [reply[i:i + 7] for i in range(0, len(reply), 7)]
        elif "long" in text:
            pieces = ["piece %d. " % i for i in range(200)]
        else:
            reply = "You said: \u201c%s\u201d. (turn %d, model %s)" % (text, len(msgs), model)
            if "code" in text:
                reply += "\n\n```c\nint main(void)\n{\n    printf(\"hi \\\"there\\\"\\n\");\n    return 0;\n}\n```\n"
            pieces = [reply[i:i + 7] for i in range(0, len(reply), 7)]
        for k, p in enumerate(pieces):
            if "drop" in text and k == 12:
                # the network going away mid-reply: the connection cut, the stream unfinished
                self.wfile.flush()
                self.connection.shutdown(2)
                self.connection.close()
                return
            self.event("content_block_delta", {"type": "content_block_delta", "index": 1,
                                               "delta": {"type": "text_delta", "text": p}})
            time.sleep(delay)
        self.event("content_block_stop", {"type": "content_block_stop", "index": 1})
        stop = "refusal" if "refuse" in text else "end_turn"
        delta = {"stop_reason": stop, "stop_sequence": None}
        if stop == "refusal":
            delta["stop_details"] = {"type": "refusal", "category": None, "explanation": "mock refusal"}
        self.event("message_delta", {"type": "message_delta", "delta": delta,
                                     "usage": {"output_tokens": len(pieces) * 3}})
        self.event("message_stop", {"type": "message_stop"})
        self.chunk("")  # the last chunk: zero length


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port", type=int, default=8787)
    ap.add_argument("--log", help="append each request body here, one JSON object a line")
    ap.add_argument("--delay", type=float, default=0.03, help="seconds between text pieces")
    ap.add_argument("--no-beta", action="store_true", help="refuse any anthropic-beta header")
    args = ap.parse_args()
    srv = ThreadingHTTPServer(("0.0.0.0", args.port), Handler)
    srv.log, srv.delay, srv.no_beta = args.log, args.delay, args.no_beta
    print("mock Messages API on port %d" % args.port)
    sys.stdout.flush()
    srv.serve_forever()


if __name__ == "__main__":
    main()
