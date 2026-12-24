🇧🇷 Português · [🇺🇸 English](README.en.md)

# Brisa YT

Vídeos do YouTube em tablets fracos (Brisa OS, Ainol Novo 7 / A13). **Todo o trabalho pesado fica no servidor:**
busca, listas, miniaturas e o vídeo já pronto para o decodificador de hardware do tablet. O tablet recebe só texto,
miniaturas PNG de 160x90 (~12 KB) e o vídeo H.264 + AAC no tamanho escolhido (180p, 240p, 360p, 480p ou 720p).

```
tablet: app "yt" (C + cairo)                         servidor: contêiner brisa-yt (Python + yt-dlp + ffmpeg)
  busca / canais favoritos   --- texto (TSV) --->     yt-dlp: busca (10 por página), vídeos do canal
  miniaturas                 <--- PNG 160x90 ---      reduzidas e guardadas em cache
  tocar (app Vídeos, VPU)    <--- Matroska ao vivo -- H.264 na altura pedida: só remux (quase zero de CPU);
                                                      180p ou altura sem H.264: x264 Baseline
```

> **Aviso.** Projeto pessoal e educacional, **sem nenhuma afiliação com o YouTube ou o Google**. Quem usa é
> responsável por respeitar os [Termos de Serviço do YouTube](https://www.youtube.com/t/terms) e os direitos dos
> criadores. O Brisa YT não guarda nem redistribui vídeos: ele só adapta, na hora, o vídeo que o próprio usuário
> pediu para assistir. Não use para baixar, republicar ou distribuir conteúdo de terceiros.
> A busca e a extração usam o [yt-dlp](https://github.com/yt-dlp/yt-dlp) (projeto de terceiros, licença
> [Unlicense](https://github.com/yt-dlp/yt-dlp/blob/master/LICENSE)) e o [FFmpeg](https://ffmpeg.org/) (LGPL/GPL).

## Servidor

`servidor/` (Docker). Contêiner próprio (`brisa-yt`), porta **8097**, rede de contêineres própria e regra de saída
"Internet sim, rede local não" (`servidor/firewall-docker.sh`, cadeia `DOCKER-USER`).

- Exemplo de instalação: `servidor/docker-compose.exemplo.yml` (copie para `docker-compose.yml` e ajuste).
- Token: `/etc/brisa-yt/yt.env` (`YT_TOKEN=`, root 600, gerado por você). **Nunca versionar.**
- Subir/atualizar: `sudo docker compose up -d --build`
- yt-dlp em dia (o YouTube muda sempre): `sudo docker exec -u 0 brisa-yt /app/atualiza-ytdlp.sh && sudo docker restart brisa-yt`
- Libere a porta 8097 só entre o tablet e o servidor (firewall da sua rede e `firewall-docker.sh`).

### Conta do YouTube — opcional

**Por padrão funciona sem conta** (anônimo). Opcionalmente, o servidor pode usar um arquivo de cookies **seu**, no
formato Netscape que o yt-dlp entende, em `/dados/cookies.txt` (volume de dados do contêiner; nunca no tablet nem no
Git). A senha nunca passa pelo Brisa YT. Para gerar o arquivo, veja as instruções do próprio yt-dlp
([FAQ: como passar cookies](https://github.com/yt-dlp/yt-dlp/wiki/FAQ#how-do-i-pass-cookies-to-yt-dlp)).
Também dá para apontar `YT_PERFIL_FF` para um perfil do Firefox (somente leitura) de onde os cookies são lidos.
`/yt/estado` mostra se há conta. Use a sua própria conta e respeite os termos do serviço.

### API (token em `X-YT-Token`)

| Rota | Resposta |
|---|---|
| `GET /yt/busca?q=TEXTO&p=N` | 10 vídeos da página N: `v ID TÍTULO CANAL CANAL_ID DURAÇÃO_S` (TSV) |
| `GET /yt/canal?id=UC…&p=N` | 10 vídeos mais recentes do canal |
| `GET/POST /yt/favoritos` | canais favoritos (`c ID NOME`); POST `+ ID\tNOME` ou `- ID` |
| `GET /yt/mini/ID.png` | miniatura 160x90 |
| `GET /yt/video/ID?q=360&t=0` | vídeo (Matroska ao vivo, H.264 + AAC), a partir de t s; cabeçalho `X-Duracao` |
| `GET /yt/estado` | versão, yt-dlp, conta |

## Cliente (tablet)

`cliente/yt.c` → app `yt` da loja (receita `buildroot-ext/loja/receitas/yt.receita`). Config no tablet:
`/mnt/sd/yt.conf` (`servidor=http://IP_DO_SERVIDOR:8097`, `token=`; 600). Toca pelo app Vídeos 3.1 (`videos --rede URL TÍTULO`).
