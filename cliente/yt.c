/*
 * yt.c — Brisa YT 0.2 (18/12/2026): YouTube no tablet, com o trabalho pesado no servidor.
 *
 * O servidor (projetos/brisa-yt/servidor) busca, lista e entrega o vídeo pronto para o VPU (H.264 ≤ 480p em
 * Matroska). Aqui só chegam TEXTO (listas TSV, 10 por página) e miniaturas PNG (160x90, avatares 64x64); o vídeo toca
 * no app Vídeos (`videos --rede URL TÍTULO INÍCIO`, decodificação no VPU).
 * Telas: início (canais favoritos), busca com abas Vídeos | Canais, canal (☆ favoritar), histórico; ⚙ Configurações.
 * 0.3: início com abas Novidades (vídeos novos dos canais inscritos) | Meus canais (inscrições da conta) | Favoritos.
 * 0.2: dois toques para abrir (o toque impreciso não abre vídeo sem querer), ordem da busca, Shorts, histórico com
 *      "continuar de onde parei" (barra vermelha na miniatura), decodificar na CPU, qualidade nas Configurações.
 * Configuração: /mnt/sd/yt.conf (servidor=http://IP:8097  token=...), 600. Opções: estacao.conf (yt_*).
 * A rede roda numa thread (a tela nunca espera o servidor); X só na thread principal.
 * 0.5 (24/12, F6b do docs/36): texto responsivo (EST_TEXTO_RESPONSIVO: abrevia/"…" em vez de encolher), retrato próprio
 *      (abas, botão do canal, Configurações em uma coluna, painel da conta que cresce) e prévia sem X nem rede:
 *      YT_PNG=arq YT_W/YT_H YT_TELA=inicio|meus|favs|favsvazio|busca|canal|hist|campo|conf|conta|semservidor.
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <cairo/cairo-xlib.h>
#include <pthread.h>
#include <time.h>
#include <fcntl.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <errno.h>
#include <ctype.h>
#include "estacao.h"

#define TOPO 60
#define ABAS 52
#define LINHA 104
#define LINHA_C 84
#define POR_PAG 10
#define MAXFAV 60

typedef struct { char tipo, id[80], titulo[220], canal[120], canal_id[80], handle[80]; int dur, pos; long inscritos; cairo_surface_t *mini; } Item;
typedef struct { char id[80], nome[120]; } Fav;
enum { V_INICIO, V_BUSCA, V_CANAL, V_HIST };
enum { R_LISTA, R_FAVS, R_NADA, R_ESTADO, R_TELA };

static Display *d; static Window win; static int W = 800, H = 440, scr;
static cairo_surface_t *sup; static cairo_t *cr;
static char srv_host[128], srv_porta[8] = "80", token[128];
static char tela_token[128], tela_pref[64] = "/tela";   /* conta opcional pelo navegador do Navegador Brisa (/mnt/sd/tela.conf) */
static char conta_txt[64] = "verificando…"; static int logado, estado_novo, aba_inicio = 2, estado_visto;
/* estado compartilhado com a thread de rede */
static pthread_mutex_t trava = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t tem_job = PTHREAD_COND_INITIALIZER;
static Item itens[POR_PAG]; static int nitens, geracao; static Fav favs[MAXFAV]; static int nfavs;
static char estado[200];
typedef struct { int ativo, resposta; char metodo[8], cam[700], corpo[400]; } Job;
static Job fila[8]; static int nfila;
static int acorda[2] = {-1, -1};
/* interface (só a thread principal) */
static int vista = V_INICIO, vista_ant = V_INICIO, pagina = 1, rol, aba_canais, marcado = -1, conf_aberta;
static char busca[200], canal_id[80], canal_nome[120];
static char campo[200]; static int editando;
static struct { int dois_toques, continuar, curtos, historico, cpu, qualidade, ordem, vel, leg; } op;   /* vel: índice em VEL; leg: 0 = sem */
static const char *VEL_TXT[5] = {"0,75×", "1×", "1,25×", "1,5×", "2×"}, *VEL_URL[5] = {"0.75", "1", "1.25", "1.5", "2"};
static const char *LEG_TXT[4] = {"Sem", "Português", "Inglês", "Traduzida"}, *LEG_URL[4] = {"", "pt", "en", "pt-auto"};
static const char *ORDEM_ID[4] = {"relevancia", "recentes", "vistos", "avaliados"};
static const char *ORDEM_ROT[4] = {"Relevância", "Recentes", "Mais vistos", "Curtidos"};
static struct { char id[16], titulo[220], canal[120], canal_id[80]; } tocando;
static time_t pos_mtime;

static void avisa(void) { if (acorda[1] >= 0) { char c = 1; if (write(acorda[1], &c, 1) < 0) {} } }

/* ---------------------------------------------------------------- configuração */
static int le_conf(void) {
    FILE *f = fopen(getenv("YT_CONF") ? getenv("YT_CONF") : "/mnt/sd/yt.conf", "r"); if (!f) return -1;
    char l[300], url[200] = "";
    while (fgets(l, sizeof l, f)) {
        l[strcspn(l, "\r\n")] = 0;
        if (!strncmp(l, "servidor=", 9)) snprintf(url, sizeof url, "%.199s", l + 9);
        else if (!strncmp(l, "token=", 6)) snprintf(token, sizeof token, "%.127s", l + 6);
    }
    fclose(f);
    const char *u = !strncmp(url, "http://", 7) ? url + 7 : url;
    snprintf(srv_host, sizeof srv_host, "%.*s", (int)strcspn(u, "/"), u);
    char *dp = strchr(srv_host, ':'); if (dp) { *dp = 0; snprintf(srv_porta, sizeof srv_porta, "%.7s", dp + 1); }
    return srv_host[0] && token[0] ? 0 : -1;
}
static void le_tela_conf(void) {
    FILE *f = fopen("/mnt/sd/tela.conf", "r"); if (!f) return;
    char l[300];
    while (fgets(l, sizeof l, f)) {
        l[strcspn(l, "\r\n")] = 0;
        if (!strncmp(l, "token=", 6)) snprintf(tela_token, sizeof tela_token, "%.127s", l + 6);
        else if (!strncmp(l, "servidor=", 9)) { char *u = strstr(l + 9, "://"); u = u ? strchr(u + 3, '/') : NULL; if (u && u[1]) snprintf(tela_pref, sizeof tela_pref, "%.63s", u); }
    }
    fclose(f);
}
static void op_carrega(void) {
    op.dois_toques = conf_le_int("yt_dois_toques", 1); op.continuar = conf_le_int("yt_continuar", 1);
    op.curtos = conf_le_int("yt_curtos", 1); op.historico = conf_le_int("yt_historico", 1); op.cpu = conf_le_int("yt_cpu", 0);
    op.qualidade = conf_le_int("yt_qualidade", 360); op.ordem = conf_le_int("yt_ordem", 0);
    if (op.qualidade != 180 && op.qualidade != 240 && op.qualidade != 360 && op.qualidade != 480 && op.qualidade != 720) op.qualidade = 360;
    if (op.ordem < 0 || op.ordem > 3) op.ordem = 0;
    op.vel = conf_le_int("yt_vel", 1); if (op.vel < 0 || op.vel > 4) op.vel = 1;
    op.leg = conf_le_int("yt_legenda", 0); if (op.leg < 0 || op.leg > 3) op.leg = 0;
}
static void op_grava(const char *k, int v) { char t[16]; snprintf(t, sizeof t, "%d", v); conf_grava(k, t); }

/* ---------------------------------------------------------------- HTTP (HTTP/1.0, resposta inteira) */
static int http_cab(const char *metodo, const char *cam, const char *corpo, char **out, size_t *nout, const char *cab, const char *tk);
static int http(const char *metodo, const char *cam, const char *corpo, char **out, size_t *nout) {
    return http_cab(metodo, cam, corpo, out, nout, "X-YT-Token", token);
}
static int http_cab(const char *metodo, const char *cam, const char *corpo, char **out, size_t *nout, const char *cab, const char *tk) {
    *out = NULL; *nout = 0;
    struct addrinfo dica = {0}, *r = NULL; dica.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(srv_host, srv_porta, &dica, &r) || !r) return -1;
    int fd = socket(r->ai_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval to = {30, 0};
    if (fd >= 0) { setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof to); setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &to, sizeof to); }
    if (fd < 0 || connect(fd, r->ai_addr, r->ai_addrlen)) { freeaddrinfo(r); if (fd >= 0) close(fd); return -1; }
    freeaddrinfo(r);
    char ped[1200]; size_t nc = corpo ? strlen(corpo) : 0;
    int n = snprintf(ped, sizeof ped, "%s %s HTTP/1.0\r\nHost: %s\r\n%s: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                     metodo, cam, srv_host, cab, tk, nc);
    if (write(fd, ped, n) != n || (nc && write(fd, corpo, nc) != (ssize_t)nc)) { close(fd); return -1; }
    size_t cap = 65536, k = 0; char *b = malloc(cap);
    for (;;) {
        if (k + 4096 > cap) { cap *= 2; char *nb = realloc(b, cap); if (!nb) break; b = nb; }
        ssize_t m = read(fd, b + k, cap - k - 1);
        if (m < 0 && errno == EINTR) continue;
        if (m <= 0) break;
        k += m;
        if (k > 4 << 20) break;
    }
    close(fd); b[k] = 0;
    char *sep = strstr(b, "\r\n\r\n");
    if (strncmp(b, "HTTP/1.", 7) || !sep) { free(b); return -1; }
    int cod = atoi(b + 9); size_t ini = sep + 4 - b;
    memmove(b, b + ini, k - ini + 1); *out = b; *nout = k - ini;
    return cod;
}
static void codifica(const char *s, char *o, size_t on) {   /* %XX para a query */
    size_t k = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && k + 4 < on; p++)
        if (isalnum(*p) || strchr("-_.~", *p)) o[k++] = *p; else k += snprintf(o + k, on - k, "%%%02X", *p);
    o[k] = 0;
}

/* ---------------------------------------------------------------- thread de rede */
static void copia_campo(char *dst, size_t n, char **p) {   /* próximo campo TSV */
    char *t = strchr(*p, '\t'); size_t l = t ? (size_t)(t - *p) : strlen(*p);
    snprintf(dst, n, "%.*s", (int)(l < n ? l : n - 1), *p); *p = t ? t + 1 : *p + l;
}
static void le_favs(char *b) {
    nfavs = 0;
    for (char *l = strtok(b, "\n"); l && nfavs < MAXFAV; l = strtok(NULL, "\n")) {
        if (strncmp(l, "c\t", 2)) continue;
        char *p = l + 2; copia_campo(favs[nfavs].id, sizeof favs[nfavs].id, &p); copia_campo(favs[nfavs].nome, sizeof favs[nfavs].nome, &p);
        nfavs++;
    }
}
static cairo_status_t le_png(void *u, unsigned char *dst, unsigned int n) {
    char **p = u; memcpy(dst, p[0], n); p[0] += n; return CAIRO_STATUS_SUCCESS;
}
static void *rede(void *u) {
    (void)u;
    for (;;) {
        pthread_mutex_lock(&trava);
        while (!nfila) pthread_cond_wait(&tem_job, &trava);
        Job j = fila[0]; memmove(fila, fila + 1, sizeof(Job) * (nfila - 1)); nfila--;
        pthread_mutex_unlock(&trava);
        char *b = NULL; size_t nb = 0;
        int cod = j.resposta == R_TELA ? http_cab(j.metodo, j.cam, j.corpo, &b, &nb, "X-Tela-Token", tela_token)
                                       : http(j.metodo, j.cam, j.corpo[0] ? j.corpo : NULL, &b, &nb);
        if (j.resposta == R_NADA || j.resposta == R_TELA) { free(b); continue; }
        if (j.resposta == R_ESTADO) {
            pthread_mutex_lock(&trava);
            char *c = cod == 200 && b ? strstr(b, "conta=") : NULL;
            if (!c) snprintf(conta_txt, sizeof conta_txt, "servidor sem resposta"), logado = 0;
            else {
                c += 6; c[strcspn(c, " \n")] = 0; logado = strcmp(c, "anonimo") != 0;
                snprintf(conta_txt, sizeof conta_txt, "%s", !strcmp(c, "firefox") ? "conectada (pelo navegador do servidor)" : logado ? "conectada (cookies)" : "anônimo (sem login)");
            }
            estado_novo = 1;
            pthread_mutex_unlock(&trava); free(b); avisa(); continue;
        }
        if (j.resposta == R_FAVS) {
            pthread_mutex_lock(&trava);
            if (cod == 200) le_favs(b); else snprintf(estado, sizeof estado, cod < 0 ? "Sem conexão com o servidor" : "Servidor recusou (%d)", cod);
            pthread_mutex_unlock(&trava); free(b); avisa(); continue;
        }
        Item novos[POR_PAG]; int n = 0;
        if (cod == 200)
            for (char *l = strtok(b, "\n"); l && n < POR_PAG; l = strtok(NULL, "\n")) {
                Item *it = &novos[n]; memset(it, 0, sizeof *it); char *p = l + 2, t[24];
                if (!strncmp(l, "v\t", 2)) {
                    it->tipo = 'v';
                    copia_campo(it->id, sizeof it->id, &p); copia_campo(it->titulo, sizeof it->titulo, &p);
                    copia_campo(it->canal, sizeof it->canal, &p); copia_campo(it->canal_id, sizeof it->canal_id, &p);
                    copia_campo(t, sizeof t, &p); it->dur = atoi(t); copia_campo(t, sizeof t, &p); it->pos = atoi(t);
                } else if (!strncmp(l, "c\t", 2)) {
                    it->tipo = 'c';
                    copia_campo(it->id, sizeof it->id, &p); copia_campo(it->titulo, sizeof it->titulo, &p);
                    copia_campo(t, sizeof t, &p); it->inscritos = atol(t); copia_campo(it->handle, sizeof it->handle, &p);
                    memcpy(it->canal_id, it->id, sizeof it->canal_id); snprintf(it->canal, sizeof it->canal, "%.119s", it->titulo);
                } else continue;
                n++;
            }
        pthread_mutex_lock(&trava);
        int g = ++geracao;
        for (int i = 0; i < nitens; i++) if (itens[i].mini) cairo_surface_destroy(itens[i].mini);
        memcpy(itens, novos, sizeof(Item) * n); nitens = n;
        if (cod == 200) snprintf(estado, sizeof estado, n ? "" : "Nada encontrado");
        else if (cod == 401) { char *m = b ? b : (char *)""; m[strcspn(m, "\n")] = 0; snprintf(estado, sizeof estado, "Para ver seus canais: %.150s", m); }
        else if (cod == 403) snprintf(estado, sizeof estado, "Token recusado (veja /mnt/sd/yt.conf)");
        else if (cod < 0) snprintf(estado, sizeof estado, "Sem conexão com o servidor %s", srv_host);
        else { char *m = b ? b : (char *)""; m[strcspn(m, "\n")] = 0; snprintf(estado, sizeof estado, "Servidor: %.150s", m); }
        Item cp[POR_PAG]; memcpy(cp, itens, sizeof(Item) * n);
        pthread_mutex_unlock(&trava); free(b); avisa();
        for (int i = 0; i < n; i++) {   /* miniaturas, uma a uma (a lista já está na tela) */
            pthread_mutex_lock(&trava); int outra = g != geracao || nfila; pthread_mutex_unlock(&trava);
            if (outra) break;
            char cam[200]; snprintf(cam, sizeof cam, cp[i].tipo == 'c' ? "/yt/avatar/%s.png" : "/yt/mini/%s.png", cp[i].id);
            if (http("GET", cam, NULL, &b, &nb) == 200 && nb > 8) {
                char *p[1] = {b}; cairo_surface_t *s = cairo_image_surface_create_from_png_stream(le_png, p);
                pthread_mutex_lock(&trava);
                if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS && g == geracao && i < nitens && !itens[i].mini) itens[i].mini = s, s = NULL;
                pthread_mutex_unlock(&trava);
                if (s) cairo_surface_destroy(s);
                avisa();
            }
            free(b); b = NULL;
        }
    }
    return NULL;
}
static void pede(const char *metodo, const char *cam, const char *corpo, int resposta) {
    pthread_mutex_lock(&trava);
    if (resposta == R_LISTA) {   /* lista nova: descarta pedidos de lista ainda na fila */
        int k = 0; for (int i = 0; i < nfila; i++) if (fila[i].resposta != R_LISTA) fila[k++] = fila[i];
        nfila = k;
        snprintf(estado, sizeof estado, "Carregando…");
        for (int i = 0; i < nitens; i++) if (itens[i].mini) cairo_surface_destroy(itens[i].mini);
        nitens = 0; geracao++;
    }
    if (nfila < 8) {
        Job *j = &fila[nfila++]; memset(j, 0, sizeof *j); j->resposta = resposta;
        snprintf(j->metodo, sizeof j->metodo, "%s", metodo); snprintf(j->cam, sizeof j->cam, "%s", cam);
        if (corpo) snprintf(j->corpo, sizeof j->corpo, "%s", corpo);
    }
    pthread_cond_signal(&tem_job);
    pthread_mutex_unlock(&trava);
}

