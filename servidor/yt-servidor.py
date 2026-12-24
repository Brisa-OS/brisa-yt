#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
yt-servidor.py — servidor do Brisa YT (vídeos do YouTube para tablets fracos). 17/12/2026.

Todo o trabalho pesado fica aqui: busca, listas, miniaturas reduzidas e o vídeo pronto para o VPU do tablet.
O tablet recebe só TEXTO (listas em TSV), PNGs pequenos (160x90) e o vídeo H.264 ≤ 480p em Matroska ao vivo.

Rotas (todas com o token: cabeçalho X-YT-Token ou ?k=):
  GET  /yt/busca?q=TEXTO&p=N           10 resultados da página N (1, 2, 3…)
  GET  /yt/canal?id=CANAL&p=N          10 vídeos mais recentes do canal, página N
  GET  /yt/favoritos                   canais favoritos
  POST /yt/favoritos                   corpo "+ ID\\tNOME" (adiciona) ou "- ID" (remove)
  GET  /yt/mini/ID.png                 miniatura 160x90 (PNG; cache em disco)
  GET  /yt/video/ID?q=360&t=0&v=1&leg= vídeo (H.264 + AAC em Matroska, ao vivo, a partir de t segundos);
                                       v = velocidade (0.5–2), leg = pt | en | pt-auto (legenda queimada na imagem)
  GET  /yt/estado                      versão, cookies (logado?), estatística
Listas (TSV, UTF-8, uma linha por item):  v  ID  TÍTULO  CANAL  CANAL_ID  DURAÇÃO_S
                                          c  CANAL_ID  NOME
