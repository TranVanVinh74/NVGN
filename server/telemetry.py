import json
import re
from io import BytesIO

import cbor2
import heatshrink2


JSON_TOPIC = "swms/demo/dht11"
CBOR_TOPIC = JSON_TOPIC + "/cbor"
DEBUG_TOPIC = JSON_TOPIC + "/debug"
STATUS_PREFIX = JSON_TOPIC + "/status/"
DEVICE_ID = re.compile(r"dht11-[0-9a-f]{12}")
BOOT_ID = re.compile(r"[0-9a-f]{16}")
CBOR_LIMIT = 512
BATCH_SIZE = 4


def validate_sample(sample):
    if not isinstance(sample, dict):
        raise ValueError("expected a sample map")
    device_id = sample.get("device_id")
    boot_id = sample.get("boot_id")
    seq = sample.get("seq")
    ts = sample.get("ts")
    temperature = sample.get("temperature_c")
    humidity = sample.get("humidity_pct")
    if not (
        isinstance(device_id, str) and DEVICE_ID.fullmatch(device_id)
        and isinstance(boot_id, str) and BOOT_ID.fullmatch(boot_id)
        and type(seq) is int and 0 <= seq <= 0xFFFFFFFF
        and type(ts) is int and 0 < ts < 2**63
        and type(temperature) in (int, float) and -40 <= temperature <= 85
        and type(humidity) in (int, float) and 0 <= humidity <= 100
    ):
        raise ValueError("invalid DHT11 sample")
    return {
        "device_id": device_id, "boot_id": boot_id, "seq": seq, "ts": ts,
        "temperature_c": round(temperature, 1), "humidity_pct": round(humidity, 1),
    }


def validate_batch(batch):
    if not isinstance(batch, list) or len(batch) != BATCH_SIZE:
        raise ValueError("expected four samples")
    samples = [validate_sample(sample) for sample in batch]
    first = samples[0]
    if any(
        sample["device_id"] != first["device_id"] or sample["boot_id"] != first["boot_id"]
        or sample["seq"] <= previous["seq"]
        for previous, sample in zip(samples, samples[1:])
    ):
        raise ValueError("inconsistent telemetry batch")
    return samples


def decode_telemetry(topic, raw, cipher):
    limit = 1024 if topic == DEBUG_TOPIC else CBOR_LIMIT + 32
    if not raw or len(raw) > limit:
        raise ValueError("invalid payload size")
    if topic in (JSON_TOPIC, DEBUG_TOPIC):
        text = raw.decode("utf-8")
        payload = json.loads(text)
        samples = validate_batch(payload) if topic == DEBUG_TOPIC else [validate_sample(payload)]
        return samples, "json", {"payload": text}
    if topic != CBOR_TOPIC or len(raw) <= 32:
        raise ValueError("invalid CBOR frame")
    header, nonce, encrypted = raw[:4], raw[4:16], raw[16:]
    expected_size = int.from_bytes(header[2:4], "big")
    if header[0] != 1 or header[1] not in (0, 1) or not 0 < expected_size <= CBOR_LIMIT:
        raise ValueError("invalid CBOR frame header")

    # Authenticate the header and ciphertext before passing any bytes to the decompressor.
    encoded = cipher.decrypt(nonce, encrypted, header)
    compressed = header[1] == 1
    if compressed and len(encoded) >= expected_size:
        raise ValueError("invalid compressed length")
    plain = heatshrink2.decompress(encoded, window_sz2=8, lookahead_sz2=4) if compressed else encoded
    if len(plain) != expected_size:
        raise ValueError("unexpected CBOR length")
    stream = BytesIO(plain)
    batch = cbor2.load(stream, max_depth=4, allow_indefinite=False, allow_duplicate_keys=False)
    if stream.read(1):
        raise ValueError("invalid CBOR batch")
    samples = validate_batch(batch)
    return samples, "cbor", {
        "hex": raw.hex(), "decoded": json.dumps(samples, separators=(",", ":")),
        "plain_bytes": len(plain), "encoded_bytes": len(encoded),
    }
