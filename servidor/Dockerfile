# Brisa YT — servidor (busca, listas e vídeo pronto para o VPU do tablet). 17/12/2026.
FROM debian:trixie-slim
ENV DEBIAN_FRONTEND=noninteractive PYTHONUNBUFFERED=1
RUN apt-get update && apt-get install -y --no-install-recommends \
        python3 python3-venv python3-pil ffmpeg nodejs ca-certificates tini fonts-dejavu-core \
    && rm -rf /var/lib/apt/lists/* \
    && python3 -m venv --system-site-packages /opt/venv \
    && /opt/venv/bin/pip install --no-cache-dir "yt-dlp[default]" \
    && useradd -m -u 1000 yt && install -d -o yt /dados
COPY yt-servidor.py atualiza-ytdlp.sh /app/
USER yt
VOLUME /dados
EXPOSE 8097
ENTRYPOINT ["/usr/bin/tini", "--"]
CMD ["/opt/venv/bin/python", "/app/yt-servidor.py"]
