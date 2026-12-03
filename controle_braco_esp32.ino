/*
  HYDRO-CRANE ESP32 - controle do braço hidráulico via Wi-Fi
  ----------------------------------------------------------
  1) Grave este código (Arduino IDE, placa "ESP32 Dev Module").
  2) No tablet, conecte na rede  Garra grupo 8  (senha: garra1234)
  3) Abra o navegador em:  http://192.168.4.1

  LIGAÇÃO (ponte H L298N, 1 canal por braço). EN fica em HIGH (velocidade fixa).
  Braço auxiliar:    IN1=26 IN2=27 EN=14  Fim subir=32 Fim descer=33
  Braço com garra:   IN1=18 IN2=19 EN=23  Fim subir=16 Fim descer=17
  Fins de curso: um fio no pino, outro no GND (LOW = acionado).
  GND do ESP32 COMUM com o do driver e da fonte. Motores NUNCA pelo ESP32.

  Se um braço subir quando você aperta DESCER: troque inverter[] para true
  E troque também os fios dos dois fins de curso daquele braço.

  POSIÇÃO (barras, animação e "Centralizar"): é ESTIMADA pelo tempo de motor.
  Meça quantos ms o motor leva de uma ponta à outra e ajuste TEMPO_CURSO_MS.
  Ao tocar um fim de curso, a posição é corrigida para 0% ou 100%.
*/

#include <WiFi.h>
#include <WebServer.h>

// ================== CONFIGURAÇÕES ==================
const char* AP_SSID = "Garra grupo 8";
const char* AP_PASS = "garra1234";                 // mínimo 8 caracteres

const unsigned long TIMEOUT_CONEXAO_MS = 1500;     // sem sinal da página = para tudo
const unsigned long TEMPO_MAX_MOV_MS   = 15000;    // máx. de movimento contínuo

const int NUM_CIRCUITOS = 2;
struct Circuito { const char* nome; uint8_t in1, in2, en, fimSubir, fimDescer; };
Circuito circ[NUM_CIRCUITOS] = {
  {"Braco auxiliar",   26, 27, 14, 32, 33},
  {"Braco com a garra", 18, 19, 23, 16, 17},
};
bool  inverter[NUM_CIRCUITOS]       = {false, false};
float TEMPO_CURSO_MS[NUM_CIRCUITOS] = {8000, 8000};   // ponta a ponta
// ===================================================

WebServer server(80);

int   direcao[NUM_CIRCUITOS]   = {0};      // 1 sobe, -1 desce, 0 parado
float pos[NUM_CIRCUITOS]       = {50, 50}; // % estimado
float alvo[NUM_CIRCUITOS]      = {-1, -1}; // >=0: centralizando
unsigned long inicioMov[NUM_CIRCUITOS] = {0}, tCalc[NUM_CIRCUITOS] = {0};
unsigned long ultimoSinal = 0;
bool conexaoPerdida = false;

// ---------- Log do terminal HTTP ----------
#define LOG_N 40
struct Log { uint32_t id, ms; uint16_t k; char ip[16]; char m[64]; } logb[LOG_N];
uint32_t logId = 0;

void addLog(int k, const char* ip, const char* m) {
  Log& l = logb[++logId % LOG_N];
  l.id = logId; l.ms = millis(); l.k = k;
  strlcpy(l.ip, ip, sizeof(l.ip));
  strlcpy(l.m, m, sizeof(l.m));
  for (char* p = l.m; *p; p++) if (*p == '"' || *p == '\\' || (uint8_t)*p < 32) *p = '_';
}

void logReq(int k) {
  String m = (server.method() == HTTP_GET) ? "GET " : "REQ ";
  m += server.uri();
  for (int i = 0; i < server.args(); i++) { m += i ? "&" : "?"; m += server.argName(i) + "=" + server.arg(i); }
  addLog(k, server.client().remoteIP().toString().c_str(), m.c_str());
}

// ---------- Motor ----------
bool noFimSubir(int i)  { return digitalRead(circ[i].fimSubir)  == LOW; }
bool noFimDescer(int i) { return digitalRead(circ[i].fimDescer) == LOW; }

void aplicar(int i) {
  int d = inverter[i] ? -direcao[i] : direcao[i];
  digitalWrite(circ[i].in1, d > 0);
  digitalWrite(circ[i].in2, d < 0);
  digitalWrite(circ[i].en,  d != 0);
}
void parar(int i) { direcao[i] = 0; aplicar(i); }
void pararTudo()  { for (int i = 0; i < NUM_CIRCUITOS; i++) { alvo[i] = -1; parar(i); } }

void mover(int i, int dir) {
  if ((dir > 0 && noFimSubir(i)) || (dir < 0 && noFimDescer(i))) { parar(i); return; }
  direcao[i] = dir; inicioMov[i] = millis(); aplicar(i);
}

// ---------- Página (HTML embutido) ----------
const char PAGINA[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="pt-BR" data-t="d">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1,user-scalable=no">
<title>Hydro-Crane ESP32</title>
<style>
:root{
  color-scheme:dark;
  --bg:#131518;--s1:#1b1e22;--s2:#24282d;--s3:#30353b;--line:#2f343a;
  --tx:#eef0f2;--mu:#a1a9b1;--track:#343a41;--focus:#ffb3a8;
  --coral:#ff6b57;--stop:#ff6b57;--stop-press:#e0503d;--stop-tx:#1c0b08;
  --a1:#f2b84b;--a1-ink:#1f1704;--a2:#5ec4d8;--a2-ink:#061a1f;
  --ok:#5fcf8a;--warn:#ffb35c;
  --scene:#202429;--part:#2a2f35;--edge:#8d969f;--hose:#4a5159;
  --glass:#e9f3fa1a;--water:#4aa3e08c;--rubber:#15181b;--brick:#5d4840;
  --card:#e9ecef;--card-tx:#1b1e22;
  --garra-papel:#c99d6a;--garra-contorno:#5e3f22;--garra-pino:#e0b84e;--garra-furo:#2e2112;
  --term:#0e1012;--term-tx:#cfd5da;--term-mu:#7f8891;--term-cmd:#f2c86b;
  --term-stop:#ff8a7a;--term-404:#f0a463;--term-evt:#7fd3a0;--term-acc:#a9c6d6;
}
[data-t=l]{
  color-scheme:light;
  --bg:#e8ebee;--s1:#ffffff;--s2:#f0f2f4;--s3:#e2e6ea;--line:#dde1e5;
  --tx:#15181b;--mu:#58626b;--track:#dbe0e4;--focus:#c93a27;
  --coral:#d43f2b;--stop:#d43f2b;--stop-press:#b23220;--stop-tx:#ffffff;
  --a1:#946000;--a1-ink:#ffffff;--a2:#0b7487;--a2-ink:#ffffff;
  --ok:#23854a;--warn:#a65200;
  --scene:#eef1f3;--part:#ffffff;--edge:#4f5962;--hose:#a8b0b8;
  --glass:#ffffff;--water:#3d8fd066;--rubber:#2b3137;--brick:#cfb2a6;
  --card:#1b1e22;--card-tx:#eef0f2;
  --garra-papel:#cfa575;--garra-contorno:#5a3a1e;--garra-pino:#c9982a;--garra-furo:#2b1d0f;
}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}
body{margin:0 auto;max-width:1400px;padding:18px;background:var(--bg);color:var(--tx);
  font:16px/1.4 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif;
  user-select:none;-webkit-user-select:none;-webkit-text-size-adjust:100%}
