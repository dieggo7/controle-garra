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
  --bg:#292e33;--panel:#343a40;--panel-alt:#3c4248;--border:#535b62;
  --text:#edf0f2;--muted:#bac1c7;--arm-aux:#86b6d4;--arm-aux-soft:#3c4e5a;
  --arm-aux-pressed:#527f9a;--arm-grip:#dfb478;--arm-grip-soft:#504536;
  --arm-grip-pressed:#9f7441;--danger:#d2656d;--danger-pressed:#ad4851;
  --ok:#79b38b;--warning:#d39a61;--on-color:#ffffff;--arm-line:#c5cbd0;
  --track:#51585e;--focus:#9abbd2;--terminal-bg:#171b1f;--terminal-text:#d8dde1;
  --log-muted:#a2abb2;--log-command:#e5c27e;--log-stop:#ef858a;
  --log-404:#e3a16a;--log-event:#89bd9c;--log-accent:#bac5cd;
  --panel-shadow:0 1px 3px #00000018;--ac:var(--arm-aux);--mu:var(--muted);
}
[data-t=l]{
  --bg:#edf0f2;--panel:#ffffff;--panel-alt:#f2f4f5;--border:#cbd1d6;
  --text:#252b30;--muted:#59636b;--arm-aux:#3e789c;--arm-aux-soft:#e0ebf1;
  --arm-aux-pressed:#3e789c;--arm-grip:#986020;--arm-grip-soft:#f2e8da;
  --arm-grip-pressed:#986020;--danger:#b83d49;--danger-pressed:#93313b;
  --ok:#34794e;--warning:#985a28;--on-color:#ffffff;--arm-line:#68737b;
  --track:#d8dde1;--focus:#39799c;--terminal-bg:#202529;--terminal-text:#e0e5e8;
  --log-muted:#a2abb2;--log-command:#e5c27e;--log-stop:#ef858a;
  --log-404:#e3a16a;--log-event:#89bd9c;--log-accent:#bac5cd;
  --panel-shadow:0 1px 3px #20283012;--ac:var(--arm-aux);--mu:var(--muted);
}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent;user-select:none}
body{margin:0;padding:16px;background:var(--bg);color:var(--text);font-family:system-ui,"Segoe UI",sans-serif}
.m,.lab,.chip{font-family:inherit}
.t,#pc0,#pc1{font-family:ui-monospace,Consolas,monospace}
.pn{background:var(--panel);border:1px solid var(--border);border-radius:10px;padding:16px;box-shadow:var(--panel-shadow)}
.top{display:flex;flex-wrap:wrap;gap:12px;align-items:center;justify-content:space-between;margin-bottom:14px}
h1{margin:0;font-size:1.3rem;letter-spacing:.02em;font-weight:650}h1 b{font-weight:600}
small{color:var(--muted)}
.chip{border:0;border-radius:8px;padding:9px 12px;font-size:.8rem;
  font-weight:650;color:var(--muted);background:var(--panel-alt)}
button.chip{cursor:pointer}
.dot{display:inline-block;width:9px;height:9px;border-radius:50%;background:var(--danger);margin-right:7px}
.ok .dot{background:var(--ok)}
.grid{display:grid;grid-template-columns:1.15fr 1fr;gap:14px;align-items:start}
@media(max-width:700px){.grid{grid-template-columns:1fr}}
@media(min-width:701px) and (max-width:900px){.grid{grid-template-columns:1fr 1fr;gap:10px}}
@media(max-width:820px) and (orientation:portrait){.grid{grid-template-columns:1fr}}
.lab{font-size:.75rem;font-weight:700;color:var(--muted);letter-spacing:.06em;text-transform:uppercase}
.row{display:flex;justify-content:space-between;align-items:center;gap:8px}
.cena{position:relative;border:0;border-radius:8px;margin:12px 0;background:var(--panel-alt);overflow:hidden}
svg{width:100%;display:block}
.info{position:absolute;top:12px;left:12px;z-index:1;background:var(--panel);color:var(--text);
  border:0;border-radius:8px;padding:8px 12px;font-size:.7rem}
