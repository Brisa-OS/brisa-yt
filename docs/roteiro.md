# Brisa YT — roteiro

## 0.1 (17/12/2026)
Pedido do autor: "app exclusivo para Youtube [...] todo o trabalho pesado deve ficar no servidor, [...] barra de pesquisa,
top 10 na primeira página, depois mais 10 [...] lista de canais favoritos [...] logar (tenho YouTube Premium) [...]
pode funcionar como anônimo [...] 180p, 360p, 480p, [...] opção de 720p para um tablet mais forte".

- [x] servidor: busca paginada (10), canal paginado, favoritos, miniaturas 160x90 em paleta (~12 KB), vídeo por remux
      (H.264 do próprio YouTube) ou x264 Baseline (180p), ao vivo por HLS; conta por cookies (opcional)
- [x] cliente: busca (campo local, sem atraso), páginas ◀ ▶, "Canal ›", ☆ Favoritar, ★ favoritos na tela inicial,
      qualidade 180/240/360/480/720 (toque no botão "360p")
- [x] Vídeos 3.1: `--rede` (socket próprio + fdsrc, sem libsoup); pular = novo pedido com `&t=`; erro de rede = retoma
- [ ] teste no tablet
- [ ] conta opcional (cookies do próprio usuário)

## Ideias para depois
- histórico e "continuar de onde parei"; inscrições da conta como favoritos; legendas; repositório `Brisa-OS/brisa-yt`.
