import json
import logging
import time
from queue import Full, Queue
from urllib.error import HTTPError
from urllib.request import Request, urlopen


LOKI_PUSH_URL = "http://loki:3100/loki/api/v1/push"
pending_logs = Queue(maxsize=256)


def record_mqtt_log(timestamp_ns, encoding, fields):
    line = json.dumps(fields, separators=(",", ":"))
    try:
        pending_logs.put_nowait((timestamp_ns, encoding, line))
    except Full:
        logging.warning("MQTT log queue full; dropping %s entry", encoding)


def send_logs():
    while True:
        timestamp_ns, encoding, line = pending_logs.get()
        body = {
            "streams": [{
                "stream": {"job": "dht11", "encoding": encoding},
                "values": [[str(timestamp_ns), line]],
            }],
        }
        request = Request(
            LOKI_PUSH_URL,
            data=json.dumps(body).encode("utf-8"),
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        # Keep slow or unavailable Loki off the MQTT callback thread.
        while True:
            try:
                with urlopen(request, timeout=3):
                    break
            except HTTPError as error:
                if error.code != 429 and error.code < 500:
                    logging.warning("Loki rejected log entry (HTTP %s)", error.code)
                    break
            except OSError:
                pass
            time.sleep(2)