/* ---------------------------------------------------------------- ações */
static void teclado(int mostrar) { if (mostrar) est_foca(d, win); est_executa(mostrar ? "teclado mostrar" : "teclado esconder"); }
static void carrega_lista(void) {
    char cam[700], q[600];
    marcado = -1;
    if (vista == V_BUSCA) {
        codifica(busca, q, sizeof q);
        snprintf(cam, sizeof cam, "/yt/busca?q=%s&p=%d&tipo=%s&ordem=%s&curtos=%d", q, pagina, aba_canais ? "canais" : "videos",
                 ORDEM_ID[op.ordem], op.curtos);
    } else if (vista == V_CANAL) { codifica(canal_id, q, sizeof q); snprintf(cam, sizeof cam, "/yt/canal?id=%s&p=%d&curtos=%d", q, pagina, op.curtos); }
    else if (vista == V_HIST) snprintf(cam, sizeof cam, "/yt/historico?p=%d", pagina);
    else if (vista == V_INICIO && aba_inicio < 2) snprintf(cam, sizeof cam, "/yt/%s?p=%d&curtos=%d", aba_inicio ? "inscricoes" : "novidades", pagina, op.curtos);
    else return;
    pede("GET", cam, NULL, R_LISTA);
}
static void abre_campo(void) { snprintf(campo, sizeof campo, "%s", busca); editando = 1; est_mt.tudo = campo[0] != 0; teclado(1); }
static void fecha_campo(int buscar) {
    editando = 0; est_mt.aberto = 0; est_mt.tudo = 0; teclado(0);
    if (buscar && campo[0]) { snprintf(busca, sizeof busca, "%s", campo); vista = V_BUSCA; pagina = 1; rol = 0; carrega_lista(); }
}
static void abre_canal(const char *id, const char *nome) {
    if (vista != V_CANAL) vista_ant = vista;
    snprintf(canal_id, sizeof canal_id, "%s", id); snprintf(canal_nome, sizeof canal_nome, "%s", nome);
    vista = V_CANAL; pagina = 1; rol = 0; carrega_lista();
}
static int rol_max = 1 << 30;   /* limite da rolagem (calculado no desenho) */
static void vai_pagina(int p) { if (p < 1) return; pagina = p; rol = 0; carrega_lista(); }
static void toca(int i) {
    pthread_mutex_lock(&trava);
    if (i >= nitens || itens[i].tipo != 'v') { pthread_mutex_unlock(&trava); return; }
    Item it = itens[i]; it.mini = NULL;
    pthread_mutex_unlock(&trava);
    char url[300], ini[16]; snprintf(url, sizeof url, "http://%s:%s/yt/video/%s?q=%d&v=%s&leg=%s", srv_host, srv_porta, it.id, op.qualidade,
                                     VEL_URL[op.vel], LEG_URL[op.leg]);   /* 18/12: velocidade e legenda (o Vídeos troca na hora) */
    int t = op.continuar && it.pos > 10 && (it.dur <= 0 || it.pos < it.dur - 15) ? it.pos - 3 : 0;
    snprintf(ini, sizeof ini, "%d", t);
    snprintf(tocando.id, sizeof tocando.id, "%s", it.id); snprintf(tocando.titulo, sizeof tocando.titulo, "%s", it.titulo);
    snprintf(tocando.canal, sizeof tocando.canal, "%s", it.canal); snprintf(tocando.canal_id, sizeof tocando.canal_id, "%s", it.canal_id);
    pid_t p = fork();   /* fork duplo (sem zumbi); token pelo ambiente, não na linha de comando */
    if (p == 0) {
        if (fork() == 0) {
            setsid(); setenv("BRISA_YT_TOKEN", token, 1); if (op.cpu) setenv("VIDEOS_SW", "1", 1);
            execlp("videos", "videos", "--rede", url, it.titulo, ini, (char *)NULL); _exit(127);
        }
        _exit(0);
    }
    if (p > 0) waitpid(p, NULL, 0);
}
/* o Vídeos grava a posição em /tmp/videos-rede.pos (URL, pos, dur): vira histórico no servidor */
static void confere_posicao(void) {
    struct stat st; if (stat("/tmp/videos-rede.pos", &st) || st.st_mtime == pos_mtime) return;
    pos_mtime = st.st_mtime;
    FILE *f = fopen("/tmp/videos-rede.pos", "r"); if (!f) return;
    char l[800]; if (!fgets(l, sizeof l, f)) { fclose(f); return; }
    fclose(f);
    char *v = strstr(l, "/yt/video/"); if (!v) return;
    v += 10; char id[16]; snprintf(id, sizeof id, "%.*s", (int)strcspn(v, "?\t"), v);
    char *tab = strchr(l, '\t'); if (!tab) return;
    int pos = atoi(tab + 1), dur = 0; char *tab2 = strchr(tab + 1, '\t'); if (tab2) dur = atoi(tab2 + 1);
    pthread_mutex_lock(&trava);
    for (int i = 0; i < nitens; i++) if (itens[i].tipo == 'v' && !strcmp(itens[i].id, id)) itens[i].pos = pos;
    pthread_mutex_unlock(&trava);
    if (!op.historico) return;
    char corpo[400];
    int mesmo = !strcmp(id, tocando.id);
    snprintf(corpo, sizeof corpo, "%s\t%d\t%d\t%.150s\t%.100s\t%.70s", id, pos, dur, mesmo ? tocando.titulo : "", mesmo ? tocando.canal : "", mesmo ? tocando.canal_id : "");
    pede("POST", "/yt/historico", corpo, R_NADA);
}
static int eh_favorito(const char *id) { for (int i = 0; i < nfavs; i++) if (!strcmp(favs[i].id, id)) return 1; return 0; }
static void muda_favorito(const char *id, const char *nome) {
    char corpo[300];
    if (eh_favorito(id)) snprintf(corpo, sizeof corpo, "- %s", id); else snprintf(corpo, sizeof corpo, "+ %s\t%s", id, nome);
    pede("POST", "/yt/favoritos", corpo, R_FAVS);
}

