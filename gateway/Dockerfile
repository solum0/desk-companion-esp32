FROM python:3.13-slim
WORKDIR /app
COPY requirements.txt .
RUN pip install --no-cache-dir -r requirements.txt && useradd --uid 10001 --create-home gateway \
    && mkdir /data && chown gateway:gateway /data
COPY gateway.py lights.py firmware.py firmware_admin.py expressions.py .
USER gateway
CMD ["python", "gateway.py"]
