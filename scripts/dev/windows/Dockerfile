# Runs the Windows program and its tests with Wine. See test.sh.
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive WINEDEBUG=-all WINEPREFIX=/wine LANG=C.UTF-8
ARG PYTHON=3.12.10
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl unzip wine wine64 \
 && curl -fsSL "https://www.python.org/ftp/python/$PYTHON/python-$PYTHON-embed-amd64.zip" -o /tmp/python.zip \
 && unzip -q /tmp/python.zip -d /python && rm /tmp/python.zip /python/python312._pth \
 && wineboot --init && wineserver --wait