/* ---------------------------------------------------------------- desenho */
static void botao(double x, double y, double w, double h, const char *rot, const char *cor, int id) {
    est_botao(cr, x, y, w, h, rot, cor, 15); zona(x, y, w, h, id);
}
static void icone_botao(double x, double y, double w, double h, const char *glifo, const char *cor, int id) {
    est_cor(cr, cor, 1); est_ret(cr, x, y, w, h, 12); cairo_fill(cr);
    est_glifo(cr, glifo, x + w / 2, y + h / 2, 22, "#ffffff", 1); zona(x, y, w, h, id);
}
/* título em até 2 linhas (quebra por palavra; "…" no fim se não couber) */
static void titulo2(const char *s, double x, double y, double maxw, double tam) {
    cairo_select_font_face(cr, "DejaVu Sans", 0, CAIRO_FONT_WEIGHT_BOLD); cairo_set_font_size(cr, tam * EST_FONTE);
    char l[2][240] = {"", ""}; int li = 0; const char *p = s;
    while (*p && li < 2) {
        const char *e = p; while (*e && *e != ' ') e++;
        char tent[240]; snprintf(tent, sizeof tent, "%.110s%s%.*s", l[li], l[li][0] ? " " : "", (int)(e - p < 120 ? e - p : 120), p);
        cairo_text_extents_t te; cairo_text_extents(cr, tent, &te);
        if (te.x_advance <= maxw || !l[li][0]) { snprintf(l[li], sizeof l[li], "%s", tent); p = *e ? e + 1 : e; }
        else li++;
    }
    if (*p && li >= 1) {   /* sobrou texto: reticências na 2ª linha */
        size_t n = strlen(l[1]); char t[250];
        for (;;) {
            snprintf(t, sizeof t, "%.*s…", (int)n, l[1]); cairo_text_extents_t te; cairo_text_extents(cr, t, &te);
            if (te.x_advance <= maxw || n == 0) break;
            n--; while (n > 0 && ((unsigned char)l[1][n] & 0xC0) == 0x80) n--;
        }
        snprintf(l[1], sizeof l[1], "%.236s", t);
    }
    for (int i = 0; i < 2; i++) if (l[i][0]) {
        cairo_text_extents_t te; cairo_text_extents(cr, l[i], &te); int cortou = 0;
        if (te.x_advance > maxw) {   /* F6b: palavra sozinha maior que a linha (URL, nome colado): "…" */
            size_t n = strlen(l[i]); char t[250];
            do { n = est_utf8_volta(l[i], n); snprintf(t, sizeof t, "%.*s…", (int)n, l[i]); cairo_text_extents(cr, t, &te); } while (te.x_advance > maxw && n > 1);
            snprintf(l[i], sizeof l[i], "%.236s", t); cortou = 1;
        }
        size_t k = strlen(l[i]); if (k >= 3 && !strcmp(l[i] + k - 3, "…")) cortou = 1;
        cairo_move_to(cr, x, y + i * (tam + 5) * EST_FONTE); cairo_show_text(cr, l[i]); cairo_new_path(cr);
        if (est_tlog_ok) est_tlog(cr, l[i], x, y + i * (tam + 5) * EST_FONTE, te.x_advance, tam * EST_FONTE, cortou, 0, est_piso(tam * EST_FONTE));
    }
}
static void numero_curto(long n, char *o, size_t on) {   /* 1360000 → "1,4 mi" */
    if (n >= 1000000) snprintf(o, on, "%.1f mi", n / 1e6); else if (n >= 1000) snprintf(o, on, "%.0f mil", n / 1e3); else snprintf(o, on, "%ld", n);
    char *v = strchr(o, '.'); if (v) *v = ',';
}
static void moldura_marcada(double x, double y, double w, double h) {   /* 1º toque (dois toques): marca a linha */
    est_cor(cr, T.destaque, 0.16); est_ret(cr, x, y, w, h, 12); cairo_fill(cr);
    est_cor(cr, T.destaque, 1); cairo_set_line_width(cr, 3); est_ret(cr, x + 1.5, y + 1.5, w - 3, h - 3, 11); cairo_stroke(cr);
}
static void chave_lig(double x, double cy, int lig) {
    est_cor(cr, lig ? T.ok : T.texto2, lig ? 1 : 0.45); est_ret(cr, x, cy - 15, 54, 30, 15); cairo_fill(cr);
    est_cor(cr, "#ffffff", 1); cairo_arc(cr, lig ? x + 39 : x + 15, cy, 11, 0, 2 * M_PI); cairo_fill(cr);
}
static void desenha_conf(void) {
    est_cor(cr, "#000000", 0.45); cairo_paint(cr); zonas_limpa();
    double mx = 8, py = 4, mw = W - 16, ph = H - 8;
    est_cartao(cr, mx, py, mw, ph, 0);
    est_cor(cr, T.texto, 1); est_texto(cr, "Configurações do Brisa YT", mx + 18, py + 32, 17, 1, 0, mw - 200);
    est_pilula(cr, mx + mw - 18 - 130, py + 10, 130, 40, "Pronto", T.destaque, 0, 14); zona(mx + mw - 18 - 130, py + 6, 130, 48, 950);
    /* F6b: no retrato (janela estreita) as duas colunas viram uma só: chaves em cima, escolhas embaixo */
    int uma = W < 640;
    double cw = uma ? mw - 36 : (mw - 36 - 12) / 2, c0 = mx + 18, r0 = py + 58, rh = uma ? (ph - 66 - 24) / 10 : (ph - 66) / 5; if (rh > 70) rh = 70;
    double c1 = uma ? c0 : c0 + cw + 12, r1 = uma ? r0 + 5 * rh + 6 : r0;   /* r1: topo da coluna das escolhas */
    for (int col = 0; col < 2; col++) { est_cor(cr, T.escuro ? "#0e151d" : "#eef3f8", T.escuro ? 0.6 : 0.8); est_ret(cr, col ? c1 : c0, col ? r1 : r0, cw, rh * 5, 12); cairo_fill(cr); }
    static const char *ROT[5] = {"Dois toques para abrir", "Continuar de onde parei", "Mostrar Shorts", "Guardar histórico", "Decodificar na CPU"};
    static const char *SUB[5] = {"o 1º toque marca, o 2º abre", "volta ao ponto em que parou", "vídeos curtos (até 1 min)",
                                 "lembra o que já foi assistido", "sem o VPU (mais lento; teste)"};
    int val[5] = {op.dois_toques, op.continuar, op.curtos, op.historico, op.cpu};
    for (int k = 0; k < 5; k++) {
        double ry = r0 + k * rh;
        if (k) { est_cor(cr, T.texto2, 0.18); cairo_rectangle(cr, c0 + 14, ry, cw - 28, 1); cairo_fill(cr); }
        est_cor(cr, T.texto, 1); est_texto(cr, ROT[k], c0 + 14, ry + rh / 2 - 3, 14, 1, 0, cw - 90);
        est_cor(cr, T.texto2, 1); est_texto(cr, SUB[k], c0 + 14, ry + rh / 2 + 15, 11.5, 0, 0, cw - 90);
        chave_lig(c0 + cw - 14 - 54, ry + rh / 2, val[k]); zona(c0, ry + 4, cw, rh - 8, 960 + k);
    }
    /* coluna da direita */
    double x0 = c1 + 14, lw = cw - 28;
    r0 = r1;
    est_cor(cr, T.texto, 1); est_texto(cr, "Qualidade do vídeo", x0, r0 + 22, 14, 1, 0, lw);
    static const int Q[5] = {180, 240, 360, 480, 720}; double pw = (lw - 4 * 6) / 5;
    for (int k = 0; k < 5; k++) {
        char t[8]; snprintf(t, sizeof t, "%dp", Q[k]);
        est_pilula(cr, x0 + k * (pw + 6), r0 + 30, pw, 34, t, T.destaque, op.qualidade != Q[k], 12.5); zona(x0 + k * (pw + 6), r0 + 26, pw, 42, 970 + k);
    }
    double y2 = r0 + rh + 4;
    est_cor(cr, T.texto, 1); est_texto(cr, "Ordem da busca", x0, y2 + 18, 14, 1, 0, lw);
    pw = (lw - 3 * 6) / 4;
    for (int k = 0; k < 4; k++) {
        est_pilula(cr, x0 + k * (pw + 6), y2 + 26, pw, 34, ORDEM_ROT[k], T.destaque, op.ordem != k, 11.5); zona(x0 + k * (pw + 6), y2 + 22, pw, 42, 980 + k);
    }
    double y3 = r0 + 2 * rh + 4;   /* 18/12: velocidade e legenda padrão (no vídeo, os botões "1×" e "CC" trocam na hora) */
    est_cor(cr, T.texto, 1); est_texto(cr, "Velocidade", x0, y3 + 18, 14, 1, 0, lw);
    pw = (lw - 4 * 6) / 5;
    for (int k = 0; k < 5; k++) { est_pilula(cr, x0 + k * (pw + 6), y3 + 26, pw, 34, VEL_TXT[k], T.destaque, op.vel != k, 12); zona(x0 + k * (pw + 6), y3 + 22, pw, 42, 1000 + k); }
    double y4 = r0 + 3 * rh + 4;
    est_cor(cr, T.texto, 1); est_texto(cr, "Legenda", x0, y4 + 18, 14, 1, 0, lw);
    pw = (lw - 3 * 6) / 4;
    for (int k = 0; k < 4; k++) { est_pilula(cr, x0 + k * (pw + 6), y4 + 26, pw, 34, LEG_TXT[k], T.destaque, op.leg != k, 11.5); zona(x0 + k * (pw + 6), y4 + 22, pw, 42, 1010 + k); }
    double y5 = r0 + 4 * rh + 6; pw = (lw - 6) / 2;
    est_pilula(cr, x0, y5, pw, 36, "Limpar histórico", T.perigo, 0, 12); zona(x0, y5 - 4, pw, 44, 990);
    est_pilula(cr, x0 + pw + 6, y5, pw, 36, logado ? "Conta: conectada" : "Conta: entrar…", logado ? T.ok : "#5b7894", 0, 12); zona(x0 + pw + 6, y5 - 4, pw, 44, 991);
    est_cor(cr, T.texto2, 1);
    char info[200]; snprintf(info, sizeof info, "Servidor %s:%s  ·  Brisa YT 0.4", srv_host, srv_porta);
    est_texto(cr, info, c0 + 14, ph - 2, 10.5, 0, 0, cw - 28);
    if (conf_aberta == 2) {   /* login "B": entra uma vez no navegador do servidor (Tela Remota) */
        /* F6b: cada parágrafo que não cabe quebra em linhas; o cartão cresce (antes: 250 fixos, e o estado da conta
           encostava na 5ª linha) */
        static const char *L[5] = {"A conta é ligada pelo computador, com teclado e mouse de verdade:",
                                       "  scripts/yt-login.sh          (abre a página de login do Google numa janela)",
                                       "  scripts/yt-login.sh https://accounts.google.com/Logout     (para sair)",
                                       "Feche a janela ao terminar: em até 1 minuto o Brisa YT usa (ou larga) a conta.",
                                       "A senha não fica no tablet nem no servidor do Brisa YT; só os cookies da sessão."};
        double bw = W - 80, bx = 40, lw = bw - 40, lh = 19 * EST_FONTE > 26 ? 19 * EST_FONTE : 26;
        char QL[5][6][160]; int nq[5], tot = 0;
        for (int k = 0; k < 5; k++) {
            if (est_mede(cr, L[k], 12.5, 0) <= lw) { snprintf(QL[k][0], 160, "%s", L[k]); nq[k] = 1; }
            else nq[k] = est_quebra(cr, L[k], lw, 12.5, 0, QL[k], 6);
            tot += nq[k];
        }
        double bh = 66 + tot * lh + 72; if (bh > H - 8) bh = H - 8;
        double by = (H - bh) / 2;
        est_cor(cr, "#000000", 0.35); cairo_paint(cr); zonas_limpa();
        if (est_tlog_ok) est_tlog(cr, "⧉camada", 0, 0, 0, 0, 0, 0, 0);
        est_cartao(cr, bx, by, bw, bh, 0);
        est_cor(cr, T.texto, 1); est_texto(cr, logado ? "Sair da conta do YouTube" : "Entrar na conta do YouTube", bx + 20, by + 34, 16, 1, 0, bw - 40);
        est_cor(cr, T.texto2, 1);
        double ly = by + 66;
        for (int k = 0; k < 5; k++) for (int i = 0; i < nq[k]; i++, ly += lh) est_texto(cr, QL[k][i], bx + 20, ly, 12.5, 0, 0, lw);
        est_cor(cr, logado ? T.ok : T.texto2, 1); est_texto(cr, conta_txt, bx + 20, ly, 12.5, 1, 0, lw);
        est_pilula(cr, bx + 20, ly + 14, 140, 42, "Fechar", "#5b7894", 0, 14); zona(bx + 20, ly + 10, 140, 50, 992);
    }
}
static void desenha(void) {
    tema_carrega(); zonas_limpa();
    cairo_push_group(cr);
    est_fundo(cr, W, H);
    pthread_mutex_lock(&trava);
    double y = TOPO + 8 - rol;
    if (vista == V_INICIO) {   /* abas do início: Novidades | Meus canais | Favoritos */
        static const char *AB[3] = {"Novidades", "Meus canais", "Favoritos"};
        double aw = 160, ap = 168; if (12 + 2 * ap + aw > W - 12) { aw = (W - 24 - 16) / 3.0; ap = aw + 8; }   /* F6b: retrato */
        for (int k = 0; k < 3; k++) { est_pilula(cr, 12 + k * ap, y, aw, 40, AB[k], T.destaque, aba_inicio != k, 14); zona(12 + k * ap, y - 4, aw, 48, 32 + k); }
        y += ABAS;
    }
    if (vista == V_BUSCA) {   /* abas Vídeos | Canais */
        est_pilula(cr, 12, y, 140, 40, "Vídeos", T.destaque, aba_canais, 14); zona(12, y - 4, 140, 48, 30);
        est_pilula(cr, 160, y, 140, 40, "Canais", T.destaque, !aba_canais, 14); zona(160, y - 4, 140, 48, 31);
        if (!aba_canais) { est_cor(cr, T.texto2, 1); est_texto(cr, ORDEM_ROT[op.ordem], W - 16, y + 26, 13, 0, 2, W - 16 - 308); }
        y += ABAS;
    } else if (vista == V_CANAL) {
        est_cor(cr, T.texto, 1); est_texto(cr, canal_nome, 16, y + 32, 19, 1, 0, W - 250);
        int fav = eh_favorito(canal_id);
        botao(W - 220, y + 4, 210, 48, fav ? "★ Favorito (tirar)" : "☆ Favoritar canal", fav ? T.ok : "#5b7894", 8);
        y += 60;
    } else if (vista == V_HIST) {
        est_cor(cr, T.texto, 1); est_texto(cr, "Assistidos recentemente", 16, y + 28, 18, 1, 0, W - 32); y += 44;
    }
    if (vista == V_INICIO && aba_inicio == 2) {
        if (!nfavs) { est_cor(cr, T.texto, 1); est_texto(cr, "Nenhum canal favorito ainda", 16, y + 28, 18, 1, 0, W - 32); y += 44; }
        for (int i = 0; i < nfavs; i++, y += 66) {
            if (y > H || y + 66 < TOPO) continue;
            if (marcado == 300 + i) moldura_marcada(10, y, W - 20, 58); else est_cartao(cr, 10, y, W - 20, 58, 0);
            zona(10, y, W - 140, 58, 300 + i);
            est_cor(cr, T.texto, 1); est_texto(cr, favs[i].nome, 26, y + 36, 17, 1, 0, W - 180);
            botao(W - 124, y + 7, 104, 44, "Remover", T.perigo, 400 + i);
        }
        if (!nfavs) {
            est_cor(cr, T.texto2, 1);
            y += est_texto_caixa(cr, "Para guardar um canal: busque, toque em Canais e depois em ☆ (ou abra o canal e toque em ☆ Favoritar).", 16, y + 20 - 13 * EST_FONTE * 0.95, W - 32, 13, 0, 4, 0);
        }
    } else {
        for (int i = 0; i < nitens; i++) {
            Item *it = &itens[i];
            double lh = it->tipo == 'c' ? LINHA_C : LINHA;
            if (y > H || y + lh < TOPO) { y += lh; continue; }
            int id = (it->tipo == 'c' ? 200 : 100) + i;
            double zw = it->tipo == 'c' ? W - 120 : (vista == V_BUSCA ? W - 120 : W - 16);
            if (marcado == id) moldura_marcada(8, y, W - 16, lh - 8); else est_cartao(cr, 8, y, W - 16, lh - 8, 0);
            zona(8, y, zw, lh - 8, id);
            if (it->tipo == 'c') {   /* canal: foto redonda, nome, inscritos, ☆ */
                cairo_save(cr); cairo_arc(cr, 50, y + 38, 32, 0, 2 * M_PI); cairo_clip(cr);
                if (it->mini) { cairo_set_source_surface(cr, it->mini, 18, y + 6); cairo_paint(cr); }
                else { est_cor(cr, T.cartao_ap, 1); cairo_paint(cr); }
                cairo_restore(cr);
                est_cor(cr, T.texto, 1); est_texto(cr, it->titulo, 96, y + 34, 17, 1, 0, W - 96 - 140);
                char n[32], sub[160]; numero_curto(it->inscritos, n, sizeof n);
                snprintf(sub, sizeof sub, "%s inscritos%s%s", n, it->handle[0] ? "  ·  " : "", it->handle);
                if (marcado == id && EST_FONTE > 1.05) { est_cor(cr, T.destaque, 1); est_texto(cr, "toque de novo para abrir", 96, y + 58, 11, 1, 0, W - 96 - 140); }   /* F6b: fonte grande — a dica fica no lugar do subtítulo */
                else { est_cor(cr, T.texto2, 1); est_texto(cr, sub, 96, y + 58, 13, 0, 0, W - 96 - 140); }
                int fav = eh_favorito(it->id);
                botao(W - 112, y + 14, 96, 48, fav ? "★" : "☆", fav ? "#c28a1a" : "#5b7894", 500 + i);
                if (marcado == id && EST_FONTE <= 1.05) { est_cor(cr, T.destaque, 1); est_texto(cr, "toque de novo para abrir", W - 130, y + 70, 11, 1, 2, W - 130 - 96); }
                y += lh; continue;
            }
            if (it->mini) { cairo_set_source_surface(cr, it->mini, 14, y + 3); cairo_paint(cr); }
            else { est_cor(cr, T.cartao_ap, 1); cairo_rectangle(cr, 14, y + 3, 160, 90); cairo_fill(cr); }
            if (it->pos > 0 && it->dur > 0) {   /* já assistido: barra vermelha (como no YouTube) */
                double f = (double)it->pos / it->dur; if (f > 1) f = 1;
                est_cor(cr, "#ffffff", 0.45); cairo_rectangle(cr, 14, y + 89, 160, 4); cairo_fill(cr);
                est_cor(cr, "#ff0000", 1); cairo_rectangle(cr, 14, y + 89, 160 * f, 4); cairo_fill(cr);
            }
            if (it->dur > 0) {   /* duração no canto da miniatura */
                char t[16]; int s = it->dur; if (s >= 3600) snprintf(t, sizeof t, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60); else snprintf(t, sizeof t, "%d:%02d", s / 60, s % 60);
                double sw = 9 * strlen(t), mw2 = est_mede(cr, t, 12, 1) + 6; if (mw2 > sw) sw = mw2;   /* F6b: cresce com a fonte */
                cairo_set_source_rgba(cr, 0, 0, 0, 0.75); est_ret(cr, 170 - sw, y + 68, sw + 2, 19, 4); cairo_fill(cr);
                est_cor(cr, "#ffffff", 1); est_texto(cr, t, 170, y + 83, 12, 1, 2, 0);
            }
            int estreito = W < 640;   /* F6b: no retrato o botão do canal vira só "›" (56 px) e o título ganha a largura */
            double cbw = estreito ? 56 : 104, tw = W - 190 - (vista == V_BUSCA ? cbw + 14 : 16);
            est_cor(cr, T.texto, 1); titulo2(it->titulo, 186, y + 26, tw, 15);
            char sub[200]; int visto = it->pos > 0 && it->dur > 0 && it->pos >= it->dur * 0.9;
            snprintf(sub, sizeof sub, "%s%s", it->canal, visto ? "  ·  ✓ assistido" : it->pos > 10 ? "  ·  continuar" : "");
            double dw = 0;   /* F6b: com a dica do 2º toque, o subtítulo encurta (antes os dois se sobrepunham) */
            if (marcado == id) { est_cor(cr, T.destaque, 1); dw = est_texto(cr, "toque de novo para assistir", 186 + tw, y + 80, 12, 1, 2, tw * 0.6) + 12; }
            est_cor(cr, T.texto2, 1); est_texto(cr, sub, 186, y + 80, 13, 0, 0, tw - dw);
            if (vista == V_BUSCA && it->canal_id[0]) botao(W - cbw - 16, y + 24, cbw, 48, estreito ? "›" : "Canal ›", "#5b7894", 600 + i);
            y += lh;
        }
        if (estado[0]) {   /* F6b: a mensagem quebra em linhas (a do "sem servidor" é comprida) */
            est_cor(cr, T.texto2, 1);
            if (est_mede(cr, estado, 16, 0) <= W - 40) { est_texto(cr, estado, W / 2, y + 40, 16, 0, 1, W - 40); y += 70; }
            else y += 40 - 16 * EST_FONTE * 0.95 + est_texto_caixa(cr, estado, 20, y + 40 - 16 * EST_FONTE * 0.95, W - 40, 16, 0, 4, 1) + 30;
        }
        else if (nitens) {   /* paginação no fim da lista */
            y += 4;
            double pbw = W >= 640 ? 200 : (W - 40) / 3.0;   /* F6b: retrato = três terços */
            if (pagina > 1) botao(10, y, pbw, 52, "◀ Anterior", "#5b7894", 6);
            char pg[32]; snprintf(pg, sizeof pg, "Página %d", pagina); est_cor(cr, T.texto, 1); est_texto(cr, pg, W / 2, y + 33, 16, 1, 1, W - 2 * pbw - 40);
            if (nitens >= POR_PAG) botao(W - pbw - 10, y, pbw, 52, "Próxima ▶", T.destaque, 7);
            y += 66;
        }
    }
    int alto = (int)(y + rol) - TOPO;
    pthread_mutex_unlock(&trava);
    int max = alto - (H - TOPO); if (max < 0) max = 0;
    if (rol > max) rol = max;
    rol_max = max;
    /* barra de cima (fixa, por cima do conteúdo) */
    est_cor(cr, T.barra, 1); cairo_rectangle(cr, 0, 0, W, TOPO); cairo_fill(cr);
    double x = 6, by = 6, bh = 48;
    if (editando) {
        botao(x, by, 104, bh, "Cancelar", "#5b7894", 21); x += 110;
        double cw = W - x - 110;
        est_cor(cr, T.cartao, 1); est_ret(cr, x, by, cw, bh, 10); cairo_fill(cr);
        if (est_mt.tudo) est_mt_realce(cr, x + 8, by + 10, cw - 16, 28);
        {   /* F6b: campo em edição mostra o FIM do texto (onde está o cursor) no tamanho certo, com "…" no começo;
               antes encolhia até 8 px */
            const char *v = campo; char tmp[210];
            if (est_mede(cr, v, 16, 0) > cw - 30) {
                size_t i = 0;
                while (v[i]) { i++; while (v[i] && ((unsigned char)v[i] & 0xC0) == 0x80) i++;
                               snprintf(tmp, sizeof tmp, "…%s", v + i); if (est_mede(cr, tmp, 16, 0) <= cw - 30) break; }
                v = tmp;
            }
            est_cor(cr, T.texto, 1); est_texto(cr, v, x + 10, by + 31, 16, 0, 0, cw - 30);
        }
        est_cor(cr, T.destaque, 1); cairo_rectangle(cr, x + cw - 14, by + 12, 2, 24); cairo_fill(cr);
        zona(x, by, cw, bh, 20);
        botao(W - 104, by, 98, bh, "Buscar", T.ok, 3);
    } else {
        if (vista != V_INICIO) { botao(x, by, 56, bh, "◀", "#5b7894", 1); x += 62; }
        double cw = W - x - 3 * 62;
        est_cor(cr, T.cartao, 1); est_ret(cr, x, by, cw, bh, 10); cairo_fill(cr);
        est_glifo(cr, "globo", x + 22, by + bh / 2, 18, T.texto2, 1);
        if (busca[0] && vista == V_BUSCA) { est_cor(cr, T.texto, 1); est_texto(cr, busca, x + 42, by + 31, 16, 0, 0, cw - 52); }
        else { est_cor(cr, T.texto2, 1); est_texto(cr, "Buscar no YouTube", x + 42, by + 31, 16, 0, 0, cw - 52); }
        zona(x, by, cw, bh, 2); x += cw + 6;
        icone_botao(x, by, 56, bh, "estrela", "#c28a1a", 4); x += 62;
        icone_botao(x, by, 56, bh, "relogio", "#5b7894", 9); x += 62;
        icone_botao(x, by, 56, bh, "engrenagem", "#5b7894", 5);
    }
    if (conf_aberta) { if (est_tlog_ok) est_tlog(cr, "⧉camada", 0, 0, 0, 0, 0, 0, 0); desenha_conf(); }
    est_mt_desenha(cr, W, H);
    cairo_pop_group_to_source(cr); cairo_paint(cr);
    cairo_surface_flush(sup); if (d) XFlush(d);
}

