FROM python:3.12-slim
WORKDIR /app
RUN pip install --no-cache-dir paho-mqtt==2.1.0 cbor2==6.3.0 cryptography==46.0.5 heatshrink2==0.14.0
COPY chart.py telemetry.py store.py loki_logs.py index.html ./
CMD ["python", "chart.py"]
