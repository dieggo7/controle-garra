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

  SEGURANÇA: cada motor só continua ligado enquanto a página renovar o comando
  (a cada 200 ms). Sem renovação por TIMEOUT_COMANDO_MS, o ESP32 para o motor
  sozinho. Sem nenhum sinal da página por TIMEOUT_CONEXAO_MS, para tudo.
*/

#include <WiFi.h>
#include <WebServer.h>

// ================== CONFIGURAÇÕES ==================
const char* AP_SSID = "Garra grupo 8";
const char* AP_PASS = "garra1234";                 // mínimo 8 caracteres

const unsigned long TIMEOUT_CONEXAO_MS = 1500;     // sem sinal da página = para tudo
const unsigned long TIMEOUT_COMANDO_MS = 700;      // motor ligado sem renovar o comando = para
                                                   // (a página renova a cada 200 ms enquanto move)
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
unsigned long ultimoCmd[NUM_CIRCUITOS] = {0};  // último comando (ou renovação) que autoriza o movimento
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
  if (direcao[i] != dir) inicioMov[i] = millis();  // renovar não zera o tempo máximo
  direcao[i] = dir; aplicar(i);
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
  --tx:#eef0f2;--mu:#c6cdd4;--track:#343a41;--focus:#ffb3a8;
  --coral:#ff6b57;--stop:#ff6b57;--stop-press:#e0503d;--stop-tx:#1c0b08;
  --a1:#f2b84b;--a1-ink:#1f1704;--a2:#5ec4d8;--a2-ink:#061a1f;
  --ok:#5fcf8a;--warn:#ffb35c;
  --scene:#202429;--part:#2a2f35;--edge:#8d969f;--hose:#4a5159;
  --glass:#e9f3fa1a;--water:#4aa3e08c;--rubber:#15181b;--brick:#5d4840;
  --card:#e9ecef;--card-tx:#1b1e22;
  --garra-papel:#c99d6a;--garra-contorno:#5e3f22;--garra-pino:#e0b84e;--garra-furo:#2e2112;
  --term:#0e1012;--term-tx:#cfd5da;--term-mu:#a7b0b8;--term-cmd:#f2c86b;
  --term-stop:#ff8a7a;--term-404:#f0a463;--term-evt:#7fd3a0;--term-acc:#a9c6d6;
}
[data-t=l]{
  color-scheme:light;
  --bg:#e8ebee;--s1:#ffffff;--s2:#f0f2f4;--s3:#e2e6ea;--line:#dde1e5;
  --tx:#15181b;--mu:#3d464e;--track:#dbe0e4;--focus:#c93a27;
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
.volt{font-size:.8rem;font-weight:700;letter-spacing:.05em;padding:4px 8px;border-radius:6px;background:var(--s2);color:var(--mu)}
.sub{margin:3px 0 0;color:var(--mu);font-size:.98rem}
.tools{display:flex;flex-wrap:wrap;align-items:center;gap:8px}
.st{display:inline-flex;align-items:center;gap:8px;min-height:46px;padding:0 14px;border-radius:10px;
  background:var(--s2);font-size:.95rem;font-weight:650;color:var(--mu);white-space:nowrap}
.st b{color:var(--tx);font-weight:700;font-variant-numeric:tabular-nums}
.dot{width:10px;height:10px;border-radius:50%;background:var(--coral);flex:none}
.ok .dot{background:var(--ok)}
.st.bad{background:var(--coral);color:var(--stop-tx)}.st.bad .dot{background:currentColor}
.btn{display:inline-flex;align-items:center;gap:8px;min-height:46px;padding:0 16px;border-radius:10px;
  background:var(--s3);font-weight:700;font-size:.9rem;white-space:nowrap;transition:background-color .1s}
.btn:active{background:var(--line)}

/* Grade principal */
.grid{display:grid;grid-template-columns:minmax(0,1.18fr) minmax(0,1fr);gap:16px;align-items:start}
.pn{background:var(--s1);border-radius:14px;padding:18px 20px 20px}
.hd{display:flex;align-items:center;justify-content:space-between;gap:12px;margin-bottom:14px}
h2{margin:0;font-size:1.12rem;font-weight:750;letter-spacing:.005em}
.hd p{margin:2px 0 0;color:var(--mu);font-size:.95rem}
.est{display:inline-flex;align-items:center;gap:8px;min-height:36px;padding:0 12px;border-radius:8px;
  background:var(--s2);color:var(--mu);font-size:.9rem;font-weight:700;letter-spacing:.03em;white-space:nowrap;
  transition:background-color .15s,color .15s}
.est::before{content:"";width:8px;height:8px;border-radius:50%;background:currentColor}
.est[data-s="0"]{background:var(--a1);color:var(--a1-ink)}
.est[data-s="1"]{background:var(--a2);color:var(--a2-ink)}
.est[data-s="c"],.est[data-s="x"]{background:var(--coral);color:var(--stop-tx)}

/* Cena */
.cena{position:relative;background:var(--scene);border-radius:10px;overflow:hidden}
.cena svg{display:block;width:100%;height:auto;max-height:62vh}
/* Base e garra (manual), nota da estimativa, aviso de conexão */
.manual{display:flex;flex-wrap:wrap;align-items:baseline;gap:4px 12px;margin-top:12px;padding:11px 14px;border-radius:10px;background:var(--s2);font-size:.95rem}
.manual b{font-weight:750}
.manual span{color:var(--mu)}
.nota{margin:10px 2px 0;font-size:.9rem;line-height:1.45;color:var(--mu)}
.nota b{color:var(--tx)}
.alerta{position:fixed;top:10px;left:50%;transform:translateX(-50%);z-index:30;max-width:calc(100% - 20px);
  padding:12px 18px;border-radius:10px;background:var(--coral);color:var(--stop-tx);font-size:1rem;font-weight:600;
  box-shadow:0 6px 24px #0007;text-align:center}
.alerta[hidden]{display:none}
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
.bx .nm{font-size:.95rem;font-weight:700}
.bx .nm span{display:block;color:var(--mu);font-weight:600;font-size:.9rem}
.pcw{text-align:right;line-height:1.1}
.pcw small{display:block;font-size:.78rem;font-weight:700;color:var(--mu);letter-spacing:.04em}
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
.mot{font-size:.9rem;color:var(--mu);white-space:nowrap}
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
kbd{display:none;position:absolute;top:8px;right:10px;min-width:26px;padding:2px 7px;border-radius:6px;background:var(--s3);color:var(--mu);font:700 .85rem/1.4 system-ui,sans-serif;letter-spacing:0;text-transform:none}
.tecl kbd{display:block}
.mv.on kbd,.pa kbd{background:#0000001f;color:inherit}
.av{min-height:1.35em;margin-top:8px;font-size:.92rem;font-weight:700;color:var(--warn)}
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
.sw-row strong{display:block;font-size:1rem}
.sw-row span{display:block;font-size:.92rem;color:var(--mu)}

/* Terminal */
.term{margin-top:16px;padding:14px 16px 16px}
.term summary{display:flex;align-items:center;justify-content:space-between;gap:12px;min-height:44px;cursor:pointer;list-style:none}
.term summary::-webkit-details-marker{display:none}
.term h2{font-size:1rem}
.tsum{display:inline-flex;align-items:center;gap:6px;min-height:40px;padding:0 14px;border-radius:8px;background:var(--s2);font-weight:700;font-size:.92rem;color:var(--mu)}
.tsum::after{content:"";width:7px;height:7px;border:solid currentColor;border-width:0 2px 2px 0;transform:rotate(45deg) translateY(-2px)}
.term[open] .tsum::after{transform:rotate(-135deg) translateY(-2px)}
.tbar{display:flex;justify-content:flex-end;margin:8px 0 10px}
.lnk{min-height:40px;padding:0 14px;border-radius:8px;background:var(--s2);font-weight:700;font-size:.92rem;color:var(--mu)}
.lnk:active{background:var(--s3)}
#T{height:150px;overflow:auto;background:var(--term);color:var(--term-tx);border-radius:8px;padding:12px 14px;
  font:.86rem/1.6 ui-monospace,"SF Mono",Consolas,monospace;user-select:text;-webkit-user-select:text;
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
.seg3 button{min-height:34px;min-width:46px;padding:0 10px;border-radius:6px;font-weight:800;font-size:.88rem;color:var(--mu);background:transparent}
.seg3 button.on{background:var(--s3);color:var(--tx)}
#c3d{display:none;width:100%;aspect-ratio:600/432;max-height:62vh;touch-action:none;cursor:grab}
.cena.m3 #c3d{display:block}.cena.m3 svg{display:none}
@media(max-width:900px){#c3d{max-height:46vh}}
@media(max-width:560px){.hd{flex-wrap:wrap}.cena.m3 .dica3d{display:none!important}}
.dica3d{display:none;position:absolute;right:10px;top:10px;padding:5px 10px;border-radius:6px;background:var(--card);color:var(--card-tx);font-size:.82rem;font-weight:600;pointer-events:none;opacity:.9}
.cena.m3 .dica3d{display:block}
/*/3D*/
@media(max-width:900px){.grid{grid-template-columns:1fr}.cena svg{max-height:46vh}}
@media(max-width:560px){body{padding:10px}.pn{padding:14px}.top{padding:12px}
  h1{font-size:1.15rem}.bars{grid-template-columns:1fr}.bt{gap:10px}.mv{min-height:100px}
  .tools{width:100%}}
@media(orientation:landscape) and (max-height:640px){body{padding:10px}.top{margin-bottom:10px}
  .grid{gap:10px}.pn{padding:14px}.cena svg{max-height:50vh}.mv{min-height:88px}.arm{padding:10px 0}}
@media(orientation:landscape) and (min-width:700px) and (max-height:900px){
  body{padding:10px}.top{padding:8px 12px;margin-bottom:10px}.logo{width:42px;height:42px}
  .grid{grid-template-columns:minmax(0,1.12fr) minmax(0,1fr);gap:10px}
  .pn{padding:12px 14px 14px}.hd{margin-bottom:8px}.arm{padding:8px 0}.bt{margin-top:8px;gap:10px}
  .mv{min-height:min(84px,12vh)}.av{margin-top:4px}.pa{min-height:min(64px,10vh)}.sw-row{margin-top:10px;padding:8px 12px}
  #c3d,.cena svg{max-height:52vh}}
@media(prefers-reduced-motion:reduce){*{transition:none!important}}
</style>
</head>
<body>
<div class="alerta" id="alerta" role="alert" hidden><b>Sem resposta do ESP32</b> <span id="alertat"></span> • Os motores param sozinhos. Confira o Wi-Fi do tablet.</div>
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
    <span class="st" id="wf"><i class="dot"></i><span id="wft">Wi-Fi: conectando...</span></span>
    <button class="btn" id="cent" title="Leva os dois braços a 50% da posição estimada"><svg class="ico" viewBox="0 0 24 24"><circle cx="12" cy="12" r="7"/><path d="M12 2v5M12 17v5M2 12h5M17 12h5"/></svg>Centralizar</button>
    <button class="btn" id="tema"><svg class="ico" viewBox="0 0 24 24"><circle cx="12" cy="12" r="8"/><path d="M12 4a8 8 0 0 0 0 16z" fill="currentColor"/></svg><span id="temat">Tema claro</span></button>
  </div>
</header>

<div class="grid">
  <section class="pn">
    <div class="hd"><h2>Vista lateral • Braços</h2><div class="hdr"><div class="seg3" id="modo" hidden><button data-m="3">3D</button><button data-m="2">2D</button></div><span class="est" id="est" data-s="r">Sistema em repouso</span></div></div>
    <div class="cena">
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
    <div class="manual"><b>Base e garra: controle manual</b><span>Base giratória e garra frontal usam 2 seringas manuais, acionadas à mão.</span></div>
    <div class="bars">
      <div class="bx c0"><div class="row"><div class="nm">Seringa 1<span>Braço auxiliar</span></div><div class="pcw"><b class="pc" id="pc0">50%</b><small>estimado</small></div></div><div class="tr"><i id="pb0"></i></div></div>
      <div class="bx c1"><div class="row"><div class="nm">Seringa 2<span>Braço com garra</span></div><div class="pcw"><b class="pc" id="pc1">50%</b><small>estimado</small></div></div><div class="tr"><i id="pb1"></i></div></div>
    </div>
    <p class="nota">Não há sensor de posição: a porcentagem é estimada pelo tempo de motor, começa em 50% quando a placa liga e é corrigida ao tocar um fim de curso. <b>Centralizar</b> leva cada braço a 50% dessa estimativa.</p>
  </section>

  <div>
    <section class="pn">
      <div class="hd" style="margin-bottom:0"><div><h2>Controle dos braços</h2><p>2 seringas motorizadas (ponte H L298N)</p></div></div>
      <div id="ctl"></div>
      <button class="pa" id="pt"><svg class="ico" viewBox="0 0 24 24"><rect x="5" y="5" width="14" height="14" rx="2"/></svg>Parar tudo<kbd>Espaço</kbd></button>
      <label class="sw-row"><input type="checkbox" id="seg" checked><div><strong>Modo segurar</strong><span id="segd">Ligado: soltou o botão, o braço para.</span></div></label>
    </section>
    <details class="pn term" id="termbox">
      <summary><h2>Terminal HTTP (ESP32)</h2><span class="tsum">Mostrar</span></summary>
      <div class="tbar"><button class="lnk" id="lim">Limpar</button></div>
      <div id="T"></div>
    </details>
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

// ===== Comunicação com o ESP32 =====
// Segurança: o ESP32 só mantém um motor ligado se o comando for renovado (ele para sozinho
// após 700 ms sem renovação). Esta página renova a cada RENOVA_MS enquanto o movimento está ativo,
// com o modo segurar ligado ou desligado. Qualquer falha (aba sem foco, toque cancelado,
// conexão perdida) para a renovação e o ESP32 para o motor.
const RENOVA_MS=200,ESPERA_MS=1200,SEM_RESPOSTA_MS=1500,T0=Date.now();
let ultOk=0,movD=[0,0],centr=null,ger=0;const ativo=[null,null];  // ger: cada comando novo invalida tentativas antigas
const pausa=ms=>new Promise(r=>setTimeout(r,ms));
// Faz um pedido com tempo-limite. Só conta como resposta da placa um JSON com o estado dos braços.
async function pedir(u,{tent=1,vale=()=>true,keep=false}={}){
  for(let k=0;k<tent&&vale();k++){
    const ac=new AbortController(),to=setTimeout(()=>ac.abort(),ESPERA_MS);
    try{const d=await(await fetch(u,{cache:'no-store',signal:ac.signal,keepalive:keep})).json();
      if(!d||!Array.isArray(d.c))throw 0;
      ultOk=Date.now();verCon();onSt(d);return d}
    catch(e){if(k<tent-1)await pausa(120)}
    finally{clearTimeout(to)}}
  return null}
const sentido=a=>a=='F'?1:-1;
function mover(i,a){const m={a,ok:false,ocup:true};ativo[i]=m;ger++;
  pedir(`/cmd?c=${i}&a=${a}`,{tent:3,vale:()=>ativo[i]===m}).then(d=>{if(ativo[i]!==m)return;m.ocup=false;
    if(d&&d.c[i].d==sentido(a))m.ok=true;else ativo[i]=null})}
function soltar(i){ativo[i]=null;const g=++ger;pedir(`/cmd?c=${i}&a=S`,{tent:3,vale:()=>g===ger})}
function pararTudo(keep){ativo[0]=ativo[1]=null;centr=null;for(const k in presas)delete presas[k];
  document.querySelectorAll('.mv.on').forEach(b=>b.classList.remove('on'));
  pedir('/parar',{tent:4,keep})}
function centralizar(){const c={ok:false,ocup:true};centr=c;ger++;
  pedir('/centralizar',{tent:3,vale:()=>centr===c}).then(d=>{if(centr!==c)return;c.ocup=false;
    if(d&&d.c.some(s=>s.t))c.ok=true;else centr=null})}
// Renovação periódica: um pedido por vez para cada braço em movimento (e para a centralização)
setInterval(()=>{if(!online)return;
  ativo.forEach((m,i)=>{if(!m||!m.ok||m.ocup)return;m.ocup=true;
    pedir(`/cmd?c=${i}&a=${m.a}&r=1`).then(d=>{m.ocup=false;if(ativo[i]===m&&d&&d.c[i].d!=sentido(m.a))ativo[i]=null})});
  const c=centr;if(c&&c.ok&&!c.ocup){c.ocup=true;
    pedir('/centralizar?r=1').then(d=>{c.ocup=false;if(centr===c&&d&&!d.c.some(s=>s.t))centr=null})}
},RENOVA_MS);

document.querySelectorAll('.mv').forEach(b=>{const i=+b.dataset.i,a=b.dataset.a;
  b.onpointerdown=e=>{e.preventDefault();try{b.setPointerCapture(e.pointerId)}catch(x){}b.classList.add('on');mover(i,a)};
  b.onpointerup=()=>{if($('seg').checked&&(!ativo[i]||ativo[i].a==a))soltar(i)};
  b.onpointercancel=()=>soltar(i);   // toque cancelado pelo sistema: para sempre, em qualquer modo
  b.oncontextmenu=e=>e.preventDefault()});
// "Parar tudo": toque/clique, teclado (Enter) e Espaço. Funciona mesmo sem conexão (tenta de novo).
$('pt').onpointerdown=()=>pararTudo();
$('pt').onclick=e=>{if(e.detail===0)pararTudo()};
$('cent').onclick=centralizar;
// Aba perdeu o foco, ficou oculta, foi fechada, rede caiu ou controle desconectado: para tudo
addEventListener('blur',()=>pararTudo());
document.addEventListener('visibilitychange',()=>{if(document.hidden)pararTudo(true)});
addEventListener('pagehide',()=>pararTudo(true));
addEventListener('offline',()=>pararTudo());
addEventListener('gamepaddisconnected',()=>pararTudo());
// Atalhos de teclado: W/S = braço auxiliar, setas cima/baixo = braço com a garra, Espaço = parar tudo
const TECLAS={KeyW:[0,'F'],KeyS:[0,'R'],ArrowUp:[1,'F'],ArrowDown:[1,'R']},presas={};
const botao=(i,a)=>document.querySelector(`.mv[data-i="${i}"][data-a="${a}"]`);
addEventListener('keydown',e=>{
  if(e.ctrlKey||e.altKey||e.metaKey)return;
  document.body.classList.add('tecl');
  if(e.code=='Space'){e.preventDefault();if(!e.repeat)pararTudo();return}
  const t=TECLAS[e.code];if(!t)return;e.preventDefault();
  if(e.repeat||presas[e.code])return;presas[e.code]=1;
  botao(...t).classList.add('on');mover(...t)});
addEventListener('keyup',e=>{const t=TECLAS[e.code];if(!t||!presas[e.code])return;e.preventDefault();delete presas[e.code];
  if(!$('seg').checked)return;
  botao(...t).classList.remove('on');
  const outra=Object.keys(presas).find(k=>TECLAS[k][0]==t[0]);
  if(outra)mover(t[0],TECLAS[outra][1]);else soltar(t[0])});
// Trocar o modo com algo em movimento poderia deixar um braço andando sem ninguém segurar: para tudo.
$('seg').onchange=()=>{pararTudo();$('segd').textContent=$('seg').checked?'Ligado: soltou o botão, o braço para.':'Desligado: um toque move até você apertar Parar tudo.'};
function tema(l){document.documentElement.dataset.t=l?'l':'d';$('temat').textContent=l?'Tema escuro':'Tema claro';try{localStorage.t=l?'l':'d'}catch(e){}}
try{if(localStorage.t=='l')tema(true)}catch(e){}
$('tema').onclick=()=>tema(document.documentElement.dataset.t!='l');
$('lim').onclick=()=>T.innerHTML='';
$('termbox').ontoggle=()=>{const o=$('termbox').open;$('termbox').querySelector('.tsum').textContent=o?'Ocultar':'Mostrar';if(o)T.scrollTop=T.scrollHeight};
$('ipv').textContent=location.hostname||'192.168.4.1';

function add(t,c){const d=document.createElement('div');d.className=c;d.textContent=t;T.appendChild(d);while(T.children.length>150)T.firstChild.remove();T.scrollTop=T.scrollHeight}
function linha(l){const c=l.k==0?'e':l.m.includes('/parar')?'r':l.k==404?'o':l.m.includes('/cmd')?'y':l.m.includes('/centr')?'p':'g';
  add(`[${l.t}] ${l.m}`+(l.k?`  ${l.k}  ${l.ip}`:''),c)}
add('> Pronto: 2 braços motorizados ('+$('ipv').textContent+')','p');

function onSt(d){
  d.c.forEach((s,i)=>{alvoP[i]=s.p;$('pc'+i).textContent=Math.round(s.p)+'%';$('pb'+i).style.width=s.p+'%';
    $('av'+i).textContent=s.fa?'No limite de cima: só pode descer.':s.fr?'No limite de baixo: só pode subir.':''});
  movD=d.c.map(s=>s.d);
  document.querySelectorAll('.mv').forEach(b=>b.classList.toggle('on',d.c[b.dataset.i].d==(b.dataset.a=='F'?1:-1)));
  const mv=d.c.map((s,i)=>s.d?i:-1).filter(i=>i>=0),cz=d.c.some(s=>s.t),e=$('est');
  if(cz){e.textContent='Centralizando...';e.dataset.s='c'}
  else if(mv.length>1){e.textContent='Os dois braços em movimento';e.dataset.s='c'}
  else if(mv.length){const m=mv[0];e.textContent=`${NOMES[m]} ${d.c[m].d>0?'subindo':'descendo'}`;e.dataset.s=m}
  else{e.textContent='Sistema em repouso';e.dataset.s='r'}
  // Só o /status traz o log: as respostas de comando não podem avançar ultId, senão linhas do log se perdem
  if(d.log){d.log.forEach(linha);if(d.id!==undefined)ultId=d.id}}
// Indicador de Wi-Fi: "Ativo" só enquanto a placa responde de verdade (última resposta há menos de 1,5 s)
function verCon(){
  if(!ultOk&&Date.now()-T0<SEM_RESPOSTA_MS)return;
  const o=Date.now()-ultOk<SEM_RESPOSTA_MS;
  if(!o)$('alertat').textContent=ultOk?`há ${Math.round((Date.now()-ultOk)/1000)} s`:'desde que a página abriu';
  if(o===online)return;online=o;
  $('ip').classList.toggle('ok',o);$('wf').classList.toggle('ok',o);$('wf').classList.toggle('bad',!o);
  $('wft').textContent='Wi-Fi: '+(o?'Ativo':'Sem resposta');$('alerta').hidden=o;
  if(!o){ativo[0]=ativo[1]=null;centr=null;movD=[0,0];
    document.querySelectorAll('.mv.on').forEach(b=>b.classList.remove('on'));
    const e=$('est');e.textContent='Sem conexão';e.dataset.s='x'}
  add(o?'> Conectado: o ESP32 respondeu':'> [sem resposta do ESP32: os motores param sozinhos]',o?'p':'o')}
setInterval(verCon,250);
async function poll(){await pedir('/status?l='+ultId);setTimeout(poll,400)}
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

// ---------- Cores (rgb + padrão: 0 liso, 1 ondulado, 3 graduação da seringa, 4 tampo de madeira) ----------
const K=[.78,.61,.43,0],K2=[.75,.58,.4,0],KE=[.52,.38,.25,1],BX=[.71,.55,.38,0],
  TAB=[.88,.77,.61,4],TABE=[.77,.65,.49,0],GOLD=[.86,.66,.26,0],DARK=[.14,.11,.08,0],
  GLASS=[.9,.95,.99,3],WATER=[.42,.68,.93,0],RUB=[.12,.13,.14,0],BICO=[.9,.93,.96,0],MOTOR=[.3,.32,.35,0],ACO=[.72,.74,.77,0];
// Cores de identificação: amarelo = braço 1 (auxiliar), azul = braço 2 (com a garra)
const COR3=[[.96,.73,.28],[.33,.76,.86]],AC=COR3.map(c=>[...c,0]),HC=COR3.map(c=>[.86*.72+c[0]*.28,.92*.72+c[1]*.28,.97*.72+c[2]*.28,0]);
const dbl=(S,zc,t,cf,ce)=>{for(const s of[1,-1])ext(S,s*zc-t/2,s*zc+t/2,cf,ce)};
const disco=(r,h)=>lathe([[0,0],[r,0],[r,h],[0,h]],26,[K,KE,K]);
const pilha=(z,n)=>{for(const s of[1,-1])for(let k=0;k<n;k++)at(mul(Tm(0,0,s>0?z+k*.3:-z-(k+1)*.3),Rx(PI/2)),()=>disco(1.9,.28))};
const pino=z=>{at(mul(Tm(0,0,-z-.1),Rx(PI/2)),()=>lathe([[0,0],[.3,0],[.3,2*z+.2],[0,2*z+.2]],12,GOLD));
  for(const s of[1,-1])at(mul(Tm(0,0,s*(z+.1)),Rx(s*PI/2)),()=>{
    lathe([[0,0],[.8,0],[.78,.1],[.62,.2],[.35,.27],[.15,.29]],20,GOLD);lathe([[.15,.29],[.15,.2],[0,.2]],10,DARK)})};

// ---------- Cena: hierarquia base > segmento 1 > segmento 2 > segmento 3 > garra ----------
// Juntas motorizadas: ombro = Motor A (braço auxiliar); topo = Motor B (braço com a garra).
// Faixas limitadas para as peças não se atravessarem nem tocarem a mesa.
const Z2=3.4;   // a seringa 2 fica por fora das placas, presa por pinos longos
const J={a:0,b:0},juntas=(p0,p1)=>{J.a=R(127-.42*p0);J.b=R(92-.62*p1)};
const nodes=[],meshes=[];
const node=(p,f)=>{const n={p,f,w:I()};nodes.push(n);return n};
const nos=()=>{for(const n of nodes)n.w=n.p?mul(n.p.w,n.f()):n.f()};
// Caixa (8 cantos) de cada malha: usada para enquadrar a câmera sem cortar nada
const caixa=G=>{const a=[1e9,1e9,1e9],b=[-1e9,-1e9,-1e9];for(let i=0;i<G.length;i+=12)for(let j=0;j<3;j++){a[j]=Math.min(a[j],G[i+j]);b[j]=Math.max(b[j],G[i+j])}
  const o=[];for(let k=0;k<8;k++)o.push([k&1?b[0]:a[0],k&2?b[1]:a[1],k&4?b[2]:a[2]]);return o};
// g: grupo destacado quando o braço se move (0 = braço 1, 1 = braço 2, -1 = nenhum)
const mesh=(n,f,Sp=0,A=1,g=-1)=>{G=[];BM=I();f();const b=gl.createBuffer();gl.bindBuffer(gl.ARRAY_BUFFER,b);
  gl.bufferData(gl.ARRAY_BUFFER,new Float32Array(G),gl.STATIC_DRAW);const m={n,b,c:G.length/12,Sp,A,g,bx:caixa(G)};meshes.push(m);return m};
const W0=node(null,I);
// Mesa de madeira clara (tampo em y = 0)
const MESA=mesh(W0,()=>at(mul(Tm(8,-3,-4),Rx(-PI/2)),()=>ext(rr(150,64,1.5),0,3,TAB,TABE)));
const BS=node(W0,()=>Tm(12,0,0));
mesh(BS,()=>{at(Rx(-PI/2),()=>ext(rr(13,13,1.6),0,4,BX,BX));at(Tm(0,4,0),()=>dbl(tomb(6,12),2.4,.4,K,KE));
  dbl(rr(2.6,2.6,.8,5.5,5.1),1.35,.35,K,KE)});                       // suporte da seringa 1
mesh(BS,()=>at(Tm(5.5,5.2,0),()=>pino(1.7)),40);
const S1=node(BS,()=>mul(Tm(0,16,0),Rz(J.a)));
mesh(S1,()=>{dbl(stad(8,1.5),1.55,.4,K,KE);at(Rz(-PI/2),()=>dbl(stad(5,1.3),1.55,.4,K,KE))},0,1,0);   // + orelha da seringa 1
mesh(S1,()=>{pino(2.6);at(Tm(0,-5,0),()=>pino(1.95))},40);
const S2=node(S1,()=>mul(Tm(8,0,0),Rz(R(57))));
mesh(S2,()=>{dbl(stad(20,1.6),2,.4,K2,KE);ext(rr(2.4,2.4,.7,6,1.7),2.2,2.6,K,KE)},0,1,0);           // + suporte da seringa 2
mesh(S2,()=>{pino(2.2);at(Tm(6,1.9,Z2/2),()=>pino(Z2/2+.5))},40);
const S3=node(S2,()=>mul(Tm(20,0,0),Rz(J.b))),OR3=[-3.5,2];
mesh(S3,()=>{dbl(stad(12,1.4),1.1,.4,K,KE);at(Rz(Math.atan2(OR3[1],OR3[0])),()=>dbl(stad(Math.hypot(...OR3),1.2),1.1,.4,K,KE));pilha(2.2,3)},0,1,1);
mesh(S3,()=>{pino(3.1);at(Tm(OR3[0],OR3[1],Z2/2),()=>pino(Z2/2+.5))},40);
const S4=node(S3,()=>mul(Tm(12,0,0),Rz(R(90))));
mesh(S4,()=>{dbl(rr(5.2,2.4,1.1,0,-.6),.75,.3,K2,KE);pilha(1.3,3)},0,1,1);mesh(S4,()=>pino(2.2),40);
for(const s of[-1,1]){const Jn=node(S4,()=>mul(Tm(1.3*s,-1,0),Rz(R(12*s))));
  mesh(Jn,()=>dbl(jaw(-s),.25,.3,K,KE),0,1,1);mesh(Jn,()=>pino(.9),40)}

// ---------- Seringas: 2 no braço (movem as juntas) + 2 motorizadas na mesa, ligadas por mangueiras ----------
const tp=(m,p)=>[0,1,2].map(i=>m[i]*p[0]+m[4+i]*p[1]+m[8+i]*p[2]+m[12+i]);
const Sc=(x,y,z)=>{const m=I();m[0]=x;m[5]=y;m[10]=z;return m};
const soma=(a,b,k=1)=>a.map((v,i)=>v+b[i]*k);
// Pontos de fixação [ponta do corpo, ponta da haste]. Seringa 1: orelha do ombro > suporte na base.
// Seringa 2: suporte em cima do segmento 2 > orelha atrás da junta do segmento 3.
const PONTAS=[[()=>tp(S1.w,[0,-5,0]),()=>tp(BS.w,[5.5,5.2,0])],[()=>tp(S2.w,[6,1.9,Z2]),()=>tp(S3.w,[OR3[0],OR3[1],Z2])]];
const FX=PONTAS.map(()=>[1e9,-1e9]);   // comprimento mínimo e máximo de cada seringa do braço
for(let p=0;p<=100;p+=5){juntas(p,p);nos();PONTAS.forEach(([a,b],k)=>{const L=Math.hypot(...sub(b(),a()));FX[k][0]=Math.min(FX[k][0],L);FX[k][1]=Math.max(FX[k][1],L)})}
// Corpo transparente com graduação, bico, anel e aba na cor do braço; água, borracha e haste se movem.
// s.r = posição da borracha no corpo; s.ph = posição da ponta da haste (eixo +y local).
function corpo(F,s,k,rt){const Lb=s.Lb,ac=AC[k];
  mesh(F,()=>lathe([[0,0],[.3,0],[.2,-1],[0,-1]],14,BICO),30);
  mesh(F,()=>{lathe([[0,Lb],[1.55,Lb],[1.55,Lb+.3],[0,Lb+.3]],24,ac);lathe([[1,.8],[1,1.5]],24,ac)},20);
  const Rb=node(null,()=>mul(F.w,Tm(0,s.r,0)));mesh(Rb,()=>lathe([[0,0],[.86,0],[.86,.7],[0,.7]],20,RUB),10);
  const Rd=node(null,()=>mul(F.w,mul(Tm(0,s.r+.7,0),Sc(1,Math.max(.05,s.ph-s.r-.7),1))));mesh(Rd,()=>lathe([[.3,0],[.3,1]],12,ac),20);
  const Th=node(null,()=>mul(F.w,Tm(0,s.ph,0)));mesh(Th,()=>lathe([[0,-.3],[rt,-.3],[rt,.3],[0,.3]],20,ac),20);
  const Wn=node(null,()=>mul(F.w,Sc(1,Math.max(.05,s.r),1)));mesh(Wn,()=>lathe([[0,0],[.84,0],[.84,1],[0,1]],20,WATER),0,.55);
  mesh(F,()=>lathe([[0,0],[.95,0],[.95,Lb],[0,Lb]],24,GLASS),60,.26)}
const SER=PONTAS.map(([fa,fb],k)=>{const[mn,mx]=FX[k],Lb=+(mx-mn+3.4).toFixed(2),Lr=mx-(Lb-.9),s={k,Lb,mn,mx,r:0,ph:0};
  s.F=node(null,()=>{const A=fa(),d=sub(fb(),A),L=Math.hypot(...d);s.r=L-Lr;s.ph=L;
    return mul(Tm(...A),Rz(Math.atan2(d[1],d[0])-PI/2))});
  corpo(s.F,s,k,.8);return s});
// Seringas motorizadas na mesa (deitadas, bico virado para a base). O motor empurra a haste por um fuso.
// A borracha anda o mesmo tanto que a da seringa do braço, no sentido contrário (o líquido passa de uma para a outra).
const MX=2,MY=2.1,MZ=[13.5,8.5],PX=MX-10.5,PZ=11;   // PX/PZ: centro da prancha
SER.forEach((s,k)=>{const m={Lb:s.Lb,r:0,ph:0},fr=mul(Tm(MX,MY,MZ[k]),Rz(PI/2)),Lb=s.Lb;
  s.M=node(null,()=>{m.r=(Lb-.9)+2.5-s.r;m.ph=m.r+.7+5;return fr});
  corpo(s.M,m,k,1.15);
  mesh(W0,()=>{ext(rr(1.4,.7,.2,MX-1.6,.85),MZ[k]-.9,MZ[k]+.9,K,KE);ext(rr(1.4,.7,.2,MX-Lb+1.4,.85),MZ[k]-.9,MZ[k]+.9,K,KE);
    ext(rr(3.2,.62,.2,MX-Lb-7.6,.81),MZ[k]-1.3,MZ[k]+1.3,K,KE);
    at(fr,()=>{lathe([[0,Lb+5.9],[1.45,Lb+5.9],[1.45,Lb+9.6],[0,Lb+9.6]],22,MOTOR);lathe([[0,Lb+9.6],[.6,Lb+9.6],[.6,Lb+10.1],[0,Lb+10.1]],12,ACO);
      lathe([[.18,7.6],[.18,Lb+5.9]],8,GOLD)})},40)});
mesh(W0,()=>at(mul(Tm(PX,0,PZ),Rx(-PI/2)),()=>ext(rr(27,11,1),0,.5,BX,BX)));
// Mangueiras transparentes (refeitas a cada quadro): bico da seringa da mesa > bico da seringa do braço
const bez=(a,b,c,d,n)=>{const o=[];for(let i=0;i<=n;i++){const t=i/n,u=1-t;o.push([0,1,2].map(j=>u*u*u*a[j]+3*u*u*t*b[j]+3*u*t*t*c[j]+t*t*t*d[j]))}return o};
function tubo(P,r,col){const n=P.length,F=[];let N=null;
  for(let i=0;i<n;i++){const T=nz(sub(P[Math.min(i+1,n-1)],P[Math.max(i-1,0)]));
    if(!N)N=nz(cr(T,Math.abs(T[1])<.9?[0,1,0]:[1,0,0]));else{const d=N[0]*T[0]+N[1]*T[1]+N[2]*T[2];N=nz([N[0]-d*T[0],N[1]-d*T[1],N[2]-d*T[2]])}
    F.push([N,cr(T,N)])}
  const S=10,V=(j,k)=>{const a=k/S*2*PI,[N,B]=F[j],q=[0,1,2].map(c=>N[c]*Math.cos(a)+B[c]*Math.sin(a));return[soma(P[j],q,r),q,col,[k,j]]};
  for(let i=0;i<n-1;i++)for(let k=0;k<S;k++){const q=[V(i,k),V(i+1,k),V(i+1,k+1),V(i,k+1)];for(const j of[0,1,2,0,2,3])vx(...q[j])}}
SER.forEach((s,k)=>{const m={n:W0,b:gl.createBuffer(),c:0,Sp:50,A:.42,g:-1,dyn:()=>{
  const Fw=s.F.w,Sn=tp(Fw,[0,-1,0]),u=nz(sub(tp(Fw,[0,1,0]),tp(Fw,[0,0,0]))),Mn=[MX+1,MY,MZ[k]];
  tubo(bez(Mn,soma(Mn,[k?5:7,k?6:1,k?-2:-5]),soma(soma(Sn,u,-4),[0,0,k?1.5:3]),Sn,36),.32,HC[k])}};meshes.push(m)});

// Pontos para enquadrar a câmera: cantos de todas as peças (menos a mesa) em 9 posições dos braços
const PTS=[];for(const a of[0,50,100])for(const b of[0,50,100]){juntas(a,b);nos();for(const m of meshes)if(m!==MESA&&m.bx)for(const q of m.bx)PTS.push(tp(m.n.w,q))}
const CEN=[0,1,2].map(i=>{let a=1e9,b=-1e9;for(const P of PTS){a=Math.min(a,P[i]);b=Math.max(b,P[i])}return(a+b)/2});

// ---------- Shaders ----------
const HP='#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n';
const VS='attribute vec3 P,N;attribute vec4 C;attribute vec2 U;uniform mat4 VP,Mm,LS;varying vec3 vN,vW;varying vec4 vC,vL;varying vec2 vU;'+
 'void main(){vec4 w=Mm*vec4(P,1.);vW=w.xyz;vN=(Mm*vec4(N,0.)).xyz;vC=C;vU=U;vL=LS*w;gl_Position=VP*w;}';
const FS=HP+'uniform vec3 Ld,Cam,Sky,Gnd,Bg;uniform vec4 Hl;uniform float A,Sp,Sh;uniform sampler2D SM;varying vec3 vN,vW;varying vec4 vC,vL;varying vec2 vU;'+
 'float h(vec2 p){return fract(sin(dot(p,vec2(12.9898,78.233)))*43758.5453);}'+
 'float vn(vec2 p){vec2 i=floor(p),f=fract(p);f=f*f*(3.-2.*f);return mix(mix(h(i),h(i+vec2(1.,0.)),f.x),mix(h(i+vec2(0.,1.)),h(i+1.),f.x),f.y);}'+
 'float un(vec4 c){return dot(c,vec4(1.,1./255.,1./65025.,1./16581375.));}'+
 'void main(){vec3 n=normalize(vN),c=vC.rgb;float p=vC.a;'+
 'if(p>.5&&p<1.5)c*=.74+.26*smoothstep(.15,.95,abs(sin(vU.x*16.)));'+
 'else if(p>2.5&&p<3.5)c=mix(c,vec3(.25),step(.86,fract(vU.y*2.))*.6);'+
 // tampo de madeira clara: tábuas ao longo de x, emendas a cada 7 unidades, veios e tom por tábua
 'else if(p>3.5){float z=vW.z/7.,f=fract(z),k=floor(z);vec2 g=vec2(vW.x*.035+k*1.7,vW.z*2.2);'+
 'c*=.94+.07*h(vec2(k,3.));c*=.95+.05*vn(g)+.03*sin(vW.z*9.+vn(g*vec2(1.,.3))*6.);c*=mix(.7,1.,smoothstep(0.,.035,min(f,1.-f)));}'+
 'if(p<3.5)c*=.95+.05*vn(vU*7.)+.02*vn(vU*41.);'+
 'c=mix(c,Hl.rgb,Hl.a);'+
 // sombra de contato: escurece a mesa em volta da base e da prancha das seringas; peças escurecem perto da mesa
 'if(p>3.5){vec2 q=abs(vW.xz-vec2(12.,0.))-vec2(6.5),r=abs(vW.xz-vec2('+PX.toFixed(1)+','+PZ.toFixed(1)+'))-vec2(13.5,5.5);'+
 'c*=mix(.55,1.,smoothstep(0.,2.2,length(max(q,0.))))*mix(.75,1.,smoothstep(0.,1.2,length(max(r,0.))));}else c*=mix(.78,1.,smoothstep(-.5,2.5,vW.y));'+
 'vec3 L=normalize(Ld);float d=max(dot(n,L),0.),s=1.;'+
 'vec3 q=vL.xyz/vL.w*.5+.5;if(Sh>.5&&q.x>0.&&q.x<1.&&q.y>0.&&q.y<1.){float b=.0012+.002*(1.-d);s=0.;'+
 'for(int x=-1;x<=1;x++)for(int y=-1;y<=1;y++)s+=q.z-b>un(texture2D(SM,q.xy+vec2(float(x),float(y))/1024.))?0.:1.;s=mix(.35,1.,s/9.);}'+
 'vec3 V=normalize(Cam-vW),H=normalize(L+V);float sp=Sp>0.?pow(max(dot(n,H),0.),Sp)*.45:0.;'+
 'vec3 col=c*(mix(Gnd,Sky,n.y*.5+.5)+d*s*vec3(1.,.95,.86)*.78)+sp*s+pow(1.-max(dot(n,V),0.),3.)*.06+Hl.rgb*Hl.a*.12;'+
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
// Câmera: gira em volta do centro das peças; a distância é calculada para caber tudo (z = zoom do usuário)
const cam={t:.22,p:.3,z:1};
const corFundo=()=>{const h=getComputedStyle(document.documentElement).getPropertyValue('--scene').trim().replace('#','');
  return[0,2,4].map(i=>parseInt(h.substr(i,2),16)/255)};
const bindM=m=>{gl.bindBuffer(gl.ARRAY_BUFFER,m.b);[[0,3,0],[1,3,12],[2,4,24],[3,2,40]].forEach(([l,n,o])=>{gl.enableVertexAttribArray(l);gl.vertexAttribPointer(l,n,gl.FLOAT,false,48,o)})};
const dot=(a,b)=>a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
// Enquadra: acha o alvo e a distância em que todos os pontos cabem na tela (margem de ~8%)
function enquadrar(z,x,y,as){const tv=Math.tan(R(15)),th=tv*as;let T=CEN.slice(),d=0;
  for(let it=0;it<3;it++){d=0;for(const P of PTS){const q=sub(P,T),pz=dot(q,z);d=Math.max(d,pz+Math.abs(dot(q,x))/(th*.92),pz+Math.abs(dot(q,y))/(tv*.9))}
    let x0=1e9,x1=-1e9,y0=1e9,y1=-1e9;
    for(const P of PTS){const q=sub(P,T),k=d-dot(q,z),sx=dot(q,x)/k,sy=dot(q,y)/k;x0=Math.min(x0,sx);x1=Math.max(x1,sx);y0=Math.min(y0,sy);y1=Math.max(y1,sy)}
    T=soma(soma(T,x,(x0+x1)/2*d),y,(y0+y1)/2*d)}
  return{T,d}}
let ultimo='';
function render(){
  const dp=Math.min(devicePixelRatio||1,2),w=Math.round(cv.clientWidth*dp),h=Math.round(cv.clientHeight*dp);
  if(!w||!h)return;
  if(cv.width!=w||cv.height!=h){cv.width=w;cv.height=h}
  juntas(show[0],show[1]);nos();
  for(const m of meshes)if(m.dyn){G=[];BM=I();m.dyn();gl.bindBuffer(gl.ARRAY_BUFFER,m.b);gl.bufferData(gl.ARRAY_BUFFER,new Float32Array(G),gl.DYNAMIC_DRAW);m.c=G.length/12}
  // Luz do alto, à direita e à frente: a sombra sai da base e segue o braço sobre a mesa
  const Ld=nz([.5,1,.38]),Lsh=nz([.2,1,-.02]),LS=mul(ortho(48,48,1,260),look(soma(CEN,Lsh,120),CEN));
  gl.enable(gl.DEPTH_TEST);gl.disable(gl.CULL_FACE);
  if(temSombra){gl.bindFramebuffer(gl.FRAMEBUFFER,fb);gl.viewport(0,0,SZ,SZ);gl.clearColor(1,1,1,1);gl.clear(16640);
    gl.useProgram(PSh);gl.uniformMatrix4fv(PSh.u.LS,false,LS);
    for(const m of meshes)if(m.A==1&&m!==MESA){bindM(m);gl.uniformMatrix4fv(PSh.u.Mm,false,m.n.w);gl.drawArrays(gl.TRIANGLES,0,m.c)}
    gl.bindFramebuffer(gl.FRAMEBUFFER,null)}
  gl.viewport(0,0,w,h);const bg=corFundo();gl.clearColor(bg[0],bg[1],bg[2],1);gl.clear(16640);
  const z=[Math.sin(cam.t)*Math.cos(cam.p),Math.sin(cam.p),Math.cos(cam.t)*Math.cos(cam.p)],x=nz(cr([0,1,0],z)),y=cr(z,x),
    f=enquadrar(z,x,y,w/h),e=soma(f.T,z,f.d*cam.z);
  const u=PM.u;gl.useProgram(PM);
  gl.uniformMatrix4fv(u.VP,false,mul(persp(R(30),w/h,1,400),look(e,f.T)));gl.uniformMatrix4fv(u.LS,false,LS);
  gl.uniform3fv(u.Ld,Ld);gl.uniform3fv(u.Cam,e);gl.uniform3f(u.Sky,.56,.56,.6);gl.uniform3f(u.Gnd,.3,.27,.24);
  gl.uniform1f(u.Sh,temSombra?1:0);gl.uniform3fv(u.Bg,bg);gl.activeTexture(gl.TEXTURE0);gl.bindTexture(gl.TEXTURE_2D,tx);gl.uniform1i(u.SM,0);
  for(const pass of[0,1]){
    if(pass){gl.enable(gl.BLEND);gl.blendFunc(gl.SRC_ALPHA,gl.ONE_MINUS_SRC_ALPHA);gl.depthMask(false)}
    for(const m of meshes)if((m.A<1)==!!pass){bindM(m);gl.uniformMatrix4fv(u.Mm,false,m.n.w);gl.uniform1f(u.A,m.A);gl.uniform1f(u.Sp,m.Sp);
      // destaque: segmento do braço que está se movendo, na cor do braço
      const g=m.g>=0&&movD[m.g]?COR3[m.g]:null;gl.uniform4f(u.Hl,g?g[0]:0,g?g[1]:0,g?g[2]:0,g?.7:0);
      gl.drawArrays(gl.TRIANGLES,0,m.c)}
    gl.disable(gl.BLEND);gl.depthMask(true)}
}
function loop(){requestAnimationFrame(loop);
  if(!cena.classList.contains('m3')||document.hidden)return;
  const k=[show[0].toFixed(2),show[1].toFixed(2),cam.t,cam.p,cam.z,cv.clientWidth,cv.clientHeight,document.documentElement.dataset.t,movD].join();
  if(k!==ultimo){ultimo=k;render()}}

// ---------- Girar (arrastar) e zoom (roda do mouse ou pinça) ----------
const CAM0={...cam},pts=new Map();let dist0=0;
const lim=()=>{cam.p=Math.min(1.45,Math.max(.03,cam.p));cam.z=Math.min(1.6,Math.max(.45,cam.z));cam.t%=2*PI};
const dist=()=>{const[a,b]=[...pts.values()];return Math.hypot(a.x-b.x,a.y-b.y)};
cv.addEventListener('pointerdown',e=>{try{cv.setPointerCapture(e.pointerId)}catch(x){}pts.set(e.pointerId,{x:e.clientX,y:e.clientY,x0:e.clientX,y0:e.clientY});if(pts.size==2)dist0=dist()});
cv.addEventListener('pointermove',e=>{const o=pts.get(e.pointerId);if(!o)return;
  if(pts.size==1){cam.t-=(e.clientX-o.x)*.008;cam.p+=(e.clientY-o.y)*.006}
  o.x=e.clientX;o.y=e.clientY;
  if(pts.size==2){const d=dist();if(dist0)cam.z*=dist0/d;dist0=d}lim()});
const solta=e=>{pts.delete(e.pointerId);dist0=pts.size==2?dist():0};
// Toque duplo (sem arrastar) volta à vista inicial
let toque=-1e9;
cv.addEventListener('pointerup',e=>{const o=pts.get(e.pointerId),tap=o&&Math.hypot(e.clientX-o.x0,e.clientY-o.y0)<8&&pts.size==1;solta(e);
  if(!tap)return;const t=performance.now();if(t-toque<320){Object.assign(cam,CAM0);toque=-1e9}else toque=t});cv.addEventListener('pointercancel',solta);
cv.addEventListener('wheel',e=>{e.preventDefault();cam.z*=Math.exp(e.deltaY*.001);lim()},{passive:false});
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
// /cmd?c=0&a=F|R|S         -> liga, inverte ou para um braço
// /cmd?c=0&a=F&r=1         -> RENOVAÇÃO: só mantém o movimento que já está ativo
//                             (nunca liga um motor parado; não entra no log)
void rotaCmd() {
  ultimoSinal = millis(); conexaoPerdida = false;
  int c = server.arg("c").toInt(); String a = server.arg("a");
  bool renova = server.arg("r") == "1";
  if (c >= 0 && c < NUM_CIRCUITOS) {
    int dir = (a == "F") ? 1 : (a == "R") ? -1 : 0;
    if (renova) {
      if (dir != 0 && direcao[c] == dir && alvo[c] < 0) ultimoCmd[c] = millis();
    } else {
      alvo[c] = -1;
      if (dir) { ultimoCmd[c] = millis(); mover(c, dir); } else parar(c);
    }
  }
  if (!renova) logReq(200);
  enviar();
}
void rotaParar() { ultimoSinal = millis(); pararTudo(); logReq(200); enviar(); }
// /centralizar      -> começa a levar os dois braços a 50% (posição estimada)
// /centralizar?r=1  -> RENOVAÇÃO: mantém a centralização em andamento (não recomeça)
void rotaCentralizar() {
  ultimoSinal = millis(); conexaoPerdida = false;
  bool renova = server.arg("r") == "1";
  for (int i = 0; i < NUM_CIRCUITOS; i++) {
    if (!renova) alvo[i] = 50;
    if (alvo[i] >= 0) ultimoCmd[i] = millis();
  }
  if (!renova) logReq(200);
  enviar();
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
    // Parada de segurança: movimento (ou centralização) sem comando renovado = para
    if ((direcao[i] || alvo[i] >= 0) && t - ultimoCmd[i] > TIMEOUT_COMANDO_MS) {
      parar(i); alvo[i] = -1;
      snprintf(buf, sizeof(buf), "EVT %s: sem comando, parado", circ[i].nome); addLog(0, "", buf);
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