import json
import logging
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from threading import Lock, Thread

import cbor2
import paho.mqtt.client as mqtt
from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

from loki_logs import record_mqtt_log, send_logs
from store import SampleStore
from telemetry import CBOR_TOPIC, DEBUG_TOPIC, DEVICE_ID, JSON_TOPIC, STATUS_PREFIX, decode_telemetry


MAX_SAMPLE_AGE = 30
CREDENTIALS = Path("/run/swms")
status_lock = Lock()
statuses = {}


def on_connect(client, userdata, flags, reason_code, properties):
    if reason_code == 0:
        client.subscribe([(JSON_TOPIC, 1), (CBOR_TOPIC, 1), (DEBUG_TOPIC, 1), (STATUS_PREFIX + "+", 1)])
    else:
        logging.warning("MQTTS connection rejected: %s", reason_code)


def on_disconnect(client, userdata, flags, reason_code, properties):
    with status_lock:
        statuses.clear()


def on_message(client, userdata, message):
    if message.topic.startswith(STATUS_PREFIX):
        device_id = message.topic[len(STATUS_PREFIX):]
        if not DEVICE_ID.fullmatch(device_id) or len(message.payload) > 128:
            return
        try:
            online = json.loads(message.payload)["online"]
        except (ValueError, KeyError, TypeError):
            return
        if type(online) is bool:
            with status_lock:
                statuses[device_id] = online
        return

    store, cipher = userdata
    try:
        samples, encoding, fields = decode_telemetry(message.topic, message.payload, cipher)
    except (ValueError, InvalidTag, cbor2.CBORDecodeError, RuntimeError, OverflowError) as error:
        logging.warning("Rejected payload on %s (%s)", message.topic, type(error).__name__)
        return

    timestamp_ns = time.time_ns()
    if message.topic == DEBUG_TOPIC:
        added = store.store_comparison(samples[0])
    else:
        added = store.store(samples, timestamp_ns / 1_000_000_000)
    if added:
        fields.update(topic=message.topic, payload_bytes=len(message.payload))
        record_mqtt_log(timestamp_ns, encoding, fields)


class ChartHandler(BaseHTTPRequestHandler):
    page = Path(__file__).with_name("index.html").read_bytes()

    def do_GET(self):
        status_code = 200
        if self.path == "/":
            body, content_type = self.page, "text/html; charset=utf-8"
        elif self.path == "/samples":
            body = json.dumps(self.server.store.recent(), separators=(",", ":")).encode()
            content_type = "application/json"
        elif self.path == "/api/v1/latest":
            latest = self.server.store.latest()
            if latest is None:
                status_code = 404
                latest = {"error": "no_valid_sample"}
            body = json.dumps(latest, separators=(",", ":")).encode()
            content_type = "application/json"
        elif self.path == "/metrics":
            latest = self.server.store.latest()
            rows = [
                "# TYPE swms_demo_temperature_celsius gauge\n",
                "# TYPE swms_demo_humidity_percent gauge\n",
                "# TYPE swms_demo_device_online gauge\n",
            ]
            if latest and time.time() - latest["ts"] <= MAX_SAMPLE_AGE:
                rows.append(f"swms_demo_temperature_celsius {latest['temperature_c']}\n")
                rows.append(f"swms_demo_humidity_percent {latest['humidity_pct']}\n")
            with status_lock:
                for device_id, online in statuses.items():
                    rows.append(f'swms_demo_device_online{{device_id="{device_id}"}} {int(online)}\n')
            body = "".join(rows).encode()
            content_type = "text/plain; version=0.0.4; charset=utf-8"
        else:
            self.send_error(404)
            return
        self.send_response(status_code)
        self.send_header("Content-Type", content_type)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        if self.path not in {"/samples", "/metrics"}:
            super().log_message(format, *args)


if __name__ == "__main__":
    store = SampleStore("/var/lib/swms/samples.sqlite")
    cipher = AESGCM((CREDENTIALS / "payload.key").read_bytes())
    Thread(target=send_logs, daemon=True).start()
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="dht11-collector", userdata=(store, cipher))
    client.on_connect = on_connect
    client.on_disconnect = on_disconnect
    client.on_message = on_message
    client.username_pw_set("collector", (CREDENTIALS / "password").read_text().strip())
    client.tls_set(ca_certs=str(CREDENTIALS / "ca.pem"))
    client.connect_async("mqtt", 8883)
    client.loop_start()
    with ThreadingHTTPServer(("0.0.0.0", 8080), ChartHandler) as server:
        server.store = store
        server.serve_forever()
