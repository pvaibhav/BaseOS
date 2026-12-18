FROM python:3.12-slim
RUN apt-get update && apt-get install -y --no-install-recommends clang libc6-dev file procps \
    && ln -s /usr/bin/clang /usr/local/bin/cc \
    && rm -rf /var/lib/apt/lists/*
COPY emulation/requirements.txt /tmp/requirements.txt
RUN pip install --no-cache-dir -r /tmp/requirements.txt
ENV PYTHONDONTWRITEBYTECODE=1
USER nobody
WORKDIR /repo