::selection{background:var(--coral);color:var(--stop-tx)}
button{font:inherit;color:inherit;border:0;margin:0;cursor:pointer;touch-action:manipulation}
:focus-visible{outline:3px solid var(--focus);outline-offset:2px}
.ico{width:20px;height:20px;flex:none;fill:none;stroke:currentColor;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
.c0{--ac:var(--a1);--ac-ink:var(--a1-ink)}
.c1{--ac:var(--a2);--ac-ink:var(--a2-ink)}

/* Cabeçalho */
.top{display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:14px 24px;
  background:var(--s1);border-radius:14px;padding:14px 16px 14px 14px;margin-bottom:16px}
.brand{display:flex;align-items:center;gap:14px;min-width:0}
.logo{width:50px;height:50px;border-radius:11px;background:var(--s2);color:var(--coral);display:grid;place-items:center;flex:none}
.logo .ico{width:30px;height:30px}
h1{margin:0;font-size:1.4rem;line-height:1.15;font-weight:800;letter-spacing:.02em;text-transform:uppercase;
  display:flex;flex-wrap:wrap;align-items:center;gap:4px 10px}
h1 em{font-style:normal;color:var(--coral)}
.volt{font-size:.72rem;font-weight:700;letter-spacing:.05em;padding:4px 8px;border-radius:6px;background:var(--s2);color:var(--mu)}
.sub{margin:3px 0 0;color:var(--mu);font-size:.9rem}
.tools{display:flex;flex-wrap:wrap;align-items:center;gap:8px}
.st{display:inline-flex;align-items:center;gap:8px;min-height:46px;padding:0 14px;border-radius:10px;
  background:var(--s2);font-size:.88rem;font-weight:600;color:var(--mu);white-space:nowrap}
.st b{color:var(--tx);font-weight:700;font-variant-numeric:tabular-nums}
.dot{width:10px;height:10px;border-radius:50%;background:var(--coral);flex:none}
.ok .dot{background:var(--ok)}
.btn{display:inline-flex;align-items:center;gap:8px;min-height:46px;padding:0 16px;border-radius:10px;
  background:var(--s3);font-weight:700;font-size:.9rem;white-space:nowrap;transition:background-color .1s}
.btn:active{background:var(--line)}

/* Grade principal */
.grid{display:grid;grid-template-columns:minmax(0,1.18fr) minmax(0,1fr);gap:16px;align-items:start}
.pn{background:var(--s1);border-radius:14px;padding:18px 20px 20px}
.hd{display:flex;align-items:center;justify-content:space-between;gap:12px;margin-bottom:14px}
h2{margin:0;font-size:1.12rem;font-weight:750;letter-spacing:.005em}
.hd p{margin:2px 0 0;color:var(--mu);font-size:.86rem}
.est{display:inline-flex;align-items:center;gap:8px;min-height:36px;padding:0 12px;border-radius:8px;
  background:var(--s2);color:var(--mu);font-size:.82rem;font-weight:700;letter-spacing:.03em;white-space:nowrap;
  transition:background-color .15s,color .15s}
.est::before{content:"";width:8px;height:8px;border-radius:50%;background:currentColor}
.est[data-s="0"]{background:var(--a1);color:var(--a1-ink)}
.est[data-s="1"]{background:var(--a2);color:var(--a2-ink)}
.est[data-s="c"]{background:var(--coral);color:var(--stop-tx)}

/* Cena */
.cena{position:relative;background:var(--scene);border-radius:10px;overflow:hidden}
.cena svg{display:block;width:100%;height:auto;max-height:62vh}
.info{position:absolute;top:12px;left:12px;background:var(--card);color:var(--card-tx);border-radius:8px;
  padding:9px 12px;font-size:.78rem;line-height:1.5}
.info b{display:block;font-size:.72rem;letter-spacing:.06em;text-transform:uppercase}
.pt{fill:var(--part);stroke:var(--edge);stroke-width:2;stroke-linejoin:round}
.ac{stroke:var(--ac)}
.ln{fill:none;stroke:var(--edge);stroke-width:2;stroke-linecap:round}
.thin{stroke-width:1.4}
.hole{fill:var(--scene);stroke:var(--edge);stroke-width:1.4}
.pin{fill:var(--edge)}
.hose{fill:none;stroke:var(--hose);stroke-width:4;stroke-linecap:round}
.brick{fill:var(--brick);stroke:var(--scene);stroke-width:2}
.sg{fill:var(--glass)}
.sw{fill:var(--water)}
.sr{fill:var(--rubber)}
.sp{stroke:var(--ac);stroke-width:4;stroke-linecap:round}
.sk{fill:none;stroke:var(--ac);stroke-width:1.2;opacity:.75}
.so{fill:none;stroke:var(--ac);stroke-width:2}
.sf{fill:var(--ac)}
.sn{fill:var(--edge)}
.se{fill:var(--ac);stroke:var(--scene);stroke-width:2}
.gq{fill:var(--garra-papel);stroke:var(--garra-contorno);stroke-width:2;stroke-linejoin:round;stroke-linecap:round}
.gq-o{stroke:var(--garra-contorno);stroke-width:.8}
.gq-p{fill:var(--garra-pino);stroke:var(--garra-contorno);stroke-width:1.2}
.gq-f{fill:var(--garra-furo)}

/* Barras das seringas */
.bars{display:grid;grid-template-columns:1fr 1fr;gap:12px;margin-top:14px}
.bx{background:var(--s2);border-radius:10px;padding:12px 14px 14px}
.bx .row{display:flex;justify-content:space-between;align-items:baseline;gap:10px}
.bx .nm{font-size:.84rem;font-weight:700}
.bx .nm span{display:block;color:var(--mu);font-weight:600;font-size:.8rem}
.pc{font-size:1.4rem;font-weight:800;color:var(--ac);font-variant-numeric:tabular-nums}
.tr{height:10px;border-radius:5px;background:var(--track);margin-top:10px;overflow:hidden}
.tr i{display:block;height:100%;width:50%;border-radius:inherit;background:var(--ac);transition:width .35s cubic-bezier(.16,1,.3,1)}

/* Controles */
.arm{padding:16px 0}
.arm+.arm{border-top:1px solid var(--line)}
.arm .row{display:flex;align-items:center;gap:12px}
.num{width:30px;height:30px;border-radius:8px;display:grid;place-items:center;font-weight:800;font-size:.95rem;
  background:var(--ac);color:var(--ac-ink);flex:none}
.arm h3{margin:0;font-size:1.08rem;font-weight:750;flex:1}
.mot{font-size:.8rem;color:var(--mu);white-space:nowrap}
.bt{display:grid;grid-template-columns:1fr 1fr;gap:12px;margin-top:12px}
.mv{touch-action:none;min-height:116px;border-radius:12px;background:var(--s2);
  display:flex;flex-direction:column;align-items:center;justify-content:center;gap:6px;
  font-weight:800;font-size:1.05rem;letter-spacing:.08em;text-transform:uppercase;
  transition:background-color .08s,color .08s,transform .08s}
.mv .ico{width:36px;height:36px;stroke-width:3;color:var(--ac)}
.mv:active,.mv.on{background:var(--ac);color:var(--ac-ink)}
.mv:active .ico,.mv.on .ico{color:inherit}
.mv:active{transform:scale(.98)}
.mv,.pa{position:relative}
kbd{display:none;position:absolute;top:8px;right:10px;min-width:26px;padding:2px 7px;border-radius:6px;background:var(--s3);color:var(--mu);font:700 .75rem/1.4 system-ui,sans-serif;letter-spacing:0;text-transform:none}
.tecl kbd{display:block}
.mv.on kbd,.pa kbd{background:#0000001f;color:inherit}
.av{min-height:1.35em;margin-top:8px;font-size:.84rem;font-weight:700;color:var(--warn)}
.pa{width:100%;min-height:78px;margin-top:4px;border-radius:12px;background:var(--stop);color:var(--stop-tx);
  display:flex;align-items:center;justify-content:center;gap:12px;
  font-size:1.18rem;font-weight:800;letter-spacing:.1em;text-transform:uppercase;transition:background-color .08s,transform .08s}
.pa .ico{width:24px;height:24px;fill:currentColor;stroke:none}
.pa:active{background:var(--stop-press);transform:scale(.99)}
.sw-row{display:flex;align-items:center;gap:14px;margin-top:16px;padding:12px 14px;border-radius:10px;background:var(--s2);cursor:pointer}
.sw-row input{appearance:none;-webkit-appearance:none;margin:0;flex:none;width:54px;height:32px;border-radius:16px;
  background:var(--track);position:relative;cursor:pointer;transition:background-color .15s}
.sw-row input::after{content:"";position:absolute;top:4px;left:4px;width:24px;height:24px;border-radius:50%;
  background:#fff;transition:transform .2s cubic-bezier(.16,1,.3,1)}
.sw-row input:checked{background:var(--ok)}
.sw-row input:checked::after{transform:translateX(22px)}
.sw-row strong{display:block;font-size:.95rem}
.sw-row span{display:block;font-size:.83rem;color:var(--mu)}

/* Terminal */
.term{margin-top:16px;padding:14px 16px 16px}
.term .hd{margin-bottom:10px}
.term h2{font-size:.95rem}
.lnk{min-height:40px;padding:0 14px;border-radius:8px;background:var(--s2);font-weight:700;font-size:.85rem;color:var(--mu)}
.lnk:active{background:var(--s3)}
#T{height:150px;overflow:auto;background:var(--term);color:var(--term-tx);border-radius:8px;padding:12px 14px;
  font:.8rem/1.6 ui-monospace,"SF Mono",Consolas,monospace;user-select:text;-webkit-user-select:text;
  scrollbar-width:thin;scrollbar-color:#3a4047 transparent}
#T::-webkit-scrollbar{width:8px}
#T::-webkit-scrollbar-thumb{background:#3a4047;border-radius:4px}
#T div{white-space:pre-wrap;word-break:break-all}
.g{color:var(--term-mu)}.y{color:var(--term-cmd)}.r{color:var(--term-stop)}
.o{color:var(--term-404)}.e{color:var(--term-evt)}.p{color:var(--term-acc)}

/*3D*/
.hdr{display:flex;align-items:center;gap:8px}
.seg3{display:flex;background:var(--s2);border-radius:8px;padding:3px}
.seg3[hidden]{display:none}
.seg3 button{min-height:30px;min-width:44px;padding:0 10px;border-radius:6px;font-weight:800;font-size:.8rem;color:var(--mu);background:transparent}
.seg3 button.on{background:var(--s3);color:var(--tx)}
#c3d{display:none;width:100%;aspect-ratio:600/432;max-height:62vh;touch-action:none;cursor:grab}
.cena.m3 #c3d{display:block}.cena.m3 svg{display:none}
@media(max-width:900px){#c3d{max-height:46vh}}
@media(max-width:560px){.hd{flex-wrap:wrap}.cena.m3 .dica3d{display:none!important}}
.dica3d{display:none;position:absolute;right:10px;bottom:10px;padding:5px 10px;border-radius:6px;background:var(--card);color:var(--card-tx);font-size:.72rem;font-weight:600;pointer-events:none;opacity:.85}
.cena.m3 .dica3d{display:block}
.cena.m3 .info{top:auto;bottom:10px;left:10px}
/*/3D*/
@media(max-width:900px){.grid{grid-template-columns:1fr}.cena svg{max-height:46vh}}
@media(max-width:560px){body{padding:10px}.pn{padding:14px}.top{padding:12px}
  h1{font-size:1.15rem}.bars{grid-template-columns:1fr}.bt{gap:10px}.mv{min-height:100px}
  .info{top:8px;left:8px;padding:6px 9px;font-size:.68rem}.tools{width:100%}}
@media(orientation:landscape) and (max-height:640px){body{padding:10px}.top{margin-bottom:10px}
  .grid{gap:10px}.pn{padding:14px}.cena svg{max-height:50vh}.mv{min-height:88px}.arm{padding:10px 0}}
@media(prefers-reduced-motion:reduce){*{transition:none!important}}
</style>
</head>
<body>
<header class="top">
  <div class="brand">
    <div class="logo"><svg class="ico" viewBox="0 0 24 24"><path d="M3 21h9M6 21V4M6 4l13 4M6 9l13-1M18 8v5M16 13h4l-1 3h-2z"/></svg></div>
    <div>
      <h1>Hydro-Crane <em>ESP32</em><span class="volt">6V DC</span></h1>
      <p class="sub">Controle motorizado • 2 braços hidráulicos</p>
    </div>
  </div>
  <div class="tools">
    <span class="st" id="ip"><i class="dot"></i>IP <b id="ipv">192.168.4.1</b></span>
    <span class="st" id="wf">Wi-Fi: ...</span>
    <button class="btn" id="cent"><svg class="ico" viewBox="0 0 24 24"><circle cx="12" cy="12" r="7"/><path d="M12 2v5M12 17v5M2 12h5M17 12h5"/></svg>Centralizar</button>
    <button class="btn" id="tema"><svg class="ico" viewBox="0 0 24 24"><circle cx="12" cy="12" r="8"/><path d="M12 4a8 8 0 0 0 0 16z" fill="currentColor"/></svg><span id="temat">Tema claro</span></button>
  </div>
</header>

<div class="grid">
  <section class="pn">
    <div class="hd"><h2>Vista lateral • Braços</h2><div class="hdr"><div class="seg3" id="modo" hidden><button data-m="3">3D</button><button data-m="2">2D</button></div><span class="est" id="est" data-s="r">Sistema em repouso</span></div></div>
    <div class="cena">
      <div class="info"><b>Seringas manuais (2x)</b>Base giratória: manual<br>Garra frontal: manual</div>
      <canvas id="c3d" aria-label="Modelo 3D do braço hidráulico"></canvas>
      <div class="dica3d">Arraste para girar • pinça ou roda para zoom • toque duplo volta</div>
      <svg id="cena" viewBox="0 -70 600 432" role="img" aria-label="Desenho lateral do braço hidráulico">
        <line class="ln" x1="16" y1="352" x2="584" y2="352"/>
        <path class="ln thin" d="M40 352l-8 9M80 352l-8 9M120 352l-8 9M160 352l-8 9M200 352l-8 9M240 352l-8 9M280 352l-8 9M320 352l-8 9M360 352l-8 9M400 352l-8 9M440 352l-8 9M480 352l-8 9M520 352l-8 9M560 352l-8 9"/>
        <g>
          <rect class="brick" x="512" y="335" width="36" height="17" rx="2"/><rect class="brick" x="548" y="335" width="36" height="17" rx="2"/>
          <rect class="brick" x="530" y="318" width="36" height="17" rx="2"/><rect class="brick" x="566" y="318" width="18" height="17" rx="2"/>
          <rect class="brick" x="512" y="318" width="18" height="17" rx="2"/><rect class="brick" x="548" y="301" width="36" height="17" rx="2"/>
        </g>
        <path id="h0" class="hose"/><path id="h1" class="hose"/>
        <circle class="pt" cx="178" cy="332" r="20"/><circle class="hole" cx="178" cy="332" r="7"/>
        <circle class="pt" cx="336" cy="332" r="20"/><circle class="hole" cx="336" cy="332" r="7"/>
        <rect class="pt" x="140" y="296" width="232" height="24" rx="6"/>
        <circle class="hole" cx="160" cy="308" r="3"/><circle class="hole" cx="352" cy="308" r="3"/>
        <rect class="pt" x="152" y="270" width="58" height="26" rx="4"/>
        <circle class="hole" cx="168" cy="283" r="6"/><circle class="hole" cx="194" cy="283" r="6"/>
        <rect class="pt" x="220" y="284" width="60" height="12" rx="3"/>
        <rect class="pt" x="234" y="166" width="8" height="118" rx="2"/>
        <rect class="pt" x="258" y="166" width="8" height="118" rx="2"/>
        <path class="ln thin" d="M238 280h24M238 252h24M238 224h24M238 196h24M238 280L262 252M262 280L238 252M238 252L262 224M262 252L238 224M238 224L262 196M262 224L238 196M238 196L262 172M262 196L238 172"/>
        <path class="pt" d="M228 184V172Q250 140 272 172V184Z"/>
        <path class="pt" d="M264 266L294 274V288L264 286Z"/>
        <g id="gA" class="c0" transform="translate(250 160)">
          <path class="pt ac" d="M66 12L78 27L90 12Z"/><circle class="hole" cx="78" cy="20" r="3"/>
          <path class="pt ac" d="M48 -12L60 -33L72 -12Z"/><circle class="hole" cx="60" cy="-26" r="3"/>
          <rect class="pt ac" x="-16" y="-13" width="202" height="26" rx="13"/>
          <g id="furosA"></g>
          <g id="gB" class="c1" transform="translate(170 0)">
            <path class="pt ac" d="M-7 8L-40 -24L-28 -38L7 -8Z"/><circle class="hole" cx="-30" cy="-28" r="3"/>
            <rect class="pt ac" x="-13" y="-10" width="166" height="20" rx="10"/>
            <g id="furosB"></g>
            <g id="gC" transform="translate(140 0)">
              <defs>
                <pattern id="ondu" width="3" height="4" patternUnits="userSpaceOnUse"><path class="gq-o" d="M1.5 0v4"/></pattern>
                <path id="pinca" class="gq" vector-effect="non-scaling-stroke" d="M-3 16C-13 11-23 19-23 33C-23 48-16 60-4 66L-2 62L-6 59L-2.5 55.5L-9.5 52L-5 48.5L-11.5 45L-6.5 41.5L-11.5 38L-6 34.5L-10 31L-4 28L-7 25L-4 21Z"/>
              </defs>
              <rect class="gq" x="-8" y="-5" width="16" height="22" rx="4"/>
              <rect class="gq" x="-16" y="12" width="32" height="15" rx="6"/>
              <rect x="-13" y="13.5" width="26" height="3.5" fill="url(#ondu)"/>
              <use href="#pinca" transform="rotate(-10 10.6 21.8) matrix(-.88 0 0 .88 0 2.4)"/>
              <use href="#pinca" transform="rotate(10 -12 22)"/>
              <circle class="gq-p" cx="-12" cy="22" r="3.4"/><circle class="gq-f" cx="-12" cy="22" r="1.1"/>
              <circle class="gq-p" cx="10.6" cy="21.8" r="3.2"/><circle class="gq-f" cx="10.6" cy="21.8" r="1.1"/>
              <circle class="gq-p" r="4.2"/><circle class="gq-f" r="1.4"/>
            </g>
            <circle class="pt ac" r="12"/><circle class="pin" r="4"/>
          </g>
          <circle class="pt ac" r="14"/><circle class="pin" r="5"/>
        </g>
        <g id="s0" class="c0"></g>
        <g id="s1" class="c1"></g>
        <circle class="pin" cx="290" cy="280" r="3.5"/>
      </svg>
    </div>
    <div class="bars">
      <div class="bx c0"><div class="row"><div class="nm">Seringa 1<span>Braço auxiliar</span></div><b class="pc" id="pc0">50%</b></div><div class="tr"><i id="pb0"></i></div></div>
      <div class="bx c1"><div class="row"><div class="nm">Seringa 2<span>Braço com garra</span></div><b class="pc" id="pc1">50%</b></div><div class="tr"><i id="pb1"></i></div></div>
    </div>
  </section>

  <div>
    <section class="pn">
      <div class="hd" style="margin-bottom:0"><div><h2>Controle dos braços</h2><p>2 seringas motorizadas (ponte H L298N)</p></div></div>
      <div id="ctl"></div>
      <button class="pa" id="pt"><svg class="ico" viewBox="0 0 24 24"><rect x="5" y="5" width="14" height="14" rx="2"/></svg>Parar tudo<kbd>Espaço</kbd></button>
      <label class="sw-row"><input type="checkbox" id="seg" checked><div><strong>Modo segurar</strong><span id="segd">Ligado: soltou o botão, o braço para.</span></div></label>
    </section>
    <section class="pn term">
      <div class="hd"><h2>Terminal HTTP (ESP32)</h2><button class="lnk" id="lim">Limpar</button></div>
      <div id="T"></div>
    </section>
  </div>
</div>

<script>
const NOMES=["Braço auxiliar","Braço com a garra"],MOT=["A","B"],$=id=>document.getElementById(id),T=$('T');
let alvoP=[50,50],show=[50,50],ultId=0,online=null;
const R=(x,y,d)=>{const r=d*Math.PI/180,c=Math.cos(r),s=Math.sin(r);return[x*c-y*s,x*s+y*c]};
const at=(id,k,v)=>$(id).setAttribute(k,v);
const CX=250,CY=160,LA=170,LB=140,LERP=matchMedia('(prefers-reduced-motion: reduce)').matches?1:.16;

// Geometria: ângulo do braço auxiliar (aA) e giro relativo do braço com garra (rB)
function geo(p0,p1){const aA=12+.4*p0,rB=80-.6*p1,
  W=(x,y)=>{const[a,b]=R(x,y,-aA);return[CX+a,CY+b]},
  WB=(x,y)=>{const[a,b]=R(x,y,rB);return W(LA+a,b)};
  return{aA,rB,W,WB}}
// Seringa 1: suporte na coluna -> olhal sob o braço auxiliar. Seringa 2: topo do braço auxiliar -> alavanca do braço com garra.
const SER=[{a:()=>[290,280],b:g=>g.W(78,20)},{a:g=>g.W(60,-26),b:g=>g.WB(-30,-28)}];
const SC=SER.map((s,k)=>{const ds=[0,100].map(p=>{const g=k?geo(50,p):geo(p,50),a=s.a(g),b=s.b(g);return Math.hypot(b[0]-a[0],b[1]-a[1])}),
  mn=Math.min(...ds),mx=Math.max(...ds),Lb=Math.round(Math.min(mn-14,Math.max(mn*.68,mx-mn+20)));return{Lb,Lr:mx-Lb+8}});

SC.forEach((c,k)=>{let tk='';for(let x=10;x<c.Lb-8;x+=7)tk+=`M${x} -9v${(x-10)%14?3:6}`;
  $('s'+k).innerHTML=`<rect class="sn" x="-12" y="-3" width="12" height="6" rx="1"/>
  <rect class="sg" y="-9" width="${c.Lb}" height="18" rx="3"/>
  <rect class="sw" id="s${k}w" x="2" y="-7" height="14" width="10"/>
  <line class="sp" id="s${k}p" y1="0" y2="0"/>
  <rect class="sr" id="s${k}r" y="-8" width="7" height="16" rx="1.5"/>
  <path class="sk" d="${tk}"/>
  <rect class="so" y="-9" width="${c.Lb}" height="18" rx="3"/>
  <rect class="sf" x="${c.Lb-2}" y="-14" width="5" height="28" rx="1.5"/>
  <circle class="se" id="s${k}e" r="5.5"/>`});
const furos=(id,de,ate,p,r)=>{let h='';for(let x=de;x<=ate;x+=p)h+=`<circle class="hole" cx="${x}" r="${r}"/>`;$(id).innerHTML=h};
furos('furosA',24,150,21,4);furos('furosB',22,118,24,3.5);

// Desenha uma seringa entre a (bico) e b (pino do êmbolo); devolve a posição do bico
function ser(k,a,b){const c=SC[k],dx=b[0]-a[0],dy=b[1]-a[1],d=Math.hypot(dx,dy)||1,ux=dx/d,uy=dy/d,
  r=Math.max(8,Math.min(c.Lb-10,d-c.Lr));
  at('s'+k,'transform',`translate(${a[0].toFixed(1)} ${a[1].toFixed(1)}) rotate(${(Math.atan2(dy,dx)*180/Math.PI).toFixed(2)})`);
  at('s'+k+'w','width',(r-2).toFixed(1));at('s'+k+'r','x',r.toFixed(1));
  at('s'+k+'p','x1',(r+7).toFixed(1));at('s'+k+'p','x2',d.toFixed(1));at('s'+k+'e','cx',d.toFixed(1));
  return[a[0]-ux*12,a[1]-uy*12]}
function desenhar(){
  show=show.map((v,i)=>v+(alvoP[i]-v)*LERP);
  const g=geo(show[0],show[1]);
  at('gA','transform',`translate(${CX} ${CY}) rotate(${(-g.aA).toFixed(2)})`);
  at('gB','transform',`translate(${LA} 0) rotate(${g.rB.toFixed(2)})`);
  at('gC','transform',`translate(${LB} 0) rotate(${(g.aA-g.rB).toFixed(2)})`);
  const n=SER.map((s,k)=>ser(k,s.a(g),s.b(g)).map(v=>v.toFixed(1)));
  at('h0','d',`M${n[0]} C${n[0][0]} ${+n[0][1]+34} 196 312 194 277`);
  at('h1','d',`M${n[1]} C${+n[1][0]-46} ${+n[1][1]+12} 220 196 220 246S206 268 170 277`);
  requestAnimationFrame(desenhar)}
desenhar();

const SETA={F:'M5 15l7-7 7 7',R:'M5 9l7 7 7-7'},TEC={'0F':'W','0R':'S','1F':'↑','1R':'↓'};
NOMES.forEach((n,i)=>$('ctl').insertAdjacentHTML('beforeend',
 `<div class="arm c${i}"><div class="row"><span class="num">${i+1}</span><h3>${n}</h3><span class="mot">L298N • Motor ${MOT[i]}</span></div>
  <div class="bt">${['F','R'].map(a=>`<button class="mv" data-i="${i}" data-a="${a}"><svg class="ico" viewBox="0 0 24 24"><path d="${SETA[a]}"/></svg>${a=='F'?'Subir':'Descer'}<kbd>${TEC[i+a]}</kbd></button>`).join('')}</div>
  <div class="av" id="av${i}"></div></div>`));

async function enviar(u,n=3){for(let k=0;k<n;k++){try{onSt(await(await fetch(u,{cache:'no-store'})).json());return}catch(e){await new Promise(r=>setTimeout(r,150))}}}
document.querySelectorAll('.mv').forEach(b=>{
  b.onpointerdown=e=>{e.preventDefault();b.setPointerCapture(e.pointerId);enviar(`/cmd?c=${b.dataset.i}&a=${b.dataset.a}`)};
  const up=()=>{if($('seg').checked)enviar(`/cmd?c=${b.dataset.i}&a=S`)};
  b.onpointerup=up;b.onpointercancel=up;b.oncontextmenu=e=>e.preventDefault()});
$('pt').onpointerdown=()=>enviar('/parar');
$('cent').onclick=()=>enviar('/centralizar');
window.addEventListener('blur',()=>{for(const k in presas)delete presas[k];enviar('/parar')});
// Atalhos de teclado: W/S = braço auxiliar, setas cima/baixo = braço com a garra, Espaço = parar tudo
const TECLAS={KeyW:[0,'F'],KeyS:[0,'R'],ArrowUp:[1,'F'],ArrowDown:[1,'R']},presas={};
const botao=(i,a)=>document.querySelector(`.mv[data-i="${i}"][data-a="${a}"]`);
addEventListener('keydown',e=>{
  if(e.ctrlKey||e.altKey||e.metaKey)return;
  document.body.classList.add('tecl');
  if(e.code=='Space'){e.preventDefault();if(!e.repeat)enviar('/parar');return}
  const t=TECLAS[e.code];if(!t)return;e.preventDefault();
  if(e.repeat||presas[e.code])return;presas[e.code]=1;
  botao(...t).classList.add('on');enviar(`/cmd?c=${t[0]}&a=${t[1]}`)});
addEventListener('keyup',e=>{const t=TECLAS[e.code];if(!t||!presas[e.code])return;e.preventDefault();delete presas[e.code];
  if(!$('seg').checked)return;
  botao(...t).classList.remove('on');
  const outra=Object.keys(presas).find(k=>TECLAS[k][0]==t[0]);
  enviar(outra?`/cmd?c=${t[0]}&a=${TECLAS[outra][1]}`:`/cmd?c=${t[0]}&a=S`)});
$('seg').onchange=()=>$('segd').textContent=$('seg').checked?'Ligado: soltou o botão, o braço para.':'Desligado: um toque move até você apertar Parar tudo.';
function tema(l){document.documentElement.dataset.t=l?'l':'d';$('temat').textContent=l?'Tema escuro':'Tema claro';try{localStorage.t=l?'l':'d'}catch(e){}}
try{if(localStorage.t=='l')tema(true)}catch(e){}
$('tema').onclick=()=>tema(document.documentElement.dataset.t!='l');
$('lim').onclick=()=>T.innerHTML='';
$('ipv').textContent=location.hostname||'192.168.4.1';

function add(t,c){const d=document.createElement('div');d.className=c;d.textContent=t;T.appendChild(d);while(T.children.length>150)T.firstChild.remove();T.scrollTop=T.scrollHeight}
function linha(l){const c=l.k==0?'e':l.m.includes('/parar')?'r':l.k==404?'o':l.m.includes('/cmd')?'y':l.m.includes('/centr')?'p':'g';
  add(`[${l.t}] ${l.m}`+(l.k?`  ${l.k}  ${l.ip}`:''),c)}
add('> Pronto: 2 braços motorizados ('+$('ipv').textContent+')','p');

function onSt(d){
  d.c.forEach((s,i)=>{alvoP[i]=s.p;$('pc'+i).textContent=Math.round(s.p)+'%';$('pb'+i).style.width=s.p+'%';
    $('av'+i).textContent=s.fa?'No limite de cima: só pode descer.':s.fr?'No limite de baixo: só pode subir.':''});
  document.querySelectorAll('.mv').forEach(b=>b.classList.toggle('on',d.c[b.dataset.i].d==(b.dataset.a=='F'?1:-1)));
  const mv=d.c.map((s,i)=>s.d?i:-1).filter(i=>i>=0),cz=d.c.some(s=>s.t),e=$('est');
  if(cz){e.textContent='Centralizando...';e.dataset.s='c'}
  else if(mv.length>1){e.textContent='Os dois braços em movimento';e.dataset.s='c'}
  else if(mv.length){const m=mv[0];e.textContent=`${NOMES[m]} ${d.c[m].d>0?'subindo':'descendo'}`;e.dataset.s=m}
  else{e.textContent='Sistema em repouso';e.dataset.s='r'}
  if(d.log)d.log.forEach(linha);
  if(d.id!==undefined)ultId=d.id}
function setOn(o){if(o===online)return;online=o;$('ip').classList.toggle('ok',o);$('wf').textContent='Wi-Fi: '+(o?'Ativo':'Sem sinal');
  if(o!==null)add(o?'> Conectado ao ESP32':'> [sem conexão]',o?'p':'o')}
async function poll(){try{const d=await(await fetch('/status?l='+ultId,{cache:'no-store'})).json();setOn(true);onSt(d)}catch(e){setOn(false)}setTimeout(poll,400)}
poll();
</script>
<!--3D-->
<script>
// ===== Vista 3D em WebGL puro (sem bibliotecas). Se o WebGL falhar, a página continua no desenho 2D. =====
(()=>{
const cv=$('c3d'),cena=cv.parentNode,md=$('modo'),PI=Math.PI,R=a=>a*PI/180;
let gl=null;try{gl=cv.getContext('webgl',{antialias:true})||cv.getContext('experimental-webgl')}catch(e){}
if(!gl)return;
try{
// ---------- Matrizes 4x4 (coluna principal) ----------
const I=()=>{const m=new Float32Array(16);m[0]=m[5]=m[10]=m[15]=1;return m};
const mul=(a,b)=>{const o=new Float32Array(16);for(let i=0;i<4;i++)for(let j=0;j<4;j++){let s=0;for(let k=0;k<4;k++)s+=a[k*4+j]*b[i*4+k];o[i*4+j]=s}return o};
const Tm=(x,y,z)=>{const m=I();m[12]=x;m[13]=y;m[14]=z;return m};
const Rx=a=>{const m=I(),c=Math.cos(a),s=Math.sin(a);m[5]=m[10]=c;m[6]=s;m[9]=-s;return m};
const Rz=a=>{const m=I(),c=Math.cos(a),s=Math.sin(a);m[0]=m[5]=c;m[1]=s;m[4]=-s;return m};
const persp=(fy,as,n,f)=>{const m=new Float32Array(16),t=1/Math.tan(fy/2);m[0]=t/as;m[5]=t;m[10]=(f+n)/(n-f);m[11]=-1;m[14]=2*f*n/(n-f);return m};
const ortho=(w,h,n,f)=>{const m=I();m[0]=1/w;m[5]=1/h;m[10]=-2/(f-n);m[14]=-(f+n)/(f-n);return m};
const sub=(a,b)=>[a[0]-b[0],a[1]-b[1],a[2]-b[2]],cr=(a,b)=>[a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]];
const nz=a=>{const l=Math.hypot(...a)||1;return a.map(v=>v/l)};
const look=(e,c)=>{const z=nz(sub(e,c)),x=nz(cr([0,1,0],z)),y=cr(z,x),m=I();
  for(let i=0;i<3;i++){m[i*4]=x[i];m[i*4+1]=y[i];m[i*4+2]=z[i]}
  m[12]=-(x[0]*e[0]+x[1]*e[1]+x[2]*e[2]);m[13]=-(y[0]*e[0]+y[1]*e[1]+y[2]*e[2]);m[14]=-(z[0]*e[0]+z[1]*e[1]+z[2]*e[2]);return m};

// ---------- Construtor de geometria: posição, normal, cor (rgb + padrão), uv ----------
let G,BM;
const vx=(p,n,c,u)=>{const m=BM,[x,y,z]=p;G.push(m[0]*x+m[4]*y+m[8]*z+m[12],m[1]*x+m[5]*y+m[9]*z+m[13],m[2]*x+m[6]*y+m[10]*z+m[14],
  m[0]*n[0]+m[4]*n[1]+m[8]*n[2],m[1]*n[0]+m[5]*n[1]+m[9]*n[2],m[2]*n[0]+m[6]*n[1]+m[10]*n[2],c[0],c[1],c[2],c[3],u[0],u[1])};
const at=(m,f)=>{const o=BM;BM=mul(o,m);f();BM=o};
const area=S=>S.reduce((s,p,i)=>{const q=S[(i+1)%S.length];return s+p[0]*q[1]-q[0]*p[1]},0)/2;
function ear(P){const idx=P.map((_,i)=>i),out=[],ar=(a,b,c)=>(b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]);
  let g=0;while(idx.length>3&&g++<9999){let f=0;
    for(let i=0;i<idx.length&&!f;i++){const n=idx.length,ia=idx[(i+n-1)%n],ib=idx[i],ic=idx[(i+1)%n],a=P[ia],b=P[ib],c=P[ic];
      if(ar(a,b,c)<=1e-9)continue;
      if(idx.some(j=>j!=ia&&j!=ib&&j!=ic&&ar(a,b,P[j])>=0&&ar(b,c,P[j])>=0&&ar(c,a,P[j])>=0))continue;
      out.push(ia,ib,ic);idx.splice(i,1);f=1}
    if(!f)break}
  if(idx.length==3)out.push(...idx);return out}
// Extrusão de um contorno 2D (plano XY) entre z0 e z1. Bordas com o miolo ondulado.
function ext(S,z0,z1,cf,ce){
  if(area(S)<0)S=S.slice().reverse();
  S=S.filter((p,i)=>{const q=S[(i+1)%S.length];return Math.hypot(p[0]-q[0],p[1]-q[1])>1e-5});
  const n=S.length,ix=ear(S);
  for(let i=0;i<ix.length;i+=3){const t=[S[ix[i]],S[ix[i+1]],S[ix[i+2]]];
    t.forEach(p=>vx([p[0],p[1],z1],[0,0,1],cf,p));t.forEach(p=>vx([p[0],p[1],z0],[0,0,-1],cf,p))}
  const en=S.map((p,i)=>{const q=S[(i+1)%n];return nz([q[1]-p[1],p[0]-q[0],0])}),
    sm=(a,b)=>a[0]*b[0]+a[1]*b[1]>.8?nz([a[0]+b[0],a[1]+b[1],0]):a;
  let u=0;
  for(let i=0;i<n;i++){const p=S[i],q=S[(i+1)%n],e=en[i],na=sm(e,en[(i+n-1)%n]),nb=sm(e,en[(i+1)%n]),l=Math.hypot(q[0]-p[0],q[1]-p[1]);
    const a0=[p[0],p[1],z0],a1=[p[0],p[1],z1],b0=[q[0],q[1],z0],b1=[q[0],q[1],z1];
    vx(a0,na,ce,[u,z0]);vx(b0,nb,ce,[u+l,z0]);vx(b1,nb,ce,[u+l,z1]);
    vx(a0,na,ce,[u,z0]);vx(b1,nb,ce,[u+l,z1]);vx(a1,na,ce,[u,z1]);u+=l}}
// Sólido de revolução em torno de Y. col pode ser uma cor ou uma lista (uma por trecho do perfil).
function lathe(P,seg,col){
  for(let j=0;j<P.length-1;j++){const[a,ya]=P[j],[b,yb]=P[j+1],nn=nz([yb-ya,a-b]),c=Array.isArray(col[0])?col[j]:col;
    for(let k=0;k<seg;k++){const t0=k/seg*2*PI,t1=(k+1)/seg*2*PI,
      V=(r,y,t)=>[[r*Math.cos(t),y,r*Math.sin(t)],[nn[0]*Math.cos(t),nn[1],nn[0]*Math.sin(t)],[t*r,y]],
      q=[V(a,ya,t0),V(b,yb,t0),V(b,yb,t1),V(a,ya,t1)];
      for(const i of[0,1,2,0,2,3])vx(q[i][0],q[i][1],c,q[i][2])}}}

// ---------- Contornos ----------
const arc=(cx,cy,r,a0,a1,n,o)=>{for(let i=0;i<=n;i++){const a=a0+(a1-a0)*i/n;o.push([cx+r*Math.cos(a),cy+r*Math.sin(a)])}return o};
const stad=(L,r)=>{const o=[];arc(L,0,r,-PI/2,PI/2,12,o);return arc(0,0,r,PI/2,PI*1.5,12,o)};
const tomb=(w,h)=>arc(0,h,w/2,0,PI,14,[[-w/2,0],[w/2,0]]);
const rr=(w,h,r,dx=0,dy=0)=>{const o=[],x=w/2-r,y=h/2-r;arc(x,-y,r,-PI/2,0,4,o);arc(x,y,r,0,PI/2,4,o);arc(-x,y,r,PI/2,PI,4,o);arc(-x,-y,r,PI,PI*1.5,4,o);return o.map(p=>[p[0]+dx,p[1]+dy])};
const jaw=s=>{const o=[[1,.7],[-1,.9],[-1.5,-1.2],[-1.7,-3.6],[-1.1,-6.2],[.1,-7]];
  for(let k=0;k<6;k++){const y=-6.4+k;o.push([.25+k*.06,y],[.95+k*.03,y+.5])}
  o.push([1.1,-.4]);return o.map(p=>[p[0]*s,p[1]])};

// ---------- Cores (rgb + padrão: 0 liso, 1 ondulado, 2 madeira, 3 graduação) ----------
const BGc=[0,0,0],K=[.78,.61,.43,0],K2=[.75,.58,.4,0],KE=[.52,.38,.25,1],BX=[.71,.55,.38,0],
  WOOD=[.88,.8,.68,2],WOODE=[.76,.66,.52,0],GOLD=[.86,.66,.26,0],DARK=[.14,.11,.08,0];
const dbl=(S,zc,t,cf,ce)=>{for(const s of[1,-1])ext(S,s*zc-t/2,s*zc+t/2,cf,ce)};
const disco=(r,h)=>lathe([[0,0],[r,0],[r,h],[0,h]],26,[K,KE,K]);
const pilha=(z,n)=>{for(const s of[1,-1])for(let k=0;k<n;k++)at(mul(Tm(0,0,s>0?z+k*.3:-z-(k+1)*.3),Rx(PI/2)),()=>disco(1.9,.28))};
const pino=z=>{at(mul(Tm(0,0,-z-.1),Rx(PI/2)),()=>lathe([[0,0],[.3,0],[.3,2*z+.2],[0,2*z+.2]],12,GOLD));
  for(const s of[1,-1])at(mul(Tm(0,0,s*(z+.1)),Rx(s*PI/2)),()=>{
    lathe([[0,0],[.8,0],[.78,.1],[.62,.2],[.35,.27],[.15,.29]],20,GOLD);lathe([[.15,.29],[.15,.2],[0,.2]],10,DARK)})};

// ---------- Cena: hierarquia base > segmento 1 > segmento 2 > segmento 3 > garra ----------
// Juntas motorizadas: ombro = Motor A (braço auxiliar); topo = Motor B (braço com a garra).
// Faixas limitadas para as peças não se atravessarem nem tocarem a mesa.
const J={a:0,b:0},juntas=()=>{J.a=R(127-.42*show[0]);J.b=R(92-.62*show[1])};
const nodes=[],meshes=[];
const node=(p,f)=>{const n={p,f,w:I()};nodes.push(n);return n};
const mesh=(n,f,Sp=0,A=1)=>{G=[];BM=I();f();const b=gl.createBuffer();gl.bindBuffer(gl.ARRAY_BUFFER,b);
  gl.bufferData(gl.ARRAY_BUFFER,new Float32Array(G),gl.STATIC_DRAW);meshes.push({n,b,c:G.length/12,Sp,A})};
const W0=node(null,I);
mesh(W0,()=>at(mul(Tm(0,-2,0),Rx(-PI/2)),()=>ext(rr(420,420,1),0,2,WOOD,WOODE)));
const BS=node(W0,()=>Tm(12,0,0));
mesh(BS,()=>{at(Rx(-PI/2),()=>ext(rr(13,13,1.6),0,4,BX,BX));at(Tm(0,4,0),()=>dbl(tomb(6,12),2.4,.4,K,KE))});
const S1=node(BS,()=>mul(Tm(0,16,0),Rz(J.a)));
mesh(S1,()=>dbl(stad(8,1.5),1.55,.4,K,KE));mesh(S1,()=>pino(2.6),40);
const S2=node(S1,()=>mul(Tm(8,0,0),Rz(R(57))));
mesh(S2,()=>dbl(stad(20,1.6),2,.4,K2,KE));mesh(S2,()=>pino(2.2),40);
const S3=node(S2,()=>mul(Tm(20,0,0),Rz(J.b)));
mesh(S3,()=>{dbl(stad(12,1.4),1.1,.4,K,KE);pilha(2.2,3)});mesh(S3,()=>pino(3.1),40);
const S4=node(S3,()=>mul(Tm(12,0,0),Rz(R(90))));
mesh(S4,()=>{dbl(rr(5.2,2.4,1.1,0,-.6),.75,.3,K2,KE);pilha(1.3,3)});mesh(S4,()=>pino(2.2),40);
for(const s of[-1,1]){const Jn=node(S4,()=>mul(Tm(1.3*s,-1,0),Rz(R(12*s))));
  mesh(Jn,()=>dbl(jaw(-s),.25,.3,K,KE));mesh(Jn,()=>pino(.9),40)}

// ---------- Shaders ----------
const HP='#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n';
const VS='attribute vec3 P,N;attribute vec4 C;attribute vec2 U;uniform mat4 VP,Mm,LS;varying vec3 vN,vW;varying vec4 vC,vL;varying vec2 vU;'+
 'void main(){vec4 w=Mm*vec4(P,1.);vW=w.xyz;vN=(Mm*vec4(N,0.)).xyz;vC=C;vU=U;vL=LS*w;gl_Position=VP*w;}';
const FS=HP+'uniform vec3 Ld,Cam,Sky,Gnd,Bg;uniform float A,Sp,Sh;uniform sampler2D SM;varying vec3 vN,vW;varying vec4 vC,vL;varying vec2 vU;'+
 'float h(vec2 p){return fract(sin(dot(p,vec2(12.9898,78.233)))*43758.5453);}'+
 'float vn(vec2 p){vec2 i=floor(p),f=fract(p);f=f*f*(3.-2.*f);return mix(mix(h(i),h(i+vec2(1.,0.)),f.x),mix(h(i+vec2(0.,1.)),h(i+1.),f.x),f.y);}'+
 'float un(vec4 c){return dot(c,vec4(1.,1./255.,1./65025.,1./16581375.));}'+
 'void main(){vec3 n=normalize(vN),c=vC.rgb;float p=vC.a;'+
 'if(p>.5&&p<1.5)c*=.74+.26*smoothstep(.15,.95,abs(sin(vU.x*16.)));'+
 'else if(p>1.5&&p<2.5)c*=.94+.04*sin(vU.y*2.3+sin(vU.x*.21)*1.7+sin(vU.x*.06+vU.y*.4)*3.)+.03*h(floor(vec2(vU.x*.25,vU.y*7.)));'+
 'else if(p>2.5)c=mix(c,vec3(.12),step(.88,fract(vU.y*2.))*.7);'+
 'c*=.94+.06*vn(vU*7.)+.03*vn(vU*41.);'+
 // sombra de contato: escurece perto da mesa e em volta da base
 'if(p>1.5&&p<2.5){vec2 q=abs(vW.xz-vec2(12.,0.))-vec2(6.5);c*=mix(.62,1.,smoothstep(0.,2.8,length(max(q,0.))));}else c*=mix(.7,1.,smoothstep(-.5,3.,vW.y));'+
 'vec3 L=normalize(Ld);float d=max(dot(n,L),0.),s=1.;'+
 'vec3 q=vL.xyz/vL.w*.5+.5;if(Sh>.5&&q.x>0.&&q.x<1.&&q.y>0.&&q.y<1.){float b=.0012+.002*(1.-d);s=0.;'+
 'for(int x=-1;x<=1;x++)for(int y=-1;y<=1;y++)s+=q.z-b>un(texture2D(SM,q.xy+vec2(float(x),float(y))/1024.))?0.:1.;s=mix(.35,1.,s/9.);}'+
 'vec3 V=normalize(Cam-vW),H=normalize(L+V);float sp=Sp>0.?pow(max(dot(n,H),0.),Sp)*.45:0.;'+
 'vec3 col=c*(mix(Gnd,Sky,n.y*.5+.5)+d*s*vec3(1.,.95,.86)*.78)+sp*s+pow(1.-max(dot(n,V),0.),3.)*.06;'+
 'gl_FragColor=vec4(mix(col,Bg,smoothstep(150.,280.,length(Cam-vW))),A);}';
const VSs='attribute vec3 P;uniform mat4 LS,Mm;void main(){gl_Position=LS*Mm*vec4(P,1.);}';
const FSs=HP+'void main(){vec4 e=fract(gl_FragCoord.z*vec4(1.,255.,65025.,16581375.));gl_FragColor=e-e.yzww*vec4(1./255.,1./255.,1./255.,0.);}';
const prog=(v,f)=>{const p=gl.createProgram();for(const[t,s]of[[gl.VERTEX_SHADER,v],[gl.FRAGMENT_SHADER,f]]){const o=gl.createShader(t);gl.shaderSource(o,s);gl.compileShader(o);
    if(!gl.getShaderParameter(o,gl.COMPILE_STATUS))throw gl.getShaderInfoLog(o);gl.attachShader(p,o)}
  ['P','N','C','U'].forEach((a,i)=>gl.bindAttribLocation(p,i,a));gl.linkProgram(p);
  if(!gl.getProgramParameter(p,gl.LINK_STATUS))throw gl.getProgramInfoLog(p);
  const u={};for(let i=gl.getProgramParameter(p,gl.ACTIVE_UNIFORMS);i--;){const n=gl.getActiveUniform(p,i).name;u[n]=gl.getUniformLocation(p,n)}
  p.u=u;return p};
const PM=prog(VS,FS),PSh=prog(VSs,FSs);

// ---------- Mapa de sombra ----------
const SZ=1024,tx=gl.createTexture(),fb=gl.createFramebuffer(),rb=gl.createRenderbuffer();
gl.bindTexture(gl.TEXTURE_2D,tx);gl.texImage2D(gl.TEXTURE_2D,0,gl.RGBA,SZ,SZ,0,gl.RGBA,gl.UNSIGNED_BYTE,null);
for(const[k,v]of[[gl.TEXTURE_MIN_FILTER,gl.NEAREST],[gl.TEXTURE_MAG_FILTER,gl.NEAREST],[gl.TEXTURE_WRAP_S,gl.CLAMP_TO_EDGE],[gl.TEXTURE_WRAP_T,gl.CLAMP_TO_EDGE]])gl.texParameteri(gl.TEXTURE_2D,k,v);
gl.bindFramebuffer(gl.FRAMEBUFFER,fb);gl.framebufferTexture2D(gl.FRAMEBUFFER,gl.COLOR_ATTACHMENT0,gl.TEXTURE_2D,tx,0);
gl.bindRenderbuffer(gl.RENDERBUFFER,rb);gl.renderbufferStorage(gl.RENDERBUFFER,gl.DEPTH_COMPONENT16,SZ,SZ);
gl.framebufferRenderbuffer(gl.FRAMEBUFFER,gl.DEPTH_ATTACHMENT,gl.RENDERBUFFER,rb);
const temSombra=gl.checkFramebufferStatus(gl.FRAMEBUFFER)==gl.FRAMEBUFFER_COMPLETE;
gl.bindFramebuffer(gl.FRAMEBUFFER,null);

// ---------- Desenho ----------
const cam={t:.12,p:.22,d:112},TG=[-8,17,0];
const corFundo=()=>{const h=getComputedStyle(document.documentElement).getPropertyValue('--scene').trim().replace('#','');
  return[0,2,4].map(i=>parseInt(h.substr(i,2),16)/255)};
const bindM=m=>{gl.bindBuffer(gl.ARRAY_BUFFER,m.b);[[0,3,0],[1,3,12],[2,4,24],[3,2,40]].forEach(([l,n,o])=>{gl.enableVertexAttribArray(l);gl.vertexAttribPointer(l,n,gl.FLOAT,false,48,o)})};
let ultimo='';
function render(){
  const dp=Math.min(devicePixelRatio||1,2),w=Math.round(cv.clientWidth*dp),h=Math.round(cv.clientHeight*dp);
  if(!w||!h)return;
  if(cv.width!=w||cv.height!=h){cv.width=w;cv.height=h}
  juntas();for(const n of nodes)n.w=n.p?mul(n.p.w,n.f()):n.f();
  const Ld=nz([-.45,1,.6]),LS=mul(ortho(46,40,1,180),look([TG[0]+Ld[0]*90,TG[1]+Ld[1]*90,TG[2]+Ld[2]*90],TG));
  gl.enable(gl.DEPTH_TEST);gl.disable(gl.CULL_FACE);
  if(temSombra){gl.bindFramebuffer(gl.FRAMEBUFFER,fb);gl.viewport(0,0,SZ,SZ);gl.clearColor(1,1,1,1);gl.clear(16640);
    gl.useProgram(PSh);gl.uniformMatrix4fv(PSh.u.LS,false,LS);
    for(const m of meshes)if(m.A==1&&m.n!=W0){bindM(m);gl.uniformMatrix4fv(PSh.u.Mm,false,m.n.w);gl.drawArrays(gl.TRIANGLES,0,m.c)}
    gl.bindFramebuffer(gl.FRAMEBUFFER,null)}
  gl.viewport(0,0,w,h);const bg=corFundo();gl.clearColor(bg[0],bg[1],bg[2],1);gl.clear(16640);
  const e=[TG[0]+cam.d*Math.sin(cam.t)*Math.cos(cam.p),TG[1]+cam.d*Math.sin(cam.p),TG[2]+cam.d*Math.cos(cam.t)*Math.cos(cam.p)];
  const u=PM.u;gl.useProgram(PM);
  gl.uniformMatrix4fv(u.VP,false,mul(persp(R(30),w/h,1,400),look(e,TG)));gl.uniformMatrix4fv(u.LS,false,LS);
  gl.uniform3fv(u.Ld,Ld);gl.uniform3fv(u.Cam,e);gl.uniform3f(u.Sky,.56,.56,.6);gl.uniform3f(u.Gnd,.3,.27,.24);
  gl.uniform1f(u.Sh,temSombra?1:0);gl.uniform3fv(u.Bg,bg);gl.activeTexture(gl.TEXTURE0);gl.bindTexture(gl.TEXTURE_2D,tx);gl.uniform1i(u.SM,0);
  for(const pass of[0,1]){
    if(pass){gl.enable(gl.BLEND);gl.blendFunc(gl.SRC_ALPHA,gl.ONE_MINUS_SRC_ALPHA);gl.depthMask(false)}
    for(const m of meshes)if((m.A<1)==!!pass){bindM(m);gl.uniformMatrix4fv(u.Mm,false,m.n.w);gl.uniform1f(u.A,m.A);gl.uniform1f(u.Sp,m.Sp);gl.drawArrays(gl.TRIANGLES,0,m.c)}
    gl.disable(gl.BLEND);gl.depthMask(true)}
}
function loop(){requestAnimationFrame(loop);
  if(!cena.classList.contains('m3')||document.hidden)return;
  const k=[show[0].toFixed(2),show[1].toFixed(2),cam.t,cam.p,cam.d,cv.clientWidth,cv.clientHeight,document.documentElement.dataset.t].join();
  if(k!==ultimo){ultimo=k;render()}}

// ---------- Girar (arrastar) e zoom (roda do mouse ou pinça) ----------
const CAM0={...cam},pts=new Map();let dist0=0;
const lim=()=>{cam.p=Math.min(1.45,Math.max(.03,cam.p));cam.d=Math.min(160,Math.max(40,cam.d));cam.t%=2*PI};
const dist=()=>{const[a,b]=[...pts.values()];return Math.hypot(a.x-b.x,a.y-b.y)};
cv.addEventListener('pointerdown',e=>{try{cv.setPointerCapture(e.pointerId)}catch(x){}pts.set(e.pointerId,{x:e.clientX,y:e.clientY,x0:e.clientX,y0:e.clientY});if(pts.size==2)dist0=dist()});
cv.addEventListener('pointermove',e=>{const o=pts.get(e.pointerId);if(!o)return;
  if(pts.size==1){cam.t-=(e.clientX-o.x)*.008;cam.p+=(e.clientY-o.y)*.006}
  o.x=e.clientX;o.y=e.clientY;
  if(pts.size==2){const d=dist();if(dist0)cam.d*=dist0/d;dist0=d}lim()});
const solta=e=>{pts.delete(e.pointerId);dist0=pts.size==2?dist():0};
// Toque duplo (sem arrastar) volta à vista inicial
let toque=-1e9;
cv.addEventListener('pointerup',e=>{const o=pts.get(e.pointerId),tap=o&&Math.hypot(e.clientX-o.x0,e.clientY-o.y0)<8&&pts.size==1;solta(e);
  if(!tap)return;const t=performance.now();if(t-toque<320){Object.assign(cam,CAM0);toque=-1e9}else toque=t});cv.addEventListener('pointercancel',solta);
cv.addEventListener('wheel',e=>{e.preventDefault();cam.d*=Math.exp(e.deltaY*.001);lim()},{passive:false});
cv.addEventListener('dblclick',()=>Object.assign(cam,CAM0));

// ---------- Alternância 3D / 2D ----------
const modo=m=>{cena.classList.toggle('m3',m==3);md.querySelectorAll('button').forEach(b=>b.classList.toggle('on',+b.dataset.m==m));try{localStorage.v=m}catch(e){}ultimo=''};
md.onclick=e=>{const b=e.target.closest('button');if(b)modo(+b.dataset.m)};
cv.addEventListener('webglcontextlost',()=>{modo(2);md.hidden=true});
md.hidden=false;let v=3;try{if(localStorage.v=='2')v=2}catch(e){}modo(v);loop();
}catch(err){console.warn('3D indisponível:',err);cena.classList.remove('m3');md.hidden=true}
})();
</script>
<!--/3D-->
</body>
</html>
)rawliteral";

// ---------- Rotas ----------
String montarStatus(uint32_t desde, bool comLog) {
  String s = "{\"c\":[";
  for (int i = 0; i < NUM_CIRCUITOS; i++) {
    if (i) s += ",";
    s += "{\"d\":" + String(direcao[i]) + ",\"p\":" + String(pos[i], 1) +
         ",\"fa\":" + String(noFimSubir(i) ? 1 : 0) + ",\"fr\":" + String(noFimDescer(i) ? 1 : 0) +
         ",\"t\":" + String(alvo[i] >= 0 ? 1 : 0) + "}";
  }
  s += "],\"id\":" + String(logId);
  if (comLog) {
    if (desde > logId || logId - desde > LOG_N) desde = (logId > LOG_N) ? logId - LOG_N : 0;
    s += ",\"log\":[";
    for (uint32_t id = desde + 1; id <= logId; id++) {
      Log& l = logb[id % LOG_N];
      char t[16];
      snprintf(t, sizeof(t), "%02lu:%02lu.%03lu", (unsigned long)(l.ms / 60000),
               (unsigned long)((l.ms / 1000) % 60), (unsigned long)(l.ms % 1000));
      if (id > desde + 1) s += ",";
      s += "{\"i\":" + String(id) + ",\"t\":\"" + t + "\",\"k\":" + String(l.k) +
           ",\"ip\":\"" + l.ip + "\",\"m\":\"" + l.m + "\"}";
    }
    s += "]";
  }
  return s + "}";
}

void enviar() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", montarStatus(0, false));
}
void rotaRaiz()   { server.send_P(200, "text/html; charset=utf-8", PAGINA); logReq(200); }
void rotaStatus() {
  ultimoSinal = millis(); conexaoPerdida = false;
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", montarStatus(server.arg("l").toInt(), true));
}
void rotaCmd() {
  ultimoSinal = millis(); conexaoPerdida = false;
  int c = server.arg("c").toInt(); String a = server.arg("a");
  if (c >= 0 && c < NUM_CIRCUITOS) {
    alvo[c] = -1;
    if (a == "F") mover(c, 1); else if (a == "R") mover(c, -1); else parar(c);
  }
  logReq(200); enviar();
}
void rotaParar() { ultimoSinal = millis(); pararTudo(); logReq(200); enviar(); }
void rotaCentralizar() {
  ultimoSinal = millis();
  for (int i = 0; i < NUM_CIRCUITOS; i++) alvo[i] = 50;
  logReq(200); enviar();
}