/* ---------------------------------------------------------------- teclado no campo */
static void latin1_utf8(const char *s, int n, char *o, size_t on) {
    size_t k = 0;
    for (int i = 0; i < n && k + 3 < on; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) o[k++] = (char)c; else { o[k++] = (char)(0xC0 | c >> 6); o[k++] = (char)(0x80 | (c & 0x3F)); }
    }
    o[k] = 0;
}
static void tecla(XKeyEvent *ke) {
    char b[16]; KeySym ks = 0; int n = XLookupString(ke, b, sizeof b, &ks, NULL);
    if (est_tecla_colar(ke)) { if (est_mt.tudo) campo[0] = 0; est_mt.tudo = 0; est_cola(d, win, campo, sizeof campo); return; }
    if (ks == XK_Return || ks == XK_KP_Enter) { fecha_campo(1); return; }
    if (ks == XK_Escape) { fecha_campo(0); return; }
    if (ks == XK_BackSpace) {
        if (est_mt_substitui(campo)) return;
        size_t l = strlen(campo); while (l > 0 && ((unsigned char)campo[l - 1] & 0xC0) == 0x80) l--;
        if (l > 0) l--;
        campo[l] = 0; return;
    }
    if (n > 0 && (unsigned char)b[0] >= 0x20 && b[0] != 0x7f && !(ke->state & ControlMask)) {
        est_mt_substitui(campo);
        char u[40]; latin1_utf8(b, n, u, sizeof u);
        if (strlen(campo) + strlen(u) < sizeof campo) strcat(campo, u);
    }
}