Qualidade (q): 180, 240, 360, 480, 720. Se o YouTube tem H.264 (avc1) na altura pedida, só remuxa (quase zero
de CPU); 180 (e qualquer altura sem avc1) é recodificada com o x264 em Baseline (leve para qualquer decodificador).
Conta (YouTube Premium ou não): cookies no formato Netscape em /dados/cookies.txt (opcional; sem ele, anônimo).
"""
import hmac
import io
import json
import os
import re
import shutil
import sqlite3
import tempfile
import subprocess
import sys
import threading
import time
import urllib.parse
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import yt_dlp
from PIL import Image

VERSAO = '0.4.2'
ESCUTA = os.environ.get('YT_ESCUTA', '0.0.0.0:8097')
DADOS = os.environ.get('YT_DADOS', '/dados')
COOKIES = os.path.join(DADOS, 'cookies.txt')
FAVORITOS = os.path.join(DADOS, 'favoritos.tsv')
CACHE = os.path.join(DADOS, 'mini')
HISTORICO = os.path.join(DADOS, 'historico.tsv')     # ID POS DUR QUANDO TÍTULO CANAL CANAL_ID (o mais novo por último)
AVATARES = os.path.join(DADOS, 'avatares.json')      # CANAL_ID -> URL da foto (aprendida nas buscas de canais)
# filtros da busca do YouTube (parâmetro sp): tipo + ordem. "Mais comentados" não existe no YouTube.
SP = {('videos', 'relevancia'): 'EgIQAQ%3D%3D', ('videos', 'recentes'): 'CAISAhAB', ('videos', 'vistos'): 'CAMSAhAB',
      ('videos', 'avaliados'): 'CAESAhAB', ('canais', 'relevancia'): 'EgIQAg%3D%3D'}
TOKEN = os.environ.get('YT_TOKEN', '')
POR_PAGINA = 10
ALTURAS = (180, 240, 360, 480, 720)
RE_ID = re.compile(r'^[A-Za-z0-9_-]{11}$')
RE_CANAL = re.compile(r'^(UC[A-Za-z0-9_-]{22}|@[A-Za-z0-9._-]{1,100})$')
if len(TOKEN) < 16:
    sys.exit('yt-servidor: defina YT_TOKEN (>= 16 caracteres)')
os.makedirs(CACHE, exist_ok=True)
TRAVA_FAV = threading.Lock()
TRAVA_HIST = threading.Lock()
HIST = {}      # ID -> dict(pos, dur, quando, titulo, canal, canal_id)
AVATAR = {}
ESTAT = {'buscas': 0, 'videos': 0, 'inicio': time.time()}


def log(*a):
    print(time.strftime('%H:%M:%S'), *a, file=sys.stderr, flush=True)


PERFIL_FF = os.environ.get('YT_PERFIL_FF', '/perfil')   # opcional: perfil do Firefox de onde ler os cookies (somente leitura)
FF_COOKIES = '/tmp/ff-cookies.txt'
_FF = {'t': 0.0, 'logado': False}
TRAVA_FF = threading.Lock()


def cookies_firefox():
    """Opcional (18/12): se YT_PERFIL_FF aponta para um perfil do Firefox logado, lemos os cookies dele (cópia do
    cookies.sqlite + WAL) e exportamos no formato Netscape a cada 60 s. O Firefox renova a sessão sozinho."""
    db = os.path.join(PERFIL_FF, 'cookies.sqlite')
    with TRAVA_FF:
        if time.time() - _FF['t'] < 60:
            return _FF['logado']
        _FF['t'] = time.time()
        if not os.path.exists(db):
            _FF['logado'] = False
            return False
        with tempfile.TemporaryDirectory() as tmp:
            for suf in ('', '-wal'):
                if os.path.exists(db + suf):
                    shutil.copy(db + suf, os.path.join(tmp, 'c.sqlite' + suf))
            con = sqlite3.connect(os.path.join(tmp, 'c.sqlite'))
            linhas = con.execute("SELECT host, path, isSecure, expiry, name, value FROM moz_cookies "
                                 "WHERE host LIKE '%youtube.com' OR host LIKE '%google.com'").fetchall()
            con.close()
        nomes = {l[4] for l in linhas if l[0].endswith('youtube.com')}
        _FF['logado'] = bool(nomes & {'LOGIN_INFO', '__Secure-3PSID', 'SAPISID'})
        if _FF['logado']:
            with open(FF_COOKIES + '.tmp', 'w') as f:
                f.write('# Netscape HTTP Cookie File\n')
                for host, path, sec, exp, nome, val in linhas:
                    f.write('\t'.join([host, 'TRUE' if host.startswith('.') else 'FALSE', path, 'TRUE' if sec else 'FALSE',
                                        str(int(exp if exp < 1e11 else exp / 1000)), nome, val]) + '\n')
            os.chmod(FF_COOKIES + '.tmp', 0o600)
            os.replace(FF_COOKIES + '.tmp', FF_COOKIES)
        return _FF['logado']


def conta():
    try:
        if cookies_firefox():
            return 'firefox'
    except Exception as e:  # noqa: BLE001
        log('cookies do Firefox:', repr(e)[:200])
    return 'arquivo' if os.path.exists(COOKIES) else ''


def opcoes(anonimo=False, **extra):
    o = {'quiet': True, 'no_warnings': True, 'skip_download': True, 'noplaylist': True,
         'js_runtimes': {'node': {}}, 'extractor_args': {'youtube': {'lang': ['pt']}}}
    c = '' if anonimo else conta()
    if c:
        o['cookiefile'] = FF_COOKIES if c == 'firefox' else COOKIES
    o.update(extra)
    return o


def limpa(t):
    return str(t or '').replace('\t', ' ').replace('\n', ' ').strip()


def linha_video(e):
    """v ID TÍTULO CANAL CANAL_ID DURAÇÃO POS_ASSISTIDA (0 = nunca); c CANAL_ID NOME INSCRITOS @handle"""
    vid = e.get('id') or ''
    if e.get('ie_key') == 'YoutubeTab' and RE_CANAL.match(vid):
        th = [t.get('url') for t in (e.get('thumbnails') or []) if t.get('url')]
        if th:
            AVATAR[vid] = ('https:' + th[-1]) if th[-1].startswith('//') else th[-1]
        return '\t'.join(['c', vid, limpa(e.get('title') or e.get('channel')), str(int(e.get('channel_follower_count') or 0)),
                          limpa(e.get('uploader_id'))])
    if not RE_ID.match(vid):
        return None
    if '/shorts/' in (e.get('url') or '') and not e.get('duration'):
        e['duration'] = 60
    h = HIST.get(vid) or {}
    return '\t'.join(['v', vid, limpa(e.get('title')), limpa(e.get('channel') or e.get('uploader')),
                      limpa(e.get('channel_id') or e.get('uploader_id')), str(int(e.get('duration') or 0)), str(int(h.get('pos', 0)))])


def lista(url, pagina, curtos=True, lang='pt'):
    """10 itens da página; sem curtos (Shorts, ≤ 60 s), lê mais para completar 10."""
    pega = POR_PAGINA if curtos else POR_PAGINA * 2
    ini = (pagina - 1) * pega + 1
    with yt_dlp.YoutubeDL(opcoes(extract_flat='in_playlist', playlist_items=f'{ini}-{ini + pega - 1}', noplaylist=False,
                                 extractor_args={'youtube': {'lang': [lang]}})) as y:
        info = y.extract_info(url, download=False)
    ls = [l for l in (linha_video(e) for e in (info.get('entries') or []) if e) if l]
    if not curtos:
        ls = [l for l in ls if not (l[0] == 'v' and 0 < int(l.split('\t')[5]) <= 60)]
    if AVATAR:
        salva_json(AVATARES, AVATAR)
    return ls[:POR_PAGINA]


def busca(q, pagina, tipo='videos', ordem='relevancia', curtos=True):
    ESTAT['buscas'] += 1
    sp = SP.get((tipo, ordem)) or SP[(tipo, 'relevancia')] if tipo in ('videos', 'canais') else SP[('videos', 'relevancia')]
    # canais: inglês (em português "1,36 mi inscritos" vira 136 no yt-dlp)
    return lista(f'https://www.youtube.com/results?search_query={urllib.parse.quote_plus(q)}&sp={sp}', pagina, curtos,
                 'en' if tipo == 'canais' else 'pt')


def salva_json(arq, d):
    tmp = arq + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f:
        json.dump(d, f)
    os.replace(tmp, arq)


def carrega():
    try:
        with open(AVATARES, encoding='utf-8') as f:
            AVATAR.update(json.load(f))
    except (OSError, ValueError):
        pass
    try:
        with open(HISTORICO, encoding='utf-8') as f:
            for l in f:
                c = l.rstrip('\n').split('\t')
                if len(c) >= 7 and RE_ID.match(c[0]):
                    HIST.pop(c[0], None)
                    HIST[c[0]] = {'pos': int(c[1]), 'dur': int(c[2]), 'quando': int(c[3]), 'titulo': c[4], 'canal': c[5], 'canal_id': c[6]}
    except (OSError, ValueError):
        pass


def grava_historico():
    tmp = HISTORICO + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f:
        for vid, h in list(HIST.items())[-2000:]:
            f.write('\t'.join([vid, str(h['pos']), str(h['dur']), str(h['quando']), h['titulo'], h['canal'], h['canal_id']]) + '\n')
    os.replace(tmp, HISTORICO)


def muda_historico(corpo):
    """'ID\tPOS\tDUR\tTÍTULO\tCANAL\tCANAL_ID' (assistiu até POS) ou '-ID' (tira um) ou '-*' (limpa tudo)"""
    with TRAVA_HIST:
        l = corpo.strip()
        if l == '-*':
            HIST.clear()
        elif l.startswith('-'):
            HIST.pop(l[1:], None)
        else:
            c = l.split('\t')
            if len(c) < 3 or not RE_ID.match(c[0]):
                return False
            c += [''] * (6 - len(c))
            velho = HIST.pop(c[0], {})
            HIST[c[0]] = {'pos': max(0, int(c[1])), 'dur': max(0, int(c[2])), 'quando': int(time.time()),
                          'titulo': limpa(c[3]) or velho.get('titulo', ''), 'canal': limpa(c[4]) or velho.get('canal', ''),
                          'canal_id': limpa(c[5]) or velho.get('canal_id', '')}
        grava_historico()
        return True


def historico(pagina):
    itens = list(HIST.items())[::-1][(pagina - 1) * POR_PAGINA: pagina * POR_PAGINA]
    return ['\t'.join(['v', vid, h['titulo'], h['canal'], h['canal_id'], str(h['dur']), str(h['pos'])]) for vid, h in itens]


def avatar(cid):
    arq = os.path.join(CACHE, cid + '.png')
    if not os.path.exists(arq):
        url = AVATAR.get(cid)
        if not url:
            raise RuntimeError('canal sem foto conhecida')
        with urllib.request.urlopen(url, timeout=10) as r:
            img = Image.open(io.BytesIO(r.read())).convert('RGB')
        img = img.resize((64, 64), Image.LANCZOS).quantize(128)
        tmp = arq + '.tmp'
        img.save(tmp, 'PNG', optimize=True)
        os.replace(tmp, arq)
    with open(arq, 'rb') as f:
        return f.read()


def canal(cid, pagina, curtos=True):
    base = f'https://www.youtube.com/{cid}' if cid.startswith('@') else f'https://www.youtube.com/channel/{cid}'
    return lista(base + '/videos', pagina, curtos)


def favoritos():
    try:
        with open(FAVORITOS, encoding='utf-8') as f:
            return [l.rstrip('\n') for l in f if l.startswith('c\t')]
    except OSError:
        return []


def muda_favorito(corpo):
    with TRAVA_FAV:
        fav = favoritos()
        op, _, resto = corpo.strip().partition(' ')
        cid, _, nome = resto.partition('\t')
        if not RE_CANAL.match(cid):
            return False
        fav = [l for l in fav if l.split('\t')[1] != cid]
        if op == '+':
            fav.append(f'c\t{cid}\t{limpa(nome) or cid}')
        tmp = FAVORITOS + '.tmp'
        with open(tmp, 'w', encoding='utf-8') as f:
            f.write(''.join(l + '\n' for l in fav))
        os.replace(tmp, FAVORITOS)
        return True


def miniatura(vid):
    arq = os.path.join(CACHE, vid + '.png')
    if not os.path.exists(arq):
        with urllib.request.urlopen(f'https://i.ytimg.com/vi/{vid}/mqdefault.jpg', timeout=10) as r:
            img = Image.open(io.BytesIO(r.read())).convert('RGB')
        img = img.resize((160, 90), Image.LANCZOS).quantize(128, dither=Image.Dither.FLOYDSTEINBERG)
        tmp = arq + '.tmp'
        img.save(tmp, 'PNG', optimize=True)   # paleta: ~12 KB em vez de ~35 KB (10 por página no Wi-Fi fraco)
        os.replace(tmp, arq)
    with open(arq, 'rb') as f:
        return f.read()


VELOCIDADES = (0.5, 0.75, 1.0, 1.25, 1.5, 2.0)
LEGENDAS = ('pt', 'en', 'pt-auto')   # pt/en = legenda escrita (ou a automática do idioma); pt-auto = traduzida p/ português
DIR_LEG = '/tmp/legendas'


def legenda(vid, leg):
    """Baixa (com cache) a legenda do vídeo em .vtt e devolve o caminho; '' se não houver."""
    os.makedirs(DIR_LEG, exist_ok=True)
    arq = os.path.join(DIR_LEG, f'{vid}.{leg}.vtt')
    if os.path.exists(arq):
        return arq if os.path.getsize(arq) > 0 else ''
    try:
        with yt_dlp.YoutubeDL(opcoes(anonimo=True)) as y:
            info = y.extract_info(f'https://www.youtube.com/watch?v={vid}', download=False)
    except Exception as e:  # noqa: BLE001
        log('legenda: falhou', vid, str(e)[:120]); return ''
    manuais, autos = info.get('subtitles') or {}, info.get('automatic_captions') or {}
    lingua = 'pt' if leg.startswith('pt') else 'en'
    def acha(dic, nomes):
        for n in nomes:
            for k, fs in dic.items():
                if k == n or k.startswith(n + '-'):
                    for f in fs:
                        if f.get('ext') == 'vtt':
                            return f.get('url')
        return None
    nomes = ['pt-BR', 'pt'] if lingua == 'pt' else ['en', 'en-US', 'en-GB']
    url = acha(manuais, nomes) if leg != 'pt-auto' else None
    if not url:   # automática no idioma (o YouTube traduz a automática do idioma original)
        url = acha({k: v for k, v in autos.items() if not k.endswith('-orig')}, nomes)
    if not url:
        open(arq, 'w').close(); return ''
    try:
        dados = urllib.request.urlopen(url, timeout=30).read()
    except OSError as e:
        log('legenda: download', vid, e); return ''
    open(arq, 'wb').write(dados)
    return arq


def formatos(vid, alt):
    """(url_video, url_audio, recodificar, duração, altura_real) para a altura pedida."""
    # 18/12: com a conta (cookies) o yt-dlp usa o cliente "tv" e só sobram miniaturas (desafio "n" falha). O vídeo
    # vem sem conta (anúncios não existem aqui de qualquer jeito); a conta fica para as listas (Novidades, Meus canais).
    # Se sem conta não houver vídeo (restrição de idade etc.), tenta com a conta.
    info = None
    for anon in ((True, False) if conta() else (True,)):
        try:
            with yt_dlp.YoutubeDL(opcoes(anonimo=anon, format='best/bestvideo/bestaudio', ignore_no_formats_error=True)) as y:
                info = y.extract_info(f'https://www.youtube.com/watch?v={vid}', download=False)
            if any((f.get('vcodec') or '').startswith('avc1') for f in info.get('formats') or []):
                break
        except yt_dlp.utils.DownloadError as e:
            if not anon or not conta():
                raise
            log('video sem conta falhou, tentando com a conta:', str(e)[:120])
    fs = (info or {}).get('formats') or []
    if info.get('is_live'):   # ao vivo: HLS com vídeo e som juntos; a mais próxima da altura pedida, sem passar dela
        hls = [f for f in fs if (f.get('vcodec') or '').startswith('avc1') and (f.get('acodec') or 'none') != 'none'
               and f.get('height') and f.get('url')]
        if not hls:
            raise RuntimeError('transmissão ao vivo sem H.264')
        ok = [f for f in hls if f['height'] <= alt] or [min(hls, key=lambda f: f['height'])]
        v = max(ok, key=lambda f: (f['height'], f.get('tbr') or 0))
        return v['url'], None, v['height'] > alt, 0, v['height']
    avc = [f for f in fs if (f.get('vcodec') or '').startswith('avc1') and f.get('acodec') in (None, 'none')
           and f.get('height') and f.get('url') and f.get('protocol', 'https').startswith('http')]
    aud = [f for f in fs if (f.get('acodec') or '').startswith('mp4a') and f.get('vcodec') in (None, 'none') and f.get('url')]
    if not avc or not aud:
        raise RuntimeError('sem H.264/AAC para este vídeo')
    exato = [f for f in avc if f['height'] == alt]
    if exato:
        v, rec = max(exato, key=lambda f: f.get('tbr') or 0), False
    else:   # sem a altura exata (ex.: 180): a menor maior que ela, recodificada
        maiores = sorted((f for f in avc if f['height'] >= alt), key=lambda f: (f['height'], f.get('tbr') or 0))
        v, rec = (maiores[0] if maiores else max(avc, key=lambda f: f['height'])), True
    a = min(aud, key=lambda f: f.get('abr') or 999)   # AAC mais leve (128k) já é ótimo no tablet
    return v['url'], a['url'], rec, int(info.get('duration') or 0), v['height']


class Tratador(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    server_version = 'brisa-yt/' + VERSAO

    def log_message(self, fmt, *a):
        pass

    def _ok(self):
        q = urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query)
        dado = self.headers.get('X-YT-Token') or (q.get('k') or [''])[0]
        if hmac.compare_digest(dado.encode(), TOKEN.encode()):
            return True
        self._resp(403, b'proibido\n')
        log('acesso negado de', self.client_address[0])
        return False

    def _resp(self, cod, corpo, tipo='text/plain; charset=utf-8', extra=None):
        self.send_response(cod)
        self.send_header('Content-Type', tipo)
        self.send_header('Content-Length', str(len(corpo)))
        self.send_header('Cache-Control', 'no-store' if tipo.startswith('text') else 'max-age=86400')
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(corpo)

    def _linhas(self, ls):
        self._resp(200, ''.join(l + '\n' for l in ls).encode())

    def do_GET(self):
        u = urllib.parse.urlsplit(self.path)
        q = {k: v[0] for k, v in urllib.parse.parse_qs(u.query).items()}
        if not u.path.startswith('/yt/'):
            return self._resp(404, b'nao encontrado\n')
        if not self._ok():
            return
        rota = u.path[3:]
        try:
            pag = max(1, min(50, int(q.get('p', '1'))))
            curtos = q.get('curtos', '1') != '0'
            if rota == '/busca':
                texto = q.get('q', '').strip()[:200]
                return self._linhas(busca(texto, pag, q.get('tipo', 'videos'), q.get('ordem', 'relevancia'), curtos) if texto else [])
            if rota == '/canal':
                cid = q.get('id', '')
                if not RE_CANAL.match(cid):
                    return self._resp(400, b'canal invalido\n')
                return self._linhas(canal(cid, pag, curtos))
            if rota in ('/inscricoes', '/novidades'):   # da conta: canais que acompanha / vídeos novos deles
                if not conta():
                    return self._resp(401, b'entre na conta (Configuracoes) para ver seus canais\n')
                url = 'https://www.youtube.com/feed/channels' if rota == '/inscricoes' else 'https://www.youtube.com/feed/subscriptions'
                return self._linhas(lista(url, pag, curtos, 'en' if rota == '/inscricoes' else 'pt'))
            if rota == '/historico':
                return self._linhas(historico(pag))
            if rota.startswith('/avatar/') and rota.endswith('.png') and RE_CANAL.match(rota[8:-4]):
                return self._resp(200, avatar(rota[8:-4]), 'image/png')
            if rota == '/favoritos':
                return self._linhas(favoritos())
            if rota.startswith('/mini/') and rota.endswith('.png') and RE_ID.match(rota[6:-4]):
                return self._resp(200, miniatura(rota[6:-4]), 'image/png')
            if rota.startswith('/video/') and RE_ID.match(rota[7:]):
                vel = float(q.get('v', '1') or 1)
                vel = min(VELOCIDADES, key=lambda x: abs(x - vel))
                leg = q.get('leg', '')
                leg = leg if leg in LEGENDAS else ''
                return self._video(rota[7:], int(q.get('q', '360')), max(0, int(q.get('t', '0'))), vel, leg)
            if rota == '/estado':
                return self._resp(200, (f'versao={VERSAO} yt_dlp={yt_dlp.version.__version__} '
                                        f'conta={conta() or "anonimo"} '
                                        f'buscas={ESTAT["buscas"]} videos={ESTAT["videos"]}\n').encode())
        except Exception as e:  # noqa: BLE001 (o tablet recebe a mensagem e mostra)
            log('erro', rota, repr(e)[:300])
            return self._resp(502, f'erro: {limpa(str(e))[:200]}\n'.encode())
        self._resp(404, b'nao encontrado\n')

    def do_POST(self):
        u = urllib.parse.urlsplit(self.path)
        n = int(self.headers.get('Content-Length') or 0)
        corpo = self.rfile.read(min(n, 4096)).decode('utf-8', 'replace') if n > 0 else ''
        if u.path not in ('/yt/favoritos', '/yt/historico'):
            return self._resp(404, b'nao encontrado\n')
        if not self._ok():
            return
        if u.path == '/yt/historico':
            return self._resp(200, b'ok\n') if muda_historico(corpo) else self._resp(400, b'pedido invalido\n')
        ok = muda_favorito(corpo)
        self._linhas(favoritos()) if ok else self._resp(400, b'pedido invalido\n')

    def _video(self, vid, alt, t, vel=1.0, leg=''):
        alt = min(ALTURAS, key=lambda a: abs(a - alt))
        uv, ua, rec, dur, alt_real = formatos(vid, alt)
        ESTAT['videos'] += 1
        arq_leg = legenda(vid, leg) if leg and ua else ''
        extra = ua and (vel != 1.0 or arq_leg)   # 18/12: velocidade e legenda = recodifica (não vale ao vivo)
        log(f'video {vid} {alt}p (fonte {alt_real}p, {"recodifica" if rec or extra else "remux"}) t={t}s'
            f'{f" v={vel}" if vel != 1.0 else ""}{f" leg={leg}" + ("" if arq_leg else " (sem legenda)") if leg else ""}')
        if ua:
            cmd = ['ffmpeg', '-nostdin', '-loglevel', 'error', '-reconnect', '1', '-reconnect_streamed', '1',
                   '-ss', str(t), '-i', uv, '-reconnect', '1', '-reconnect_streamed', '1', '-ss', str(t), '-i', ua,
                   '-map', '0:v:0', '-map', '1:a:0']
        else:   # ao vivo (HLS: vídeo e som no mesmo fluxo; sem pular)
            cmd = ['ffmpeg', '-nostdin', '-loglevel', 'error', '-analyzeduration', '8M', '-probesize', '8M',
                   '-i', uv, '-map', '0:v:0', '-map', '0:a:0']
        if extra:
            # tempo da fonte = t + tempo de saída × vel; a legenda é queimada no tempo da fonte, antes da velocidade
            vf = [f'scale=-2:{alt}']
            if arq_leg:
                tam = max(14, alt // 16)
                vf += [f'setpts=PTS+{t}/TB',
                       f"subtitles={arq_leg}:force_style='FontName=DejaVu Sans,FontSize={tam},Outline=2,Shadow=0,MarginV={max(6, alt // 30)}'",
                       f'setpts=PTS-{t}/TB']
            if vel != 1.0:
                vf.append(f'setpts=PTS/{vel}')
            cmd += ['-vf', ','.join(vf), '-c:v', 'libx264', '-preset', 'veryfast', '-profile:v', 'baseline',
                    '-level', '3.0', '-b:v', f'{max(250, alt * 2)}k', '-maxrate', f'{alt * 3}k', '-bufsize', f'{alt * 4}k',
                    '-g', '60', '-pix_fmt', 'yuv420p']
        elif rec:
            cmd += ['-vf', f'scale=-2:{alt}', '-c:v', 'libx264', '-preset', 'veryfast', '-profile:v', 'baseline',
                    '-level', '3.0', '-b:v', f'{max(250, alt * 2)}k', '-maxrate', f'{alt * 3}k', '-bufsize', f'{alt * 4}k',
                    '-g', '60', '-pix_fmt', 'yuv420p']
        else:
            cmd += ['-c:v', 'copy']
        if extra and vel != 1.0:
            cmd += ['-af', f'atempo={vel}', '-c:a', 'aac', '-b:a', '96k']   # atempo: muda a velocidade sem afinar a voz
        elif not ua:
            # 18/12: ao vivo (HLS) o AAC às vezes chega sem os dados de configuração no começo e o Matroska recusa
            # ("Error parsing AAC extradata"): recodificar só o som (barato) resolve
            cmd += ['-c:a', 'aac', '-b:a', '96k']
        else:
            cmd += ['-c:a', 'copy']
        cmd += ['-f', 'matroska', '-live', '1', 'pipe:1']
        self.send_response(200)
        self.send_header('Content-Type', 'video/x-matroska')
        self.send_header('X-Duracao', str(dur))
        self.send_header('X-Velocidade', str(vel if ua else 1.0))
        self.send_header('X-AoVivo', '0' if ua else '1')   # 18/12: o Vídeos esconde 1×/CC e o pulo na barra
        self.send_header('X-Legenda', leg if arq_leg else '')
        self.send_header('Connection', 'close')
        self.end_headers()
        self.close_connection = True
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            while True:
                b = p.stdout.read1(65536) if hasattr(p.stdout, 'read1') else p.stdout.read(65536)
                if not b:
                    break
                self.wfile.write(b)
        except OSError:
            pass   # o tablet fechou (voltar, pular, outra qualidade)
        finally:
            p.kill()
            err = p.stderr.read().decode('utf-8', 'replace').strip()
            p.wait()
            if err:
                log('ffmpeg:', err[:300])


class Servidor(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


if __name__ == '__main__':
    carrega()
    h, _, porta = ESCUTA.rpartition(':')
    log(f'brisa-yt {VERSAO} em {ESCUTA}, yt-dlp {yt_dlp.version.__version__}, '
        f'conta: {conta() or "anônimo"}')
    Servidor((h, int(porta)), Tratador).serve_forever()
