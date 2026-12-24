#!/bin/sh
# O YouTube muda com frequência: o yt-dlp precisa estar em dia. Rodar no host (cron semanal):
#   docker exec -u 0 brisa-yt /app/atualiza-ytdlp.sh && docker restart brisa-yt
/opt/venv/bin/pip install --no-cache-dir -U "yt-dlp[default]" | tail -1
