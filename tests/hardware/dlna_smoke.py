#!/usr/bin/env python3
"""Opt-in, low-level audio and GENA smoke test on a real ESP32-S3 receiver.

Run from a computer on the same LAN:
  python3 tests/hardware/dlna_smoke.py 192.168.1.50 --allow-playback
This interrupts current playback and sends a quiet test tone.
"""
import argparse
import io
import math
import queue
import socket
import struct
import threading
import time
import urllib.request
import wave
import xml.etree.ElementTree as ET
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

AV = "urn:schemas-upnp-org:service:AVTransport:1"
SOAP = "http://schemas.xmlsoap.org/soap/envelope/"
events = queue.Queue()

def wav():
    buf = io.BytesIO()
    with wave.open(buf, "wb") as out:
        out.setnchannels(1)
        out.setsampwidth(2)
        out.setframerate(44100)
        block = b"".join(struct.pack("<h", int(400 * math.sin(2 * math.pi * 440 * i / 44100)))
                         for i in range(44100))
        out.writeframes(block * 20)
    return buf.getvalue()

class Host(BaseHTTPRequestHandler):
    audio = wav()
    def do_GET(self):
        if self.path not in ("/tone.wav", "/tone2.wav"):
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "audio/wav")
        self.send_header("Content-Length", str(len(self.audio)))
        self.end_headers()
        try:
            self.wfile.write(self.audio)
        except (BrokenPipeError, ConnectionResetError):
            pass
    def do_NOTIFY(self):
        length = int(self.headers.get("Content-Length", "0"))
        if length < 1 or length > 16000:
            self.send_error(400)
            return
        body = self.rfile.read(length)
        events.put((self.headers.get("SID"), self.headers.get("SEQ"), body))
        self.send_response(200)
        self.send_header("Content-Length", "0")
        self.end_headers()
    def log_message(self, *args):
        pass

def request(url, method="GET", headers=None, body=None):
    req = urllib.request.Request(url, data=body, headers=headers or {}, method=method)
    with urllib.request.urlopen(req, timeout=10) as resp:
        return resp.headers, resp.read()

def action(base, name, **args):
    root = ET.Element(f"{{{SOAP}}}Envelope")
    body = ET.SubElement(root, f"{{{SOAP}}}Body")
    call = ET.SubElement(body, f"{{{AV}}}{name}")
    for key, val in {"InstanceID": "0", **args}.items():
        ET.SubElement(call, key).text = str(val)
    _, result = request(base + "/dlna/av", "POST",
                        {"SOAPAction": f'"{AV}#{name}"', "Content-Type": "text/xml"},
                        ET.tostring(root, encoding="utf-8"))
    return ET.fromstring(result)

def wait_state(base, expected, seconds=12):
    until = time.monotonic() + seconds
    last = None
    while time.monotonic() < until:
        result = action(base, "GetTransportInfo")
        last = result.findtext(".//CurrentTransportState")
        if last == expected:
            print("PASS state", expected)
            return
        time.sleep(0.25)
    raise RuntimeError(f"Expected {expected}, got {last}")

def local_address(target):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect((target, 8080))
        return s.getsockname()[0]

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("device")
    parser.add_argument("--local-ip")
    parser.add_argument("--allow-playback", action="store_true")
    args = parser.parse_args()
    socket.inet_aton(args.device)
    base = f"http://{args.device}:8080"
    for path in ("device.xml", "av.xml", "rc.xml", "cm.xml"):
        _, data = request(base + "/dlna/" + path)
        ET.fromstring(data)
        print("PASS XML", path)
    if not args.allow_playback:
        print("Read-only discovery check complete; playback tests not run.")
        return
    ip = args.local_ip or local_address(args.device)
    host = ThreadingHTTPServer((ip, 0), Host)
    threading.Thread(target=host.serve_forever, daemon=True).start()
    url = f"http://{ip}:{host.server_port}"
    endpoint = base + "/dlna/av/events"
    sid = None
    try:
        h, _ = request(endpoint, "SUBSCRIBE", {
            "CALLBACK": f"<{url}/event>", "NT": "upnp:event", "TIMEOUT": "Second-120"})
        sid = h["SID"]
        got_sid, seq, body = events.get(timeout=8)
        if got_sid != sid or seq != "0" or b"LastChange" not in body:
            raise RuntimeError("Invalid initial GENA notification")
        print("PASS initial GENA NOTIFY")
        action(base, "SetAVTransportURI", CurrentURI=url + "/tone.wav", CurrentURIMetaData="")
        action(base, "Play", Speed="1")
        wait_state(base, "PLAYING")
        time.sleep(1)
        action(base, "Pause")
        wait_state(base, "PAUSED_PLAYBACK")
        action(base, "Play", Speed="1")
        wait_state(base, "PLAYING")
        action(base, "SetAVTransportURI", CurrentURI=url + "/tone2.wav", CurrentURIMetaData="")
        action(base, "Play", Speed="1")
        wait_state(base, "PLAYING")
        time.sleep(2)
        result = action(base, "GetPositionInfo")
        pos = result.findtext(".//RelTime")
        if not pos or pos == "00:00:00":
            raise RuntimeError("PCM render position did not advance")
        print("PASS rendered position", pos)
        action(base, "Stop")
        wait_state(base, "STOPPED")
        h, _ = request(endpoint, "SUBSCRIBE", {"SID": sid, "TIMEOUT": "Second-120"})
        if h["SID"] != sid:
            raise RuntimeError("Renewal returned a different SID")
        print("PASS GENA renewal")
    finally:
        try:
            action(base, "Stop")
        except Exception:
            pass
        if sid:
            request(endpoint, "UNSUBSCRIBE", {"SID": sid})
        host.shutdown()
        host.server_close()
    print("PASS DLNA smoke test; acoustic output and real phone tests still required.")

if __name__ == "__main__":
    main()