.peca{fill:none;stroke:var(--arm-line);stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
.jt{fill:var(--panel-alt);stroke:var(--arm-line);stroke-width:2}
#gA .jt{stroke:var(--arm-aux)}
#gB .jt{stroke:var(--arm-grip)}
.bar{stroke:var(--arm-aux);stroke-width:6;stroke-linecap:round}
.bin{stroke:var(--arm-line);stroke-width:4;stroke-linecap:round}
.pl{stroke:var(--arm-aux);stroke-width:2.5;stroke-linecap:round}
#s1b,#s1p{stroke:var(--arm-aux)}#s1c{fill:var(--arm-aux)}
#s2b,#s2p{stroke:var(--arm-grip)}#s2c{fill:var(--arm-grip)}
.bars{display:grid;grid-template-columns:1fr 1fr;gap:10px}
.bx{border:0;border-radius:8px;padding:10px 12px;font-size:.75rem;background:var(--panel-alt)}
.bx .lab{color:var(--muted)}
#pc0,.bars .bx:nth-child(1) .lab,.br:nth-child(1) .lab{color:var(--arm-aux)}
#pc1,.bars .bx:nth-child(2) .lab,.br:nth-child(2) .lab{color:var(--arm-grip)}
.tr{height:8px;border:0;border-radius:4px;background:var(--track);margin-top:8px;overflow:hidden}
.tr i{display:block;height:100%;width:50%;background:var(--arm-aux);border-radius:inherit}
#pb1{background:var(--arm-grip)}
.br{border:0;padding:16px 0}
.br+.br{border-top:1px solid var(--border)}
.bt{display:grid;grid-template-columns:1fr 1fr;gap:12px;margin-top:10px}
.mv{--arm-color:var(--arm-aux);--arm-soft:var(--arm-aux-soft);--arm-pressed:var(--arm-aux-pressed);
  touch-action:none;border:1px solid transparent;background:var(--arm-soft);color:var(--arm-color);
  border-radius:8px;padding:24px 6px;font-weight:700;font-size:.9rem;cursor:pointer;
  display:flex;flex-direction:column;gap:6px;align-items:center}
.br:nth-child(2) .mv{--arm-color:var(--arm-grip);--arm-soft:var(--arm-grip-soft);--arm-pressed:var(--arm-grip-pressed)}
.mv span{font-size:1.5rem}
.mv:active,.mv.on{border-color:var(--arm-pressed);background:var(--arm-pressed);color:var(--on-color)}
.pa{width:100%;margin-top:6px;border:1px solid transparent;border-radius:8px;padding:18px;
  background:var(--danger);color:var(--on-color);font-weight:700;font-size:1rem;cursor:pointer}
.pa:active{border-color:var(--danger-pressed);background:var(--danger-pressed)}
.av{color:var(--danger);font-size:.75rem;min-height:1em;margin-top:6px;font-weight:700}
#T{height:170px;overflow:auto;background:var(--terminal-bg);border:1px solid var(--border);
  border-radius:8px;padding:12px;font-size:.78rem;line-height:1.55;margin-top:8px;color:var(--terminal-text)}