static void acao_conf(int z) {
    if (conf_aberta == 2) {
        char cam[100]; snprintf(cam, sizeof cam, "%s/e", tela_pref);
        if (z == 993) {   /* o servidor da Tela abre a página de login e o app Tela Remota mostra */
            pede("POST", cam, "n https://accounts.google.com/ServiceLogin?service=youtube&continue=https%3A%2F%2Fwww.youtube.com%2F\n", R_TELA);
            usleep(300000); est_executa("tela"); conf_aberta = 1;
        } else if (z == 994) {
            pede("POST", cam, "n https://accounts.google.com/Logout?continue=https%3A%2F%2Fwww.youtube.com%2F\n", R_TELA);
            snprintf(conta_txt, sizeof conta_txt, "saindo… (até 1 minuto)"); conf_aberta = 1;
        } else if (z == 992) conf_aberta = 1;
        return;
    }
    int muda_lista = 0;
    switch (z) {
    case 950: conf_aberta = 0; break;
    case 960: op.dois_toques = !op.dois_toques; op_grava("yt_dois_toques", op.dois_toques); break;
    case 961: op.continuar = !op.continuar; op_grava("yt_continuar", op.continuar); break;
    case 962: op.curtos = !op.curtos; op_grava("yt_curtos", op.curtos); muda_lista = 1; break;
    case 963: op.historico = !op.historico; op_grava("yt_historico", op.historico); break;
    case 964: op.cpu = !op.cpu; op_grava("yt_cpu", op.cpu); break;
    case 970: case 971: case 972: case 973: case 974: { static const int Q[5] = {180, 240, 360, 480, 720}; op.qualidade = Q[z - 970]; op_grava("yt_qualidade", op.qualidade); break; }
    case 1000: case 1001: case 1002: case 1003: case 1004: op.vel = z - 1000; op_grava("yt_vel", op.vel); break;
    case 1010: case 1011: case 1012: case 1013: op.leg = z - 1010; op_grava("yt_legenda", op.leg); break;
    case 980: case 981: case 982: case 983: op.ordem = z - 980; op_grava("yt_ordem", op.ordem); muda_lista = vista == V_BUSCA && !aba_canais; break;
    case 990: pede("POST", "/yt/historico", "-*", R_NADA); pthread_mutex_lock(&trava); for (int i = 0; i < nitens; i++) itens[i].pos = 0; pthread_mutex_unlock(&trava);
              if (vista == V_HIST) muda_lista = 1;
              break;
    case 991: conf_aberta = 2; break;
    }
    if (muda_lista && vista != V_INICIO) { pagina = 1; rol = 0; carrega_lista(); }
}
/* toques que abrem algo (vídeo, canal): com "dois toques", o 1º só marca */
/* 18/12 (Alan): a marca do 1º toque vale só 1 s; depois some sozinha (evita abrir sem querer) */
#define MARCA_MS 1000
static long long marcado_ms;
static long long agora_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
static int confirma(int z) {
    if (!op.dois_toques || (marcado == z && agora_ms() - marcado_ms <= MARCA_MS)) { marcado = -1; return 1; }
    marcado = z; marcado_ms = agora_ms(); return 0;
}
static void acao(int z) {
    if (z >= 9001 && z <= 9003) { est_mt_toque(z, d, win, campo, sizeof campo); return; }
    est_mt.aberto = 0;
    if (conf_aberta) { acao_conf(z); return; }
    if (!(z >= 100 && z < 400)) marcado = -1;
    if (z == 1) {
        if (vista == V_CANAL && vista_ant != V_INICIO && vista_ant != V_CANAL) { vista = vista_ant; pagina = 1; rol = 0; carrega_lista(); }
        else { vista = V_INICIO; rol = 0; pagina = 1; carrega_lista(); }
    }
    else if (z == 2) abre_campo();
    else if (z == 3) fecha_campo(1);
    else if (z == 4) { if (editando) fecha_campo(0); vista = V_INICIO; rol = 0; pagina = 1; pede("GET", "/yt/favoritos", NULL, R_FAVS); carrega_lista(); }
    else if (z >= 32 && z <= 34) { aba_inicio = z - 32; pagina = 1; rol = 0; if (aba_inicio < 2) carrega_lista(); else pede("GET", "/yt/favoritos", NULL, R_FAVS); }
    else if (z == 5) { if (editando) fecha_campo(0); conf_aberta = 1; pede("GET", "/yt/estado", NULL, R_ESTADO); }
    else if (z == 9) { if (editando) fecha_campo(0); vista = V_HIST; pagina = 1; rol = 0; carrega_lista(); }
    else if (z == 6) vai_pagina(pagina - 1);
    else if (z == 7) vai_pagina(pagina + 1);
    else if (z == 8) muda_favorito(canal_id, canal_nome);
    else if (z == 20) est_mt.tudo = 0;
    else if (z == 21) fecha_campo(0);
    else if (z == 30 || z == 31) { if (aba_canais != (z == 31)) { aba_canais = z == 31; pagina = 1; rol = 0; carrega_lista(); } }
    else if (z >= 100 && z < 100 + POR_PAG) { if (confirma(z)) toca(z - 100); }
    else if (z >= 200 && z < 200 + POR_PAG) {
        if (!confirma(z)) return;
        pthread_mutex_lock(&trava); Item it = itens[z - 200]; it.mini = NULL; int ok = z - 200 < nitens; pthread_mutex_unlock(&trava);
        if (ok) abre_canal(it.id, it.titulo);
    } else if (z >= 300 && z < 300 + MAXFAV) { if (confirma(z)) { Fav f = favs[z - 300]; abre_canal(f.id, f.nome); } }
    else if (z >= 400 && z < 400 + MAXFAV) { char c[100]; snprintf(c, sizeof c, "- %s", favs[z - 400].id); pede("POST", "/yt/favoritos", c, R_FAVS); }
    else if (z >= 500 && z < 500 + POR_PAG) {
        pthread_mutex_lock(&trava); Item it = itens[z - 500]; it.mini = NULL; int ok = z - 500 < nitens; pthread_mutex_unlock(&trava);
        if (ok) muda_favorito(it.id, it.titulo);
    } else if (z >= 600 && z < 600 + POR_PAG) {   /* "Canal ›" é botão: abre no 1º toque */
        pthread_mutex_lock(&trava); Item it = itens[z - 600]; it.mini = NULL; int ok = z - 600 < nitens; pthread_mutex_unlock(&trava);
        if (ok) abre_canal(it.canal_id, it.canal);
    }
}