// ---------- Setup / Loop ----------
void setup() {
  Serial.begin(115200);
  for (int i = 0; i < NUM_CIRCUITOS; i++) {
    pinMode(circ[i].in1, OUTPUT); pinMode(circ[i].in2, OUTPUT); pinMode(circ[i].en, OUTPUT);
    pinMode(circ[i].fimSubir, INPUT_PULLUP); pinMode(circ[i].fimDescer, INPUT_PULLUP);
    parar(i);
  }
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);
  Serial.print("Wi-Fi: "); Serial.println(AP_SSID);
  Serial.print("Acesse: http://"); Serial.println(WiFi.softAPIP());

  server.on("/", rotaRaiz);
  server.on("/status", rotaStatus);
  server.on("/cmd", rotaCmd);
  server.on("/parar", rotaParar);
  server.on("/centralizar", rotaCentralizar);
  server.on("/favicon.ico", []() { server.send(204); });
  server.onNotFound([]() { server.send(404, "text/plain", "404"); logReq(404); });
  server.begin();
  ultimoSinal = millis();
  addLog(0, "", "EVT sistema iniciado");
}

void loop() {
  server.handleClient();
  unsigned long t = millis();
  char buf[64];

  for (int i = 0; i < NUM_CIRCUITOS; i++) {
    float dt = t - tCalc[i]; tCalc[i] = t;
    if (direcao[i]) pos[i] = constrain(pos[i] + direcao[i] * 100.0 * dt / TEMPO_CURSO_MS[i], 0, 100);
    if (noFimSubir(i)  && direcao[i] >= 0) pos[i] = 100;
    if (noFimDescer(i) && direcao[i] <= 0) pos[i] = 0;

    if ((direcao[i] > 0 && noFimSubir(i)) || (direcao[i] < 0 && noFimDescer(i))) {
      parar(i); alvo[i] = -1;
      snprintf(buf, sizeof(buf), "EVT %s: fim de curso", circ[i].nome); addLog(0, "", buf);
    }
    if (direcao[i] && t - inicioMov[i] > TEMPO_MAX_MOV_MS) {
      parar(i); alvo[i] = -1;
      snprintf(buf, sizeof(buf), "EVT %s: tempo maximo", circ[i].nome); addLog(0, "", buf);
    }
    if (alvo[i] >= 0) {
      float e = alvo[i] - pos[i];
      if (fabs(e) < 1.5) { parar(i); alvo[i] = -1; addLog(0, "", "EVT centralizado"); }
      else { int dir = e > 0 ? 1 : -1; if (direcao[i] != dir) mover(i, dir); }
    }
  }

  if (!conexaoPerdida && (t - ultimoSinal > TIMEOUT_CONEXAO_MS)) {
    pararTudo(); conexaoPerdida = true;
    addLog(0, "", "EVT conexao perdida: tudo parado");
  }
}