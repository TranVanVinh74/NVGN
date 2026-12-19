import argparse
import ipaddress
import json
import secrets
import shutil
import subprocess
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SECRET_DIR = ROOT / ".demo-secrets"


def provision(broker_ip):
    if SECRET_DIR.exists():
        metadata = SECRET_DIR / "deployment.json"
        if metadata.is_file() and json.loads(metadata.read_text())["broker_ip"] == str(broker_ip):
            print("Local demo credentials already exist for this broker IP.")
            return
        raise SystemExit("A credential directory already exists. Back it up before provisioning for a new IP.")

    with tempfile.TemporaryDirectory(dir=ROOT, prefix=".demo-secrets-") as temporary:
        root = Path(temporary) / "new"
        broker = root / "broker"
        collector = root / "collector"
        device = root / "device"
        for directory in (root, broker, collector, device):
            directory.mkdir(mode=0o700)
        ca_key = Path(temporary) / "ca.key"
        request = Path(temporary) / "broker.csr"
        extensions = Path(temporary) / "broker.ext"
        extensions.write_text(
            "basicConstraints=critical,CA:FALSE\n"
            "keyUsage=critical,digitalSignature,keyEncipherment\n"
            "extendedKeyUsage=serverAuth\n"
            f"subjectAltName=DNS:mqtt,DNS:localhost,IP:127.0.0.1,IP:{broker_ip}\n"
        )
        def openssl(*arguments):
            subprocess.run(
                ["openssl", *map(str, arguments)], check=True,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
        openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-sha256",
                "-days", "1825", "-subj", "/CN=SWMS DHT11 Demo CA",
                "-addext", "basicConstraints=critical,CA:TRUE,pathlen:0",
                "-addext", "keyUsage=critical,keyCertSign,cRLSign",
                "-keyout", ca_key, "-out", root / "ca.pem")
        openssl("req", "-new", "-newkey", "rsa:2048", "-nodes",
                "-subj", "/CN=mqtt", "-keyout", broker / "server.key", "-out", request)
        openssl("x509", "-req", "-in", request, "-CA", root / "ca.pem",
                "-CAkey", ca_key, "-set_serial", f"0x{secrets.token_hex(16)}",
                "-days", "365", "-sha256", "-extfile", extensions, "-out", broker / "server.pem")
        openssl("verify", "-CAfile", root / "ca.pem", "-verify_ip", broker_ip, broker / "server.pem")
        ca_key.unlink()

        device_password = secrets.token_hex(24)
        collector_password = secrets.token_hex(24)
        key = secrets.token_bytes(16)
        (broker / "passwords").write_text(f"device:{device_password}\ncollector:{collector_password}\n")
        subprocess.run(
            ["docker", "run", "--rm", "--mount", f"type=bind,source={broker},target=/credentials",
             "--entrypoint", "/usr/bin/mosquitto_passwd", "eclipse-mosquitto:2.0",
             "-U", "/credentials/passwords"],
            check=True, stdout=subprocess.DEVNULL,
        )
        for path in broker.iterdir():
            path.chmod(0o644)  # Broker can read the mounted files. Parent remains private.
        shutil.copyfile(root / "ca.pem", collector / "ca.pem")
        (collector / "password").write_text(collector_password)
        (collector / "payload.key").write_bytes(key)
        key_bytes = ", ".join(f"0x{byte:02x}" for byte in key)
        (device / "demo_secrets.h").write_text(
            '#pragma once\n'
            f'#define DEMO_MQTT_PASSWORD "{device_password}"\n'
            f"static const unsigned char DEMO_PAYLOAD_KEY[16] = {{{key_bytes}}};\n"
        )
        (root / "deployment.json").write_text(json.dumps({"broker_ip": str(broker_ip)}) + "\n")
        root.rename(SECRET_DIR)
    print("Local demo credentials created. Public CA: .demo-secrets/ca.pem")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--broker-ip", required=True, type=ipaddress.IPv4Address)
    options = parser.parse_args()
    try:
        provision(options.broker_ip)
    except subprocess.CalledProcessError as error:
        raise SystemExit((error.stderr or "Credential generation failed.").strip())
