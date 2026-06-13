import argparse
import datetime
import os
import socket
import sys
import wave

if sys.version_info.major == 3:
    from urllib import parse
    from http.server import ThreadingHTTPServer as HttpServer
    from http.server import BaseHTTPRequestHandler
else:
    import urlparse as parse
    from BaseHTTPServer import HTTPServer as HttpServer
    from BaseHTTPServer import BaseHTTPRequestHandler

PORT = 8000
OUTPUT_DIR = "."


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        sys.stderr.write("[%s] %s\n" % (self.log_date_time_string(), fmt % args))

    def _get_chunk_size(self):
        line = self.rfile.readline()
        if not line:
            return 0
        line = line.strip()
        if b";" in line:
            line = line.split(b";", 1)[0]
        return int(line, 16)

    def _get_chunk_data(self, chunk_size):
        data = self.rfile.read(chunk_size)
        self.rfile.read(2)
        return data

    def _safe_int(self, value, default_value):
        try:
            return int(value)
        except Exception:
            return default_value

    def _get_stream_name(self, urlparts):
        stream = self.headers.get("x-audio-stream", "").strip().lower()
        if stream in ("raw", "aec"):
            return stream

        qs = parse.parse_qs(urlparts.query)
        stream_query = qs.get("stream", [""])[0].strip().lower()
        if stream_query in ("raw", "aec"):
            return stream_query

        path_parts = [p for p in urlparts.path.strip("/").split("/") if p]
        if len(path_parts) >= 2 and path_parts[1].lower() in ("raw", "aec"):
            return path_parts[1].lower()

        return "unknown"

    def _build_filename(self, stream_name, rates, bits, channels):
        now = datetime.datetime.utcnow().strftime("%Y%m%dT%H%M%S.%fZ")
        return os.path.join(
            OUTPUT_DIR,
            "{}_{}_{}hz_{}bit_{}ch.wav".format(now, stream_name, rates, bits, channels),
        )

    def _is_upload_path(self, urlparts):
        path_parts = [p for p in urlparts.path.strip("/").split("/") if p]
        return len(path_parts) > 0 and path_parts[0].lower() == "upload"

    def do_POST(self):
        urlparts = parse.urlparse(self.path)
        transfer_encoding = self.headers.get("Transfer-Encoding", "").lower()

        if not self._is_upload_path(urlparts):
            self.send_error(404, "Only /upload is supported")
            return
        if "chunked" not in transfer_encoding:
            self.send_error(400, "Only chunked transfer is supported")
            return

        sample_rates = self._safe_int(self.headers.get("x-audio-sample-rates", "16000"), 16000)
        bits = self._safe_int(self.headers.get("x-audio-bits", "16"), 16)
        channels = self._safe_int(self.headers.get("x-audio-channel", "1"), 1)
        stream_name = self._get_stream_name(urlparts)
        filename = self._build_filename(stream_name, sample_rates, bits, channels)

        sample_width = max(1, bits // 8)
        total_bytes = 0

        print(
            "[POST] path={} stream={} rates={} bits={} ch={} -> {}".format(
                self.path, stream_name, sample_rates, bits, channels, filename
            )
        )

        wavfile = wave.open(filename, "wb")
        wavfile.setparams((channels, sample_width, sample_rates, 0, "NONE", "NONE"))

        try:
            while True:
                chunk_size = self._get_chunk_size()
                if chunk_size == 0:
                    while True:
                        trailer = self.rfile.readline()
                        if trailer in (b"\r\n", b"\n", b""):
                            break
                    break

                chunk_data = self._get_chunk_data(chunk_size)
                total_bytes += len(chunk_data)
                wavfile.writeframesraw(chunk_data)
        finally:
            wavfile.close()

        body = "stream={} file={} size={}".format(stream_name, filename, total_bytes)
        body_bytes = body.encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(body_bytes)))
        self.end_headers()
        self.wfile.write(body_bytes)

    def do_GET(self):
        body = "ok\nPOST /upload (chunked), stream via x-audio-stream or ?stream=raw|aec\n"
        body_bytes = body.encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(body_bytes)))
        self.end_headers()
        self.wfile.write(body_bytes)


def get_host_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 80))
        return s.getsockname()[0]
    finally:
        s.close()


parser = argparse.ArgumentParser(description="HTTP server to save chunked audio POST into wav files")
parser.add_argument("--ip", "-i", nargs="?", type=str)
parser.add_argument("--port", "-p", nargs="?", type=int)
parser.add_argument("--out", "-o", nargs="?", type=str, default=OUTPUT_DIR, help="Output directory")
args = parser.parse_args()

if not args.ip:
    args.ip = get_host_ip()
if not args.port:
    args.port = PORT

OUTPUT_DIR = args.out
if not os.path.isdir(OUTPUT_DIR):
    os.makedirs(OUTPUT_DIR)

httpd = HttpServer((args.ip, args.port), Handler)
print("Serving HTTP on {}:{} output_dir={}".format(args.ip, args.port, OUTPUT_DIR))
httpd.serve_forever()