/* ---------------------------------------------------------------- prévia sem X nem rede (F6b, 24/12) */
static void it_fix(int i, char tipo, const char *tit, const char *canal, int dur, int pos, long insc) {
    Item *it = &itens[i]; memset(it, 0, sizeof *it); it->tipo = tipo;
    snprintf(it->id, sizeof it->id, "id%d", i); snprintf(it->titulo, sizeof it->titulo, "%s", tit); snprintf(it->canal, sizeof it->canal, "%s", canal);
    snprintf(it->canal_id, sizeof it->canal_id, "UC%d", i); snprintf(it->handle, sizeof it->handle, "@%s", tipo == 'c' ? "canaldoexemplo" : "");
    it->dur = dur; it->pos = pos; it->inscritos = insc;
}
static int previa(const char *png) {
    const char *t = getenv("YT_TELA"), *e;
    if (!t) t = "inicio";
    W = (e = getenv("YT_W")) ? atoi(e) : 800; H = (e = getenv("YT_H")) ? atoi(e) : 418;
    sup = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H); cr = cairo_create(sup);
    tema_carrega(); op_carrega();
    snprintf(srv_host, sizeof srv_host, "10.0.0.5"); snprintf(srv_porta, sizeof srv_porta, "8097"); snprintf(token, sizeof token, "x");
    snprintf(favs[0].id, 80, "UC1"); snprintf(favs[0].nome, 120, "Manual do Mundo — experiências e ciência para toda a família");
    snprintf(favs[1].id, 80, "UC2"); snprintf(favs[1].nome, 120, "Canal Curto"); nfavs = 2;
    it_fix(0, 'v', "Como montar um computador do zero: guia completo para iniciantes com todas as peças explicadas", "Tecnologia Fácil Brasil", 1267, 300, 0);
    it_fix(1, 'v', "Receita de panetone caseiro", "Cozinha da Vó", 754, 754, 0);
    it_fix(2, 'v', "Supercalifragilisticexpialidocious_versão_estendida_sem_espaços", "Canal", 3725, 0, 0);
    it_fix(3, 'v', "Notícias do dia", "Jornal", 95, 0, 0);
    nitens = 4; aba_inicio = 0; logado = 1; snprintf(conta_txt, sizeof conta_txt, "Conta conectada: alguem@exemplo.com");
    if (!strcmp(t, "meus")) {
        aba_inicio = 1; it_fix(0, 'c', "Manual do Mundo — experiências e ciência para toda a família", "", 0, 0, 17300000);
        it_fix(1, 'c', "Canal Curto", "", 0, 0, 950); nitens = 2; marcado = 200;
    } else if (!strcmp(t, "favs")) aba_inicio = 2;
    else if (!strcmp(t, "favsvazio")) { aba_inicio = 2; nfavs = 0; }
    else if (!strcmp(t, "busca")) { vista = V_BUSCA; snprintf(busca, sizeof busca, "como montar um computador gamer barato em 2026"); marcado = 101; op.ordem = 2; }
    else if (!strcmp(t, "canal")) { vista = V_CANAL; snprintf(canal_id, sizeof canal_id, "UC1"); snprintf(canal_nome, sizeof canal_nome, "%s", favs[0].nome); pagina = 2; nitens = POR_PAG;
        for (int i = 4; i < POR_PAG; i++) it_fix(i, 'v', "Mais um vídeo", "Manual do Mundo", 60, 0, 0); }
    else if (!strcmp(t, "hist")) vista = V_HIST;
    else if (!strcmp(t, "campo")) { editando = 1; snprintf(campo, sizeof campo, "receita de panetone de chocolate com frutas cristalizadas"); }
    else if (!strcmp(t, "conf")) conf_aberta = 1;
    else if (!strcmp(t, "conta")) conf_aberta = 2;
    else if (!strcmp(t, "semservidor")) { nitens = 0; nfavs = 0; aba_inicio = 0; token[0] = 0; logado = 0;
        snprintf(estado, sizeof estado, "Configure o servidor em /mnt/sd/yt.conf (servidor= e token=)"); }
    desenha();
    cairo_surface_write_to_png(sup, png);
    return 0;
}

int main(void) {
    EST_TEXTO_RESPONSIVO = 1;   /* F6b (24/12): rótulos com limite abreviam / "…" em vez de encolher */
    if (getenv("YT_PNG")) return previa(getenv("YT_PNG"));
    if (!(d = XOpenDisplay(NULL))) return 1;
    tema_carrega();
    if (est_ja_aberto(d, "yt")) return 0;
    signal(SIGPIPE, SIG_IGN);
    op_carrega(); le_tela_conf();
    scr = DefaultScreen(d); W = DisplayWidth(d, scr); H = DisplayHeight(d, scr);
    win = XCreateSimpleWindow(d, RootWindow(d, scr), 0, 0, W, H, 0, 0, WhitePixel(d, scr));
    est_janela_app(d, win, "Brisa YT", "yt");
    XSelectInput(d, win, ExposureMask | ButtonPressMask | ButtonReleaseMask | Button1MotionMask | StructureNotifyMask | KeyPressMask | FocusChangeMask);
    XMapRaised(d, win);
    sup = cairo_xlib_surface_create(d, win, DefaultVisual(d, scr), W, H); cr = cairo_create(sup);
    if (pipe(acorda) == 0) { fcntl(acorda[0], F_SETFL, O_NONBLOCK); fcntl(acorda[1], F_SETFL, O_NONBLOCK); fcntl(acorda[0], F_SETFD, FD_CLOEXEC); fcntl(acorda[1], F_SETFD, FD_CLOEXEC); }
    { struct stat st; if (!stat("/tmp/videos-rede.pos", &st)) pos_mtime = st.st_mtime; }
    if (le_conf()) snprintf(estado, sizeof estado, "Configure o servidor em /mnt/sd/yt.conf (servidor= e token=)");
    else { pthread_t t; pthread_create(&t, NULL, rede, NULL); pthread_detach(t); pede("GET", "/yt/favoritos", NULL, R_FAVS); pede("GET", "/yt/estado", NULL, R_ESTADO); }
    int alvo = -1, py = 0, rol0 = 0, arrasta = 0, ult_y = 0, px_ap = 0, py_ap = 0; Time ult_mov = 0, fim_arrasto = 0; XEvent e;
    for (;;) {
        while (!XPending(d)) {
            fd_set fs; FD_ZERO(&fs); int xf = ConnectionNumber(d); FD_SET(xf, &fs); FD_SET(acorda[0], &fs);
            struct timeval tv = {2, 0};
            if (marcado >= 0) { tv.tv_sec = 0; tv.tv_usec = 150000; }   /* acompanha o fim da marca */
            int r = select((xf > acorda[0] ? xf : acorda[0]) + 1, &fs, NULL, NULL, &tv);
            if (r > 0 && FD_ISSET(acorda[0], &fs)) {
                char lixo[64]; while (read(acorda[0], lixo, sizeof lixo) > 0) {}
                pthread_mutex_lock(&trava); int en = estado_novo; estado_novo = 0; pthread_mutex_unlock(&trava);
                if (en && !estado_visto) {   /* 1ª resposta do estado: logado abre em Novidades */
                    estado_visto = 1;
                    if (logado && vista == V_INICIO && aba_inicio == 2) { aba_inicio = 0; pagina = 1; carrega_lista(); }
                }
                desenha();
            }
            if (marcado >= 0 && agora_ms() - marcado_ms > MARCA_MS) { marcado = -1; desenha(); }
            if (r == 0 && token[0]) { time_t a = pos_mtime; confere_posicao(); if (a != pos_mtime) desenha(); }
        }
        XNextEvent(d, &e);
        if (est_pediu_fechar(&e)) break;
        if (e.type == Expose && e.xexpose.count == 0) desenha();
        else if (e.type == FocusIn && token[0]) { confere_posicao(); if (conf_aberta) pede("GET", "/yt/estado", NULL, R_ESTADO); desenha(); }
        else if (e.type == ConfigureNotify && (e.xconfigure.width != W || e.xconfigure.height != H)) {
            W = e.xconfigure.width; H = e.xconfigure.height; cairo_xlib_surface_set_size(sup, W, H); desenha();
        } else if (e.type == KeyPress) { if (editando) { tecla(&e.xkey); desenha(); } }
        else if (e.type == ButtonPress && e.xbutton.button == 3 && editando && zona_em(e.xbutton.x, e.xbutton.y) == 20) {
            est_mt_abre(e.xbutton.x, e.xbutton.y, 0); desenha(); alvo = -2;
        } else if (e.type == ButtonPress && e.xbutton.button == 1) {
            alvo = zona_em(e.xbutton.x, e.xbutton.y); py = e.xbutton.y; rol0 = rol; arrasta = 0; ult_mov = e.xbutton.time; ult_y = e.xbutton.y;
            px_ap = e.xbutton.x; py_ap = e.xbutton.y;
            /* aperto logo depois de um arrasto (o touch às vezes solta e aperta no meio dele) = o mesmo arrasto */
            if (fim_arrasto && e.xbutton.time - fim_arrasto < 300 && py > TOPO && !conf_aberta) arrasta = 1;
            if (alvo >= 0 && !(alvo >= 100 && alvo < 400)) { est_realca(cr, sup, e.xbutton.x, e.xbutton.y); XFlush(d); }
        } else if (e.type == MotionNotify) {
            /* 18/12 (rolagem "presa" no mesmo pedaço): o touch às vezes não manda a soltura, e o dedo novo chega como
               um pulo do ponteiro com o botão ainda apertado; a conta usava a âncora do toque antigo. Agora cada
               movimento é lido em ordem (sem pular eventos de outro tipo) e um pulo depois de uma pausa vira toque
               novo (âncora nova). O desenho é feito uma vez só, no fim. */
            int mudou = 0;
            for (;;) {
                int y = e.xmotion.y; Time t = e.xmotion.time;
                if (ult_mov && t - ult_mov > 120 && abs(y - ult_y) > 30) { py = y; rol0 = rol; arrasta = 1; }
                ult_mov = t; ult_y = y;
                if (!arrasta && !conf_aberta && abs(y - py) > 16 && py > TOPO) { arrasta = 1; py = y; rol0 = rol; marcado = -1; }
                if (arrasta) { rol = rol0 - (y - py); if (rol < 0) rol = 0; if (rol > rol_max) { rol = rol_max; rol0 = rol + (y - py); } mudou = 1; }
                if (!XPending(d)) break;
                XEvent prox; XPeekEvent(d, &prox);
                if (prox.type != MotionNotify || prox.xmotion.window != win) break;
                XNextEvent(d, &e);
            }
            if (mudou) desenha();
        } else if (e.type == ButtonRelease && e.xbutton.button == 1) {
            int z = zona_em(e.xbutton.x, e.xbutton.y);
            /* 18/12 (Alan): o toque só vale ao SOLTAR, no mesmo lugar em que apertou (margem de 20 px; 40 px na faixa de baixo) */
            int mg = py_ap > H - 150 ? 40 : 20;   /* a faixa de baixo do touch deriva 10–36 px ao soltar */
            int perto = abs(e.xbutton.x - px_ap) <= mg && abs(e.xbutton.y - py_ap) <= mg;
            if (arrasta) fim_arrasto = e.xbutton.time; else fim_arrasto = 0;
            if (!perto && !arrasta) arrasta = 1;   /* escorregou: nem toque nem ação */
            if (!arrasta && z == alvo && z >= 0) acao(z);
            else if (!arrasta && alvo == -1 && est_mt.aberto) est_mt.aberto = 0;
            else if (!arrasta && alvo == -1) marcado = -1;
            arrasta = 0; desenha();
        }
    }
    if (editando) teclado(0);
    return 0;
}