#T div{white-space:pre-wrap;word-break:break-all}
.g{color:var(--log-muted)}.y{color:var(--log-command)}.r{color:var(--log-stop)}
.o{color:var(--log-404)}.e{color:var(--log-event)}.p{color:var(--log-accent)}
label{font-size:.8rem;color:var(--muted)}
button:focus-visible{outline:2px solid var(--focus);outline-offset:2px}
.terminal-card{margin-top:14px;border:0;background:transparent;box-shadow:none;padding:0}
.terminal-card .row{margin-bottom:8px}
@media(max-width:540px){body{padding:8px}.pn{padding:12px}.top{gap:9px}
  h1{font-size:1.15rem}.bars{grid-template-columns:1fr}.bt{gap:8px}.mv{padding:19px 5px}
  .info{top:7px;left:7px;padding:6px 8px;font-size:.62rem}#T{height:185px}}
@media(orientation:landscape) and (max-height:600px){body{padding:8px}.pn{padding:12px}
  .cena svg{max-height:48vh}.mv{padding:14px 5px}}
</style>
</head>
<body>
<div class="pn top">
  <div><h1>Hydro-Crane <b>ESP32</b></h1><small>Controle motorizado • 2 braços hidráulicos</small></div>
  <div class="row" style="flex-wrap:wrap">
    <span class="chip" id="ip"><span class="dot"></span>IP: <span id="ipv">192.168.4.1</span></span>
    <span class="chip" id="wf">Wi-Fi: ...</span>
    <button class="chip" id="cent">Centralizar</button>
    <button class="chip" id="tema">Tema claro</button>
  </div>
</div>
<div class="grid">
  <div class="pn">
    <div class="row"><span class="lab">VISTA LATERAL • BRAÇOS</span><span class="chip" id="est" style="color:var(--mu)">SISTEMA EM REPOUSO</span></div>
    <div class="cena">
      <div class="info"><b>Seringas manuais (2x)</b><br>• Base giratória: manual<br>• Garra frontal: manual</div>
      <svg viewBox="0 -40 600 420">
        <line x1="40" y1="345" x2="560" y2="345" stroke="var(--arm-edge)" stroke-width="2"/>
        <rect class="peca" x="225" y="322" width="150" height="23" rx="4"/>
        <rect class="peca" x="250" y="304" width="100" height="18" rx="3"/>
        <rect class="peca" x="284" y="170" width="32" height="134" rx="4"/>
        <g id="gA" transform="translate(300 170) rotate(-32)">
          <rect class="peca" x="-12" y="-11" width="174" height="22" rx="11"/>
          <g id="gB" transform="translate(150 0) rotate(50)">
            <rect class="peca" x="-12" y="-9" width="139" height="18" rx="9"/>
            <g id="gC" transform="translate(115 0)">
              <rect class="peca" x="-6" y="0" width="12" height="14"/>
              <path class="peca" d="M-6 14L-22 40L-14 44L0 24L14 44L22 40L6 14Z"/>
            </g>
            <circle class="jt" r="9"/>
          </g>
          <circle class="jt" r="11"/>
        </g>
        <g id="s1"><line id="s1b" class="bar"/><line id="s1i" class="bin"/><line id="s1p" class="pl"/><circle id="s1c" r="5" fill="var(--arm-aux)"/></g>
        <g id="s2"><line id="s2b" class="bar"/><line id="s2i" class="bin"/><line id="s2p" class="pl"/><circle id="s2c" r="5" fill="var(--arm-grip)"/></g>
      </svg>
    </div>
    <div class="bars">
      <div class="bx m"><div class="row"><b class="lab">SERINGA 1 • AUXILIAR</b><span id="pc0">50%</span></div><div class="tr"><i id="pb0"></i></div></div>
      <div class="bx m"><div class="row"><b class="lab">SERINGA 2 • GARRA</b><span id="pc1">50%</span></div><div class="tr"><i id="pb1"></i></div></div>
    </div>
  </div>
  <div>
    <div class="pn">
      <h3 style="margin:0">Controle dos braços</h3>
      <small>2 seringas motorizadas (ponte H L298N)</small>
      <div id="ctl" style="margin-top:10px"></div>
      <button class="pa" id="pt">■ Parar tudo</button>
      <div style="margin-top:10px"><label><input type="checkbox" id="seg" checked> Modo segurar (soltou = parou). Desmarcado: toca e continua até parar.</label></div>
    </div>
    <div class="pn terminal-card" style="margin-top:14px"><div class="row"><span class="lab">TERMINAL HTTP (ESP32)</span><button class="chip" id="lim" style="padding:4px 10px">Limpar</button></div><div id="T" class="t"></div></div>
  </div>
</div>

<script>
const NOMES=["Braço auxiliar","Braço com a garra"],MOT=["A","B"],$=id=>document.getElementById(id),T=$('T');
let alvoP=[50,50],show=[50,50],ultId=0,online=null;
const R=(x,y,d)=>{const r=d*Math.PI/180,c=Math.cos(r),s=Math.sin(r);return[x*c-y*s,x*s+y*c]};
const at=(id,k,v)=>$(id).setAttribute(k,v);
function lin(id,a,b){at(id,'x1',a[0]);at(id,'y1',a[1]);at(id,'x2',b[0]);at(id,'y2',b[1])}
function ser(id,a,b,L){const dx=b[0]-a[0],dy=b[1]-a[1],d=Math.hypot(dx,dy)||1,l=Math.min(L,d),m=[a[0]+dx/d*l,a[1]+dy/d*l];
  lin(id+'b',a,m);lin(id+'i',a,m);lin(id+'p',m,b);at(id+'c','cx',b[0]);at(id+'c','cy',b[1])}
function desenhar(){
  show=show.map((v,i)=>v+(alvoP[i]-v)*.18);
  const aA=12+.4*show[0],rB=80-.6*show[1];
  at('gA','transform',`translate(300 170) rotate(${-aA})`);
  at('gB','transform',`translate(150 0) rotate(${rB})`);
  at('gC','transform',`translate(115 0) rotate(${aA-rB})`);
  const W=(x,y)=>{const[a,b]=R(x,y,-aA);return[300+a,170+b]},[bx,by]=R(22,-14,rB);
  ser('s1',[292,268],W(55,12),60);ser('s2',W(100,-13),W(150+bx,by),50);
  requestAnimationFrame(desenhar)}
desenhar();

NOMES.forEach((n,i)=>$('ctl').insertAdjacentHTML('beforeend',
 `<div class="br"><div class="row"><b class="lab">${i+1}. ${n}</b><small class="m">L298N • Motor ${MOT[i]}</small></div>
  <div class="bt"><button class="mv" data-i="${i}" data-a="F"><span>▲</span>Subir</button><button class="mv" data-i="${i}" data-a="R"><span>▼</span>Descer</button></div>
  <div class="av" id="av${i}"></div></div>`));

async function enviar(u,n=3){for(let k=0;k<n;k++){try{onSt(await(await fetch(u,{cache:'no-store'})).json());return}catch(e){await new Promise(r=>setTimeout(r,150))}}}
document.querySelectorAll('.mv').forEach(b=>{
  b.onpointerdown=e=>{e.preventDefault();b.setPointerCapture(e.pointerId);enviar(`/cmd?c=${b.dataset.i}&a=${b.dataset.a}`)};
  const up=()=>{if($('seg').checked)enviar(`/cmd?c=${b.dataset.i}&a=S`)};
  b.onpointerup=up;b.onpointercancel=up;b.oncontextmenu=e=>e.preventDefault()});
$('pt').onpointerdown=()=>enviar('/parar');
$('cent').onclick=()=>enviar('/centralizar');
window.addEventListener('blur',()=>enviar('/parar'));
$('tema').onclick=()=>{const l=document.documentElement.dataset.t!='l';document.documentElement.dataset.t=l?'l':'d';$('tema').textContent=l?'Tema escuro':'Tema claro'};
$('lim').onclick=()=>T.innerHTML='';
$('ipv').textContent=location.hostname||'192.168.4.1';

function add(t,c){const d=document.createElement('div');d.className=c;d.textContent=t;T.appendChild(d);while(T.children.length>150)T.firstChild.remove();T.scrollTop=T.scrollHeight}
function linha(l){const c=l.k==0?'e':l.m.includes('/parar')?'r':l.k==404?'o':l.m.includes('/cmd')?'y':l.m.includes('/centr')?'p':'g';
  add(`[${l.t}] ${l.m}`+(l.k?`  ${l.k}  ${l.ip}`:''),c)}
add('> Pronto: 2 braços motorizados ('+$('ipv').textContent+')','p');

function onSt(d){
  d.c.forEach((s,i)=>{alvoP[i]=s.p;$('pc'+i).textContent=Math.round(s.p)+'%';$('pb'+i).style.width=s.p+'%';
    $('av'+i).textContent=s.fa?'⚠ fim de curso (topo)':s.fr?'⚠ fim de curso (base)':''});
  document.querySelectorAll('.mv').forEach(b=>b.classList.toggle('on',d.c[b.dataset.i].d==(b.dataset.a=='F'?1:-1)));
  const m=d.c.findIndex(s=>s.d),cz=d.c.some(s=>s.t);
  $('est').textContent=cz?'Centralizando...':m>=0?`${NOMES[m]} ${d.c[m].d>0?'subindo':'descendo'}`:'Sistema em repouso';
  $('est').style.color=(cz||m>=0)?'var(--ac)':'var(--mu)';
  if(d.log)d.log.forEach(linha);
  if(d.id!==undefined)ultId=d.id}
function setOn(o){if(o===online)return;online=o;$('ip').classList.toggle('ok',o);$('wf').textContent='Wi-Fi: '+(o?'Ativo':'Sem sinal');
  if(o!==null)add(o?'> Conectado ao ESP32':'> [sem conexão]',o?'p':'o')}
async function poll(){try{const d=await(await fetch('/status?l='+ultId,{cache:'no-store'})).json();setOn(true);onSt(d)}catch(e){setOn(false)}setTimeout(poll,400)}
poll();
</script>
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