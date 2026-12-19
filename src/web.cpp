// Page web : état, équipements RS485 et registres (en direct), configuration, mise à jour OTA.
// Le serveur envoie la structure de la page ; les données qui changent (compteurs, équipements,
// registres) sont envoyées en JSON compact par /data et affichées par le navigateur : l'ESP n'a pas
// à fabriquer des dizaines de Ko de HTML à chaque actualisation, le Modbus est moins ralenti.

#include "web.h"
#include "config.h"
#include "netmgr.h"
#include "gateway.h"
#include "board.h"
#include <DNSServer.h>
#if defined(ESP32)
#include <WebServer.h>
#include <Update.h>
static WebServer server(80);
#define UPDATE_ERROR() String(Update.errorString())
#define WIFI_OPEN      WIFI_AUTH_OPEN
#else
#include <ESP8266WebServer.h>
#include <Updater.h>
static ESP8266WebServer server(80);
#define UPDATE_ERROR() Update.getErrorString()
#define WIFI_OPEN      ENC_TYPE_NONE
#endif
static DNSServer dns;
static bool dnsActive = false;
static const char* bootInfo = "";     // Cause du dernier démarrage (main.cpp)
static bool safeMode = false;         // Mode sans échec : Modbus désactivé, page réduite (OTA possible)
static bool restartPending = false;   // Redémarrage différé (pour laisser partir la réponse HTTP)
static uint32_t restartSince = 0, restartDelay = 0;

static const char ADMIN_USER[] = "admin";

// Jeton anti-CSRF, tiré au hasard à chaque démarrage : un autre site ouvert dans le navigateur
// ne peut pas déclencher d'action (enregistrer, redémarrer, OTA) car il ne connaît pas ce jeton.
static char token[17];

// CSS et JS servis à part et mis en cache par le navigateur. Leur URL contient une empreinte
// de la date de compilation de ce fichier : elle change dès que le CSS/JS est modifié.
static char assetTag[9];

static uint8_t scanFrom = 1, scanTo = 16;   // Dernière plage de recherche (pré-remplie)
static uint8_t readSlave = 0;               // Dernier équipement lu depuis la page (pré-rempli)

static const char CSS[] PROGMEM = R"CSS(
:root{--bg:#0a0f1c;--card:rgba(255,255,255,.045);--line:rgba(255,255,255,.09);--in:rgba(0,0,0,.25);--text:#e8ecf4;--muted:#8a94a8;--acc:#2dd4bf;--acc2:#38bdf8;--q1:#22c55e;--q2:#84cc16;--q3:#eab308;--q4:#f97316;--q5:#ef4444;color-scheme:dark}
*{box-sizing:border-box}
html,body{margin:0}
body{font:15px/1.45 system-ui,-apple-system,"Segoe UI",Roboto,Ubuntu,sans-serif;color:var(--text);min-height:100vh;
background:radial-gradient(1200px 600px at 10% -10%,rgba(45,212,191,.13),transparent 60%),radial-gradient(900px 500px at 110% 10%,rgba(56,189,248,.10),transparent 60%),var(--bg)}
header{display:flex;align-items:center;gap:14px;flex-wrap:wrap;max-width:1040px;margin:0 auto;padding:20px 16px 0}
.logo{width:42px;height:42px;border-radius:12px;display:grid;place-items:center;flex:none;background:linear-gradient(135deg,var(--acc),var(--acc2));box-shadow:0 6px 24px rgba(45,212,191,.25)}
.logo svg{width:24px;height:24px}
h1{font-size:20px;margin:0;letter-spacing:.2px}.sub{color:var(--muted);font-size:13px}
.pills{margin-left:auto;display:flex;gap:8px;flex-wrap:wrap}
.pill{display:flex;align-items:center;gap:7px;padding:6px 11px;border-radius:999px;background:var(--card);border:1px solid var(--line);font-size:13px;white-space:nowrap}
.dot{width:8px;height:8px;border-radius:50%;background:var(--muted);flex:none}.dot.ok{background:var(--q1);box-shadow:0 0 8px var(--q1)}.dot.warn{background:var(--q3)}.dot.bad{background:var(--q5)}
main{max-width:1040px;margin:0 auto;padding:0 16px 32px}
footer{text-align:center;color:var(--muted);font-size:12px;margin:28px 0 0}
.tabs{display:flex;gap:6px;margin:22px 0 18px;padding:5px;background:var(--card);border:1px solid var(--line);border-radius:14px;overflow-x:auto}
.grid{display:grid;gap:16px;grid-template-columns:repeat(auto-fit,minmax(300px,1fr));margin-bottom:16px}.grid>*{min-width:0}
.hero{grid-template-columns:minmax(260px,1fr) 2fr}.g4{grid-template-columns:repeat(2,1fr);margin:0}.g2c{grid-template-columns:1fr 1fr}
@media(max-width:780px){.hero,.g2c{grid-template-columns:1fr}}
.card{background:var(--card);border:1px solid var(--line);border-radius:18px;padding:20px;backdrop-filter:blur(8px)}
.wide{grid-column:1/-1}.scroll{overflow-x:auto}.top{align-items:start}
h2{font-size:13px;text-transform:uppercase;letter-spacing:1.2px;color:var(--muted);margin:0 0 14px;font-weight:600}
h3{font-size:15px;margin:0 0 6px;font-weight:600}
.gauge{display:flex;flex-direction:column;align-items:center;text-align:center}
.gauge svg{width:190px;height:190px}.gauge .big{font-size:34px;font-weight:700;fill:var(--text)}.gauge .small{font-size:12px;fill:var(--muted)}
#ring{transition:stroke-dasharray .8s,stroke .8s}
.glab{font-size:22px;font-weight:700;margin-top:6px}.note{color:var(--muted);font-size:13px;margin-top:6px}
.metric .k{color:var(--muted);font-size:13px;display:flex;align-items:center;gap:8px}
.metric .v{font-size:34px;font-weight:700;margin:6px 0 2px;letter-spacing:-.5px;font-variant-numeric:tabular-nums;white-space:nowrap}
.metric .v small{font-size:15px;color:var(--muted);font-weight:500;margin-left:4px;letter-spacing:0}
.metric .d{font-size:13px;color:var(--muted)}
.mbar{height:6px;border-radius:6px;background:rgba(255,255,255,.07);margin-top:12px;overflow:hidden}
.mbar i{display:block;height:100%;width:0;border-radius:6px;transition:width .8s,background .8s}
.ico{width:18px;height:18px;opacity:.85;flex:none}
.legend{list-style:none;margin:0;padding:0;display:grid;gap:4px}
.legend li{display:flex;align-items:center;gap:10px;padding:8px 10px;border-radius:10px;font-size:14px;border:1px solid transparent;flex-wrap:wrap}
.legend li:hover{background:rgba(255,255,255,.05);border-color:var(--line)}
.legend .sw{width:12px;height:12px;border-radius:50%;flex:none}.legend small{color:var(--muted);font-size:12px;margin-left:2px}
.legend .m{margin-left:auto;color:var(--muted);font-size:12px;font-variant-numeric:tabular-nums}
label{display:block;margin:12px 0 6px;font-size:13px;color:var(--muted);font-weight:600}
input,select{width:100%;padding:11px 13px;border-radius:11px;border:1px solid var(--line);background:var(--in);color:var(--text);font:inherit;outline:none;transition:.2s}
input:focus,select:focus{border-color:var(--acc);box-shadow:0 0 0 3px rgba(45,212,191,.18)}
button{border:1px solid var(--line);border-radius:11px;padding:10px 16px;font:inherit;font-weight:700;cursor:pointer;color:var(--text);background:rgba(255,255,255,.07);transition:.2s}
button:hover{filter:brightness(1.2)}button:disabled{opacity:.5;cursor:default}
.primary{border:0;color:#06231f;background:linear-gradient(135deg,var(--acc),var(--acc2))}
.danger{background:rgba(239,68,68,.15);color:#fca5a5;border-color:rgba(239,68,68,.35)}
.tabs button{flex:1;min-width:max-content;border:0;background:none;color:var(--muted);font-weight:600;padding:10px 14px;border-radius:10px;filter:none}
.tabs button:hover{color:var(--text)}.tabs button.on{background:rgba(255,255,255,.09);color:var(--text)}
.js .tab{display:none}.js .tab.on{display:block;animation:fade .25s}
@keyframes fade{from{opacity:0;transform:translateY(4px)}to{opacity:1}}
table{width:100%;border-collapse:collapse;font-size:14px}
td,th{padding:8px 6px;border-bottom:1px solid var(--line)}
th{text-align:left;color:var(--muted);font-weight:600;font-size:12px}
.kv td{border:0;padding:4px 0}.kv td:first-child{color:var(--muted);padding-right:14px}.kv td:last-child{text-align:right;word-break:break-word}
.num td,.num th{text-align:right;font-variant-numeric:tabular-nums}.num td:first-child,.num th:first-child{text-align:left}
.mono{font-family:ui-monospace,SFMono-Regular,Consolas,monospace;font-size:13px}
.b{display:inline-block;padding:3px 9px;border-radius:999px;font-size:12px;font-weight:600;white-space:nowrap}
.bok{background:rgba(34,197,94,.14);color:#86efac}.bex{background:rgba(234,179,8,.15);color:#fde047}.ber{background:rgba(239,68,68,.15);color:#fca5a5}
.msg{padding:10px 14px;border-radius:12px;margin:14px 0;font-size:14px;border:1px solid}
.msg.ok{background:rgba(45,212,191,.1);border-color:rgba(45,212,191,.35);color:#99f6e4}.msg.err{background:rgba(239,68,68,.12);border-color:rgba(239,68,68,.35);color:#fca5a5}
#offline{display:none;margin-top:14px;padding:10px 14px;border-radius:12px;background:rgba(239,68,68,.12);border:1px solid rgba(239,68,68,.35);color:#fca5a5;font-size:14px}
#toast{position:fixed;left:50%;bottom:22px;transform:translateX(-50%) translateY(30px);opacity:0;background:#111827;border:1px solid var(--line);padding:12px 18px;border-radius:12px;font-weight:600;transition:.3s;pointer-events:none;max-width:90vw;box-shadow:0 10px 30px rgba(0,0,0,.4);z-index:9}
#toast.show{opacity:1;transform:translateX(-50%)}#toast.err{border-color:rgba(239,68,68,.6);color:#fca5a5}
.hint{font-size:13px;color:var(--muted);margin-top:10px}
.row{display:flex;gap:18px}.row label{display:flex;align-items:center;gap:8px;margin:4px 0;color:var(--text);font-weight:500;font-size:15px}.row input{width:auto}
.line{display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin-top:14px}.line input{width:6.5em;padding:9px 11px}.line select{width:auto;padding:9px 11px}.line span{color:var(--muted);font-size:13px}
.actions{display:flex;gap:10px;flex-wrap:wrap}.inline{display:inline-block;margin:0}
#nets button{display:flex;width:100%;text-align:left;margin-top:6px;background:rgba(0,0,0,.2);font-weight:600}
.file{display:flex;align-items:center;gap:12px;flex-wrap:wrap;padding:14px;border:1px dashed rgba(255,255,255,.18);border-radius:12px;background:rgba(0,0,0,.18);margin:12px 0}
.file input{display:none}.file label{margin:0;padding:10px 16px;border-radius:11px;border:1px solid var(--line);background:rgba(255,255,255,.07);color:var(--text);font-size:15px;font-weight:700;cursor:pointer}
.file .fn{font-size:13px;color:var(--muted);word-break:break-all}
progress{width:100%;height:10px;margin-top:12px;display:none;accent-color:var(--acc)}
.devs{display:grid;gap:14px;grid-template-columns:repeat(auto-fit,minmax(310px,1fr))}
.dev{background:rgba(0,0,0,.2);border:1px solid var(--line);border-radius:14px;padding:14px 16px;min-width:0}
.run{margin-top:12px}
.dh{display:flex;justify-content:space-between;align-items:center;gap:10px;flex-wrap:wrap}.dh h3{margin:0}.dh select{width:auto;padding:6px 10px;font-size:13px}
.prof{display:grid;gap:4px 22px;grid-template-columns:repeat(auto-fit,minmax(250px,1fr));margin:8px 0 2px}
.prof h4{font-size:12px;text-transform:uppercase;letter-spacing:1.2px;color:var(--acc);margin:12px 0 4px;font-weight:600}
.prof td.o{color:var(--muted)}.run summary{font-size:13px;color:var(--muted);padding:4px 0}.run summary b{color:var(--text);font-weight:600}
.f{color:var(--acc);font-weight:600}.neg{color:var(--muted);font-size:.85em}
.x{padding:2px 10px;margin-left:8px}
.ed{padding:1px 9px;margin-left:8px;font-size:12px;font-weight:600;border-radius:8px}
.edf{display:inline-flex;flex-wrap:wrap;gap:6px;justify-content:flex-end;align-items:center}.edf input,.edf select{width:auto;max-width:13em;padding:5px 8px;font-size:13px}
.edf input{width:6.5em}.edf button{padding:5px 10px;font-size:13px}.edf small{color:var(--muted)}
.wl{display:flex;justify-content:space-between;align-items:center;gap:8px;padding:8px 0;border-bottom:1px solid var(--line);font-size:14px}
.empty{color:var(--muted);font-size:14px;padding:6px 0}
a{color:var(--acc)}
.rbar{display:flex;flex-wrap:wrap;gap:10px;align-items:center;justify-content:space-between;margin-bottom:6px}
.chips{display:flex;flex-wrap:wrap;gap:6px}.chips button{padding:6px 12px;border-radius:999px;font-size:13px;font-weight:600}
.chips button.on{background:rgba(45,212,191,.16);border-color:rgba(45,212,191,.5);color:#99f6e4}
.fm{display:flex;align-items:center;gap:8px;margin:0;font-size:13px}.fm select{width:auto;padding:7px 10px}
details>summary{cursor:pointer;list-style:none}details>summary::-webkit-details-marker{display:none}
details>summary:before{content:'▸';display:inline-block;width:1em;color:var(--muted);transition:transform .15s}
details[open]>summary:before{transform:rotate(90deg)}
:focus-visible{outline:2px solid var(--acc);outline-offset:2px}
@media(max-width:480px){header{padding:14px 10px 0}main{padding:0 10px 32px}.card{padding:16px}.metric .v{font-size:28px}.pills{margin-left:0;width:100%}.gauge svg{width:160px;height:160px}}
@media(prefers-reduced-motion:reduce){*,*::before,*::after{animation:none!important;transition:none!important}}
)CSS";

static const char JS[] PROGMEM = R"JS(
const $=i=>document.getElementById(i),T=document.querySelector('main').dataset.t,TB=document.querySelectorAll('.tabs button');
let tab='',tm,scanning=0,sel=+localStorage.mbsel||0,fm=localStorage.mbfm||'f',last,pv;
const ds={};   // État ouvert/fermé des blocs repliables, conservé entre deux actualisations
function show(n,init){if(!$('t-'+n))n=TB.length?TB[0].dataset.t:'';tab=n;
document.querySelectorAll('.tab').forEach(e=>e.classList.toggle('on',e.id=='t-'+n));TB.forEach(b=>{b.classList.toggle('on',b.dataset.t==n);b.setAttribute('aria-selected',b.dataset.t==n)});
if(location.hash.slice(1)!=n)history.replaceState(null,'','#'+n);if(!init)refresh()}
if(TB.length){document.documentElement.classList.add('js');TB.forEach(b=>b.onclick=()=>show(b.dataset.t));show(location.hash.slice(1),1)}
function upd(){const s=$('st'),c=document.querySelector('input[name=dhcp]:checked');if(s&&c)s.style.display=c.value=='1'?'none':'block'}
document.querySelectorAll('input[name=dhcp]').forEach(e=>e.onchange=upd);upd();
function scan(){const b=$('sb'),d=$('nets');b.disabled=true;b.textContent='Recherche...';
(function poll(s){fetch(s?'/scan?start=1':'/scan').then(r=>{if(r.status==202){setTimeout(poll,700);return null}if(!r.ok)throw 0;return r.json()}).then(l=>{if(!l)return;
d.innerHTML='';l.forEach(n=>{const o=document.createElement('button');o.type='button';
o.textContent=n.ssid+'  ('+n.rssi+' dBm'+(n.open?', ouvert':'')+')';o.onclick=()=>{document.getElementsByName('ssid')[0].value=n.ssid;document.getElementsByName('pass')[0].focus()};d.appendChild(o)});
b.textContent=l.length?'Rechercher à nouveau':'Aucun réseau trouvé';b.disabled=false}).catch(()=>{b.textContent='Échec, réessayer';b.disabled=false})})(1)}
function upl(f){const i=f.querySelector('input[type=file]'),b=f.querySelector('button'),p=$('pr'),t=$('pt');
if(!i.files.length){alert('Choisir un fichier firmware.bin');return false}
if(!confirm('Installer '+i.files[0].name+' ? La passerelle redémarrera.'))return false;
b.disabled=true;p.style.display='block';t.textContent='Envoi... ne pas couper l\'alimentation.';
const x=new XMLHttpRequest();x.open('POST',f.action);
x.upload.onprogress=e=>{if(e.lengthComputable){p.value=e.loaded*100/e.total;if(e.loaded==e.total)t.textContent='Écriture en flash...'}};
x.onload=()=>{document.open();document.write(x.responseText);document.close()};
x.onerror=()=>{b.disabled=false;p.style.display='none';t.textContent='Erreur de transfert, réessayer.'};
const d=new FormData();d.append('firmware',i.files[0]);x.send(d);return false}
// ---- Équipements et registres (données de /data) ----
const FN={1:'Bobines',2:'Entrées TOR',3:'Maintien',4:'Entrée'},
EX={1:'fonction non supportée',2:'adresse de registre inexistante',3:'valeur refusée',4:"défaut de l'équipement",6:'équipement occupé'},
hx=(v,n)=>v.toString(16).toUpperCase().padStart(n,'0'),
ago=s=>s<0?'jamais':s<60?s+' s':s<3600?Math.floor(s/60)+' min':s<86400?Math.floor(s/3600)+' h':Math.floor(s/86400)+' j',
dur=s=>Math.floor(s/86400)+'j '+String(Math.floor(s/3600)%24).padStart(2,'0')+'h '+String(Math.floor(s/60)%60).padStart(2,'0')+'m '+String(s%60).padStart(2,'0')+'s',
tok='<input type="hidden" name="t" value="'+T+'">',
badge=(r,e)=>r==1?'<span class="b bok">Répond</span>':r==2?'<span class="b bex" title="L\'équipement répond mais refuse la requête : '+(EX[e]||'exception')+'">Exception '+hx(e,2)+'</span>':r==3?'<span class="b ber">Muet</span>':r==4?'<span class="b ber" title="Des octets sont arrivés mais aucune trame valide (CRC faux) : parasites, câblage, terminaison">Réponse abîmée</span>':'–',
dv=new DataView(new ArrayBuffer(4)),
FM={f:'Float32',fr:'Float32 inv.',u:'U32',s:'S32'},
pair=(h,l)=>fm=='u'?String((h<<16|l)>>>0):fm=='s'?String(h<<16|l):fm=='fr'?flt(l,h):flt(h,l),
det=(k,def,sum,body)=>'<details data-k="'+k+'"'+((k in ds?ds[k]:def)?' open':'')+'><summary>'+sum+'</summary>'+body+'</details>';
function flt(h,l){dv.setUint16(0,h);dv.setUint16(2,l);const f=dv.getFloat32(0),a=Math.abs(f);
if(!isFinite(f)||(!((h>>7)&255)&&f))return'';return a&&(a>=1e7||a<1e-3)?f.toExponential(3):f.toFixed(a>=1000?1:a>=10?2:4)}
function set(i,v){const e=$(i);if(e)e.textContent=v}
const Q=['q1','q2','q3','q4','q5'],ST={1:['q1','Répond'],2:['q3','Exception'],3:['q5','Muet'],4:['q4','Réponse abîmée']},
fr=n=>n.toLocaleString('fr-FR'),bar=(i,p,c)=>{const e=$(i);if(e){e.style.width=Math.max(0,Math.min(100,p))+'%';e.style.background='var(--'+c+')'}};
function toast(m,err){const t=$('toast');if(!t)return;t.textContent=m;t.className='show'+(err?' err':'');clearTimeout(t.h);t.h=setTimeout(()=>t.className=err?'err':'',3500)}
// ---- Profils : registres connus d'un modèle, affichés avec nom, unité et échelle ----
// g : groupes [titre, [[fonction, adresse, nom, format, réglage, options]]] ; fonction 0 = valeur calculée ;
// w : plages relues ; gap : silence minimal entre deux requêtes vers l'équipement (ms).
// Réglage (bobine ou registre de maintien modifiable depuis la page) : 1 = choix parmi les libellés du format,
// NUM(min, max, échelle, décimales, unité, pas) = valeur saisie. Options : wf (fonction d'écriture, 6 par défaut,
// 5 pour une bobine), warn (avertissement ajouté à la confirmation).
// Format : fonction (valeur du registre), tableau ou objet (libellés), SC(échelle, décimales, unité), ou sur
// 2 registres, mot de poids fort d'abord : FL(unité, décimales) en Float32, I32(échelle, décimales, unité) en
// entier signé 32 bits
const FL=(u,d)=>({w2:'f',u,d}),I32=(k,d,u)=>({w2:'i',k,d,u}),SC=(k,d,u)=>v=>(v*k).toFixed(d)+(u?' '+u:''),
NUM=(min,max,k,d,u,st)=>({t:'n',min,max,k,d,u,st:st||k}),HR=v=>v+' h',
MA=['Arrêt','Marche'],tC=v=>v<=-649||v>=3000?'sonde absente':(v/10).toFixed(1)+' °C',
PR={lg:{n:'PAC LG Therma V',w:[[1,0,4],[2,0,17],[3,0,10],[4,0,14],[4,16,9]],
h:"D'après la table Modbus LG des Therma V à RS485 intégré (9600 8N1). Valeurs relues toutes les 2,5 s tant que cette page est ouverte. Les réglages suivis de « Modifier » s'écrivent dans la PAC après confirmation ; elle refuse une consigne hors de ses limites d'installation.",g:[
['Fonctionnement',[[1,0,'Chauffage / rafraîchissement',MA,1],[3,0,'Mode demandé',{0:'Rafraîchissement',3:'Auto',4:'Chauffage'},1],
[4,1,'Groupe extérieur',["À l'arrêt",'Rafraîchit','Chauffe']],[2,3,'Compresseur',MA],[2,1,'Circulateur',MA],[2,4,'Dégivrage',['Non','En cours']],
[2,10,'Appoint électrique 1',MA],[2,11,'Appoint électrique 2',MA],[1,2,'Mode silencieux',MA,1],[4,0,'Défaut',v=>v?'CH'+String(v).padStart(2,'0'):'Aucun']]],
['Eau',[[4,3,'Départ (sortie PAC)',tC],[4,2,'Retour (entrée PAC)',tC],[4,8,'Débit',v=>(v/10).toFixed(1)+' L/min'],
[0,0,'Puissance thermique (calculée)',g=>{const q=g(4,8),o=g(4,3),i=g(4,2);return q&&o&&i&&o[0]>-649&&i[0]>-649?(q[0]/600*4.186*(o[0]-i[0])/10).toFixed(1)+' kW':'–'}],
[4,12,'Extérieur',tC],[4,7,'Ambiance circuit 1',tC],[4,5,'Ballon eau chaude',tC]]],
['Consignes',[[3,1,'Régulation sur',['Température de départ','Température de retour',"Température d'ambiance"]],[3,2,'Consigne circuit 1',tC,NUM(5,65,.1,1,'°C',.5)],
[1,1,'Eau chaude sanitaire',MA,1],[3,8,'Consigne eau chaude',tC,NUM(30,80,.1,1,'°C',.5)]]],
['Circuit frigorifique',[[4,24,'Compresseur',v=>v+' Hz ('+v*60+' tr/min)'],[4,22,'Haute pression',v=>(v/100).toFixed(2)+' bar'],
[4,23,'Basse pression',v=>(v/100).toFixed(2)+' bar'],[4,19,'Refoulement',tC],[4,18,'Aspiration',tC],[4,16,'Liquide',tC],
[4,20,'Entrée évaporateur',tC],[4,21,'Sortie évaporateur',tC]]]]},
wago:{n:'Compteur WAGO 879-3020',w:[[3,20482,30],[3,20512,24],[3,24576,73],[3,16384,52]],
h:"D'après le manuel WAGO 4PU / 4PS (879-3000, 879-3020) : valeurs Float32, mot de poids fort d'abord, lues par la fonction 03 (registres 0x5002 et 0x6000 et suivants). Réglages d'usine du compteur : adresse 1, 9600 bauds, parité paire. Valeurs relues toutes les 2,5 s tant que cette page est ouverte. Tarif, écran et codes OBIS se modifient après confirmation ; la liaison (adresse, vitesse, parité) reste en lecture seule, car la changer rendrait le compteur injoignable.",g:[
['Tensions',[[3,20482,'L1 – N',FL('V',1)],[3,20484,'L2 – N',FL('V',1)],[3,20486,'L3 – N',FL('V',1)],[3,20530,'L1 – L2',FL('V',1)],
[3,20534,'L2 – L3',FL('V',1)],[3,20532,'L1 – L3',FL('V',1)],[3,20488,'Fréquence',FL('Hz',2)]]],
['Courants',[[3,20492,'L1',FL('A',2)],[3,20494,'L2',FL('A',2)],[3,20496,'L3',FL('A',2)],[3,20522,'Facteur de puissance',FL('',3)],
[3,20524,'Facteur de puissance L1',FL('',3)],[3,20526,'Facteur de puissance L2',FL('',3)],[3,20528,'Facteur de puissance L3',FL('',3)]]],
['Puissances',[[3,20498,'Active totale',FL('kW',3)],[3,20500,'Active L1',FL('kW',3)],[3,20502,'Active L2',FL('kW',3)],[3,20504,'Active L3',FL('kW',3)],
[3,20506,'Réactive totale',FL('kvar',3)],[3,20514,'Apparente totale',FL('kVA',3)]]],
['Énergies',[[3,24576,'Bilan (import − export)',FL('kWh',2)],[3,24588,'Consommée (import)',FL('kWh',2)],[3,24600,'Injectée (export)',FL('kWh',2)],
[3,24578,'Tarif 1',FL('kWh',2)],[3,24580,'Tarif 2',FL('kWh',2)],[3,24612,'Réactive totale',FL('kvarh',2)]]],
['Réglages',[[3,24648,'Tarif actif',{1:'T1',2:'T2',3:'T3',4:'T4'},1,{warn:"L'énergie mesurée s'ajoutera au compteur de ce tarif. Si le tarif est commuté par les bornes 10 et 11 du compteur, n'utilisez pas ce réglage."}],
[3,16434,'Écran',{0:'Normal',1:'Retourné (180°)'},1],[3,16435,"Codes OBIS à l'écran",{0:'Masqués',1:'Affichés'},1],
[3,16387,'Adresse Modbus',v=>v],[3,16388,'Vitesse',{1:'300',2:'600',3:'1200',4:'2400',5:'4800',6:'9600',7:'19200',8:'38400',9:'57600',10:'115200'}],
[3,16401,'Parité',{1:'Paire',2:'Aucune',3:'Impaire'}]]]]},
growatt:{n:'Growatt SPF 6000 ES Plus',w:[[4,0,45],[4,45,44],[3,0,45]],gap:1000,
h:"D'après le protocole Growatt OffGrid Modbus RS485/RS232 RTU V0.14 des onduleurs hors réseau SPF : registres d'entrée (fonction 04) et de maintien (03), 9600 bauds 8N1. Le protocole demande au moins 850 ms entre deux requêtes et 45 registres au plus par requête : la fiche lit en trois requêtes, espacées d'une seconde. Les réglages se modifient après confirmation (fonction 06) ; Growatt recommande de suivre les préconisations du fabricant pour tout réglage. Paramètres de batterie, liaison et remises à zéro : non proposés.",g:[
['Fonctionnement',[[4,0,'État',{0:'Veille',1:'Décharge PV et réseau',2:'Décharge',3:'Défaut',4:'Mise à jour',5:'Charge PV',6:'Charge réseau',7:'Charge PV et réseau',
8:'Charge PV et réseau, bypass',9:'Charge PV et bypass',10:'Charge réseau et bypass',11:'Bypass',12:'Charge PV et décharge'}],
[4,40,'Défaut',v=>v?'Code '+v:'Aucun'],[4,41,'Avertissement',v=>v?'Code '+v:'Aucun'],[4,27,'Charge de la sortie',SC(.1,1,'%')],
[4,25,'Température onduleur',SC(.1,1,'°C')],[4,26,'Température DC-DC',SC(.1,1,'°C')],[4,81,'Ventilateur chargeur',SC(1,0,'%')],[4,82,'Ventilateur onduleur',SC(1,0,'%')]]],
['Batterie',[[4,18,'Charge (SOC)',SC(1,0,'%')],[4,17,'Tension',SC(.01,2,'V')],[4,77,'Puissance (+ décharge, − charge)',I32(.1,0,'W')],
[4,83,'Courant de charge',SC(.1,1,'A')],[4,68,'Courant de charge par le réseau',SC(.1,1,'A')]]],
['Panneaux solaires',[[4,1,'PV1 : tension',SC(.1,1,'V')],[4,3,'PV1 : puissance',I32(.1,0,'W')],[4,2,'PV2 : tension',SC(.1,1,'V')],[4,5,'PV2 : puissance',I32(.1,0,'W')],
[4,48,'PV1 : énergie du jour',I32(.1,1,'kWh')],[4,50,'PV1 : énergie totale',I32(.1,1,'kWh')],[4,52,'PV2 : énergie du jour',I32(.1,1,'kWh')],[4,54,'PV2 : énergie totale',I32(.1,1,'kWh')]]],
['Réseau et sortie',[[4,20,'Réseau : tension',SC(.1,1,'V')],[4,21,'Réseau : fréquence',SC(.01,2,'Hz')],[4,36,'Réseau : puissance absorbée',I32(.1,0,'W')],
[4,13,'Charge par le réseau',I32(.1,0,'W')],[4,22,'Sortie : tension',SC(.1,1,'V')],[4,23,'Sortie : fréquence',SC(.01,2,'Hz')],
[4,9,'Sortie : puissance active',I32(.1,0,'W')],[4,11,'Sortie : puissance apparente',I32(.1,0,'VA')],[4,34,'Sortie : courant',SC(.1,1,'A')]]],
['Énergies',[[4,85,'Consommée en sortie, jour',I32(.1,1,'kWh')],[4,87,'Consommée en sortie, total',I32(.1,1,'kWh')],[4,56,'Charge par le réseau, jour',I32(.1,1,'kWh')],
[4,58,'Charge par le réseau, total',I32(.1,1,'kWh')],[4,60,'Décharge batterie, jour',I32(.1,1,'kWh')],[4,62,'Décharge batterie, total',I32(.1,1,'kWh')],
[4,64,'Sortie alimentée par le réseau, jour',I32(.1,1,'kWh')],[4,66,'Sortie alimentée par le réseau, total',I32(.1,1,'kWh')]]],
['Réglages',[[3,1,'Priorité de la sortie',{0:"Batterie d'abord",1:"Solaire d'abord",2:"Réseau d'abord",3:"Solaire et réseau d'abord"},1],
[3,2,'Source de charge',{0:"Solaire d'abord",1:'Solaire et réseau',2:'Solaire seul'},1],
[3,3,'Sortie sur le réseau : début',HR,NUM(0,23,1,0,'h')],[3,4,'Sortie sur le réseau : fin',HR,NUM(0,23,1,0,'h')],
[3,5,'Charge par le réseau : début',HR,NUM(0,23,1,0,'h')],[3,6,'Charge par le réseau : fin',HR,NUM(0,23,1,0,'h')],
[3,8,'Entrée AC',{0:'APL, 90 à 280 V',1:'UPS, 170 à 280 V',2:'Groupe électrogène'},1],
[3,20,'Redémarrage après surcharge',{0:'Oui',1:'Non',2:'Bascule sur le réseau'},1],[3,21,'Redémarrage après surchauffe',{0:'Oui',1:'Non'},1],
[3,22,'Buzzer',{0:'Désactivé',1:'Activé'},1],
[3,34,'Courant de charge maximal',SC(1,0,'A'),NUM(0,180,1,0,'A'),{warn:'Ne dépassez pas le courant de charge admis par la batterie.'}],
[3,38,'Courant de charge maximal par le réseau',SC(1,0,'A'),NUM(0,100,1,0,'A'),{warn:'Ne dépassez pas le courant de charge admis par la batterie.'}]]]]}},
asked={},prOf=k=>PR[localStorage['mbpr'+k]];
let ED=null,PW=null;   // Réglage en cours de modification ({key, v}) ; écriture envoyée, en attente du résultat
// Ajouts et suppressions de lectures envoyés l'un après l'autre (l'ESP8266 accepte peu de connexions à la fois)
let pq=Promise.resolve();const post=(u,b)=>pq=pq.then(()=>fetch(u+'?j=1',{method:'POST',body:new URLSearchParams(b)})).catch(()=>null);
function profView(k,runs){const p=prOf(k);if(!p)return'';const m={};
runs.forEach(r=>r[4].forEach((x,i)=>m[r[1]+':'+(r[2]+i)]=[r[1]>2&&x>32767?x-65536:x,r[3],x]));
const g=(f,a)=>m[f+':'+a];
return'<div class="prof">'+p.g.map(([t,l])=>'<div><h4>'+t+'</h4><table class="kv">'+l.map(([f,a,n,fm,ed])=>{let v='–',c='';
if(!f)v=fm(g);else{const e=g(f,a),e2=fm.w2&&g(f,a+1);if(e&&(!fm.w2||e2)){
if(fm.w2){dv.setUint16(0,e[2]);dv.setUint16(2,e2[2]);const x=fm.w2=='f'?dv.getFloat32(0):dv.getInt32(0)*fm.k;v=isFinite(x)?x.toFixed(fm.d)+(fm.u?' '+fm.u:''):'–'}
else v=typeof fm=='function'?fm(e[0]):fm[e[0]]??e[0];if(Math.max(e[1],e2?e2[1]:0)>30)c=' class="o" title="Lu il y a '+ago(Math.max(e[1],e2?e2[1]:0))+'"'}}
return'<tr><td>'+n+'</td><td'+c+'>'+(ed?edCell(k+':'+f+':'+a,fm,ed,v,g(f,a)):v)+'</td></tr>'}).join('')+'</table></div>').join('')+'</div><div class="hint">'+p.h+'</div>'}
// Valeur d'un réglage : bouton Modifier, ou champ de saisie ; e = [valeur signée, âge, valeur brute] ou rien
function edCell(key,fm,ed,v,e){if(PW&&PW.key==key)return'<span class="b bex">Écriture…</span>';
if(!ED||ED.key!=key)return v+(e?'<button type="button" class="ed" data-ed="'+key+'">Modifier</button>':'');
const cur=ED.v!=null?ED.v:!e?'':ed.t=='n'?String(+(e[0]*ed.k).toFixed(ed.d)):String(e[2]);
return'<span class="edf">'+(ed.t=='n'?'<input type="number" data-edv min="'+ed.min+'" max="'+ed.max+'" step="'+ed.st+'" value="'+cur+'">'+(ed.u?'<small>'+ed.u+'</small>':'')
:'<select data-edv>'+Object.keys(fm).map(x=>'<option value="'+x+'"'+(x==cur?' selected':'')+'>'+fm[x]+'</option>').join('')+'</select>')+
'<button type="button" class="primary" data-ew>Écrire</button><button type="button" data-ec>Annuler</button></span>'}
// Fin de la saisie : le champ perd le focus, sinon la page ne serait plus redessinée (voir render)
function edClose(){ED=null;const a=document.activeElement;if(a&&a.dataset&&a.dataset.edv!=null)a.blur();if(last)render(last)}
// Écriture du réglage en cours de modification, après confirmation
function wr(){if(!ED)return;const[k,f,a]=ED.key.split(':').map(Number),p=prOf(k);let row;
if(p)p.g.forEach(([,l])=>l.forEach(r=>{if(r[0]==f&&r[1]==a&&r[4])row=r}));if(!row)return;
const[,,n,fm,ed,o]=row,i=document.querySelector('[data-edv]'),s=i?i.value:ED.v;let raw,lab;
if(ed.t=='n'){const x=parseFloat(String(s).replace(',','.'));
if(!isFinite(x)||x<ed.min||x>ed.max){toast('Valeur hors limites : de '+ed.min+' à '+ed.max+(ed.u?' '+ed.u:''),1);return}
raw=Math.round(x/ed.k);lab=(raw*ed.k).toFixed(ed.d)+(ed.u?' '+ed.u:'');if(raw<0)raw+=65536}
else{raw=+s;lab=fm[raw]??String(raw)}
if(!confirm('Écrire « '+lab+' » dans « '+n+' » (équipement '+k+') ?'+(o&&o.warn?'\n\n'+o.warn:'')))return;
edClose();
post('/regwrite',{t:T,slave:k,fn:f==1?5:o&&o.wf||6,addr:a,v:raw,gap:p.gap||0}).then(r=>{if(!r){toast('Erreur de communication avec la passerelle',1);return}
if(r.ok)return r.json().then(j=>{PW={id:j.id,key:k+':'+f+':'+a,n,lab,at:Date.now()};toast('Écriture envoyée');if(last)render(last);refresh()});
return r.text().then(t=>{const m=new DOMParser().parseFromString(t,'text/html').querySelector('.msg');toast(m?m.textContent:'Erreur '+r.status,1)})})}
// Plages du profil demandées en lecture une fois (relues par la passerelle tant que la page est ouverte)
function profWatch(d){d.dev.forEach(v=>{const k=v[0],p=prOf(k);if(p)p.w.forEach(([f,a,n])=>{const id=k+':'+f+':'+a+':'+n;
if(asked[id]||d.w.some(w=>w[1]==k&&w[2]==f&&w[3]==a&&w[4]==n))return;asked[id]=1;
post('/regwatch',{t:T,slave:k,fn:f,start:a,count:n,gap:p.gap||0}).then(r=>{if(!r)delete asked[id]})})})}   // Réseau coupé : redemandée
function render(d){const s=d.st,now=Date.now();
if(last&&d.up<last.up&&!$('rb')){const b=document.createElement('div');b.id='rb';b.className='msg ok';   // Nouveau jeton : boutons à recharger
b.innerHTML='La passerelle a redémarré. <a href="">Recharger la page</a> avant d\'utiliser un bouton ou d\'enregistrer un réglage.';
document.querySelector('main').prepend(b)}
last=d;
if(PW&&(d.wr&&d.wr[0]==PW.id&&d.wr[1]>2||now-PW.at>20000)){const st=d.wr&&d.wr[0]==PW.id?d.wr[1]:0;   // Résultat de l'écriture envoyée
toast(st==3?'« '+PW.n+' » : '+PW.lab+' écrit':'« '+PW.n+' » non modifié : '+(st==4?"refusé par l'équipement ("+(EX[d.wr[2]]||'exception '+hx(d.wr[2],2))+')':
st==5?'pas de réponse':st==6?'réponse abîmée':st==7?'bus indisponible':'résultat inconnu (la passerelle a redémarré ?)'),st!=3);PW=null}
if(pv&&now>pv[0])set('k1',((s[0]-pv[1])*1000/(now-pv[0])).toFixed(1));pv=[now,s[0]];set('k1d',fr(s[0])+' transmises depuis le démarrage');
const mp=$('mp');if(mp){mp.textContent='Modbus · '+(s[8]?s[8]+' client'+(s[8]>1?'s':''):'aucun client');$('md').className='dot'+(s[8]?' ok':'')}
const on=d.dev.filter(v=>(v[1]==1||v[1]==2)&&v[6]>=0&&v[6]<60).length,nd=d.dev.filter(v=>v[3]).length;
set('k2',on);set('k2s','/ '+nd);set('k2d',!nd?'Aucun équipement vu':on==nd?'Tous répondent':nd-on+' sans réponse récente');bar('k2b',nd?100*on/nd:0,on==nd?'q1':'q3');
const pc=x=>(x>=99.995?'100':x.toFixed(x>=99?2:1))+' %';
const rg=$('ring');if(rg){const x=s[0]?100*s[1]/s[0]:0,i=x>=99.5?0:x>=98?1:x>=90?2:x>=75?3:4,c=s[0]?'var(--'+Q[i]+')':'#555',f=Math.floor(x*10)/10;
rg.setAttribute('stroke-dasharray',3.519*x+' 352');rg.style.stroke=c;set('rv',s[0]?f==100?'100':f.toFixed(1):'–');
const l=$('rl');l.textContent=s[0]?['Excellent','Bon','Moyen','Médiocre','Mauvais'][i]:'En attente…';l.style.color=s[0]?c:'';
set('rn',s[0]?(s[0]>s[1]?fr(s[0]-s[1])+' sans réponse':'Aucun échec')+' sur '+fr(s[0])+' requêtes':'Aucune requête pour l\'instant')}
if($('k4')){if(d.et){set('k4t','Liaison Ethernet');set('k4u','Mb/s');set('k4',d.et);set('k4d',d.fd?'Câble, duplex intégral':'Câble, semi-duplex');bar('k4b',100,Q[0])}
else{const r=d.ri,i=r>=-60?0:r>=-70?1:r>=-80?2:4;set('k4t','Signal Wi-Fi');set('k4u','dBm');set('k4',r>0?'–':r);set('k4d',r>0?(d.ap?'Point d\'accès de secours seul':'Non connecté'):['Excellent','Bon','Moyen','','Faible'][i]);bar('k4b',r>0?0:2*(r+100),Q[i])}}
const jd=Math.floor(d.up/86400),hh=Math.floor(d.up/3600)%24,mm=Math.floor(d.up/60)%60;set('k5',jd||hh||mm);set('k5s',jd?'j '+hh+' h':hh?'h '+String(mm).padStart(2,'0'):'min');
set('cn',s[8]+' / '+s[9]);set('rq',s[0]);set('rs',s[1]);set('to',s[2]);set('rp',s[13]+' ('+s[14]+')');set('bz',s[3]);set('er',s[4]);set('bc',s[5]);
set('qu',s[6]+' ('+s[7]+') / '+s[10]);set('cr',s[15]);set('hp',d.hp+' octets');set('mb',d.mb+' octets');set('sk',d.sk+' octets');set('lp',(s[11]/1000).toFixed(1)+' ms (20 dernières s : '+(d.lr/1000).toFixed(1)+' ms)');set('ov',s[12]);set('up',dur(d.up));
scanning=d.sc[0];
const sc=scanning?'<div class="msg ok">Recherche en cours : adresse '+d.sc[1]+' (de '+d.sc[2]+' à '+d.sc[3]+'), '+d.sc[4]+' trouvé(s). <form class="inline" data-ajax method="post" action="/busstop">'+tok+'<button>Arrêter</button></form></div>':'';
const seen=d.dev.filter(v=>v[3]),mute=d.dev.filter(v=>!v[3]);   // Accueil : équipements qui ont déjà répondu
let h=sc+(seen.length?'<ul class="legend">'+seen.map(v=>{const t=ST[v[1]]||['muted','–'],c='var(--'+t[0]+')';
return'<li'+(v[1]==2?' title="L\'équipement répond mais refuse la requête : '+(EX[v[2]]||'exception')+'"':v[1]==4?' title="Des octets sont arrivés mais aucune trame valide (CRC faux) : parasites, câblage, terminaison"':'')+
'><span class="sw" style="background:'+c+';box-shadow:0 0 8px '+c+'"></span><b>Équipement '+v[0]+'</b><small>'+t[1]+(v[1]==2?' '+hx(v[2],2):'')+'</small><span class="m">'+
(v[4]?pc(100*v[3]/v[4]):'–')+(v[3]?' · '+v[5]+' ms':'')+' · '+(v[6]<0?'jamais vu':v[6]<2?'vu à l\'instant':'vu il y a '+ago(v[6]))+'</span></li>'}).join('')+'</ul>'
:'<div class="empty">Aucun équipement pour l\'instant. Ils apparaissent dès qu\'ils répondent à un client Modbus, ou avec la recherche de l\'onglet Diagnostic.</div>')+
(mute.length?'<div class="hint">Interrogée'+(mute.length>1?'s':'')+' sans réponse depuis le démarrage : adresse'+(mute.length>1?'s ':' ')+mute.map(v=>v[0]).join(', ')+
' (client mal réglé ou équipement absent, détail dans l\'onglet Diagnostic). Retirée'+(mute.length>1?'s':'')+' après 5&nbsp;min sans requête.</div>':'');
$('bus').innerHTML=h;
const dd=$('devd');if(dd){h=sc+(d.dev.length?'<div class="scroll"><table class="num"><tr><th>Adresse</th><th>Requêtes</th><th>Réponses</th><th title="Pas de réponse valide, même après répétition : le client reçoit 0x0B">Échecs</th><th title="Dernière réponse reçue abîmée (octets reçus, CRC faux)">dont abîmées</th><th title="Lectures répétées après une réponse abîmée / réussies à la répétition">Répétées / récupérées</th><th>Temps</th></tr>'+d.dev.map(v=>
'<tr><td><b>'+v[0]+'</b></td><td>'+v[4]+'</td><td>'+v[3]+'</td><td>'+v[7]+(v[4]&&v[7]?' <span class="neg">('+(100*v[7]/v[4]).toFixed(2)+' %)</span>':'')+'</td><td>'+v[8]+'</td><td>'+v[10]+' / '+v[11]+'</td><td>'+(v[3]?v[5]+' ms':'–')+'</td></tr>').join('')+'</table></div>'
:'<div class="empty">Aucun équipement.</div>');
if(d.ga&&d.ga.length){const ms=u=>(u/1000).toFixed(1)+' ms';
h+='<div style="margin-top:18px"></div>'+det('ga',0,'<b>Dernières réponses abîmées</b> <span class="neg">('+d.ga.length+', diagnostic)</span>','<div class="hint" style="margin:6px 0">'+
d.dev.filter(v=>v[9]).map(v=>'Équipement '+v[0]+' : plus long silence dans une réponse valide '+ms(v[9])).join(' · ')+
'</div><table class="num mono"><tr><th>Il y a</th><th>Éq.</th><th>Requête</th><th>Octets reçus / attendus</th><th>Morceaux</th><th>Plus long silence</th></tr>'+
d.ga.map(g=>'<tr><td>'+ago(g[0])+'</td><td>'+g[1]+'</td><td>'+(FN[g[2]]||'Fonction '+g[2])+' '+g[3]+(g[4]>1?' – '+(g[3]+g[4]-1):'')+'</td><td>'+g[6]+' / '+(g[5]||'?')+'</td><td>'+g[7]+'</td><td>'+(g[8]?ms(g[8]):'–')+'</td></tr>').join('')+'</table>'+
'<div class="hint">2 morceaux ou plus : l\'équipement a marqué une pause au milieu de sa réponse et la trame a été coupée. 1 morceau : octets perdus ou altérés (réception série, parasites, câblage).</div>')}
dd.innerHTML=h}
if(!d.reg)return;
if(sel&&d.rd.indexOf(sel)<0&&d.rd.length)sel=0;
const ch=$('chips');if(ch)ch.innerHTML=d.rd.length>1?'<button type="button" data-sel="0"'+(sel?'':' class="on"')+'>Tous</button>'+
d.rd.map(k=>'<button type="button" data-sel="'+k+'"'+(sel==k?' class="on"':'')+'>Équipement '+k+'</button>').join(''):'';
const by={};d.reg.forEach(r=>(by[r[0]]=by[r[0]]||[]).push(r));
profWatch(d);
h=Object.keys(by).length?'<div class="devs">'+Object.keys(by).map(k=>{const p=prOf(k),raw=by[k].map(r=>{
const v=r[4],a=r[2],n=v.length;let t='<table class="num mono">';
if(r[1]>2){t+='<tr><th>Reg.</th><th>Valeur</th><th>Hexa</th><th>'+FM[fm]+'</th></tr>';
v.forEach((x,i)=>{t+='<tr><td>'+(a+i)+'</td><td>'+x+(x>32767?' <span class="neg">('+(x-65536)+')</span>':'')+'</td><td>'+hx(x,4)+'</td><td class="f">'+(i%2==0&&i+1<n?pair(x,v[i+1]):'')+'</td></tr>'})}
else for(let i=0;i<n;i+=8)t+='<tr><td>'+(a+i)+'</td><td colspan="3">'+v.slice(i,i+8).join(' ')+'</td></tr>';
return '<div class="run">'+det(k+'-'+r[1]+'-'+a,1,'<b>'+FN[r[1]]+' '+a+(n>1?' – '+(a+n-1):'')+'</b> · '+n+' reg. · il y a '+(r[3]>=43200?'plus de 12 h':ago(r[3])),t+'</table>')+'</div>'}).join('');
return '<div class="dev'+(p?' wide':'')+'"><div class="dh"><h3>Équipement '+k+(p?' · '+p.n:'')+'</h3><select data-pr="'+k+'" title="Affichage des registres">'+
'<option value="">Registres bruts</option>'+Object.keys(PR).map(x=>'<option value="'+x+'"'+(p==PR[x]?' selected':'')+'>'+PR[x].n+'</option>').join('')+'</select></div>'+
(p?profView(k,by[k])+'<div class="run">'+det(k+'-raw',0,'<b>Registres bruts</b>',raw)+'</div>':raw)+'</div>'}).join('')+'</div>'
:'<div class="empty">Aucun registre lu pour l\'instant.</div>';
if(d.w.length)h+='<h3 style="margin-top:18px">Lectures demandées depuis cette page</h3>'+d.w.map(w=>'<div class="wl"><span>Équipement '+w[1]+' · '+FN[w[2]]+' '+w[3]+(w[4]>1?' – '+(w[3]+w[4]-1):'')+' '+badge(w[5],w[6])+
'</span><form data-ajax method="post" action="/regdel">'+tok+'<input type="hidden" name="i" value="'+w[0]+'"><button class="x" title="Ne plus lire">×</button></form></div>').join('');
const ae=document.activeElement;if(ae&&ae.dataset&&(ae.dataset.pr!=null||ae.dataset.edv!=null))return;   // Liste ou saisie en cours : pas de mise à jour
$('regs').innerHTML=h}
// Liaison avec la passerelle : 2 échecs de suite (ou 8 s sans réponse chacun) et la page l'indique
let fails=0;
function live(ok){fails=ok?0:fails+1;const o=$('offline');if(o)o.style.display=fails>1?'block':'none'}
// Onglet du navigateur caché : plus d'actualisation (ni de relecture des registres demandés), reprise au retour
function refresh(){clearTimeout(tm);if(!$('bus')||document.hidden)return;const ac=new AbortController(),to=setTimeout(()=>ac.abort(),8000);
fetch(tab=='reg'?'/data'+(sel?'?s='+sel:''):'/data?r=0',{signal:ac.signal}).then(r=>{if(!r.ok)throw 0;return r.json()}).then(d=>{live(1);render(d)},()=>live(0))
.finally(()=>{clearTimeout(to);clearTimeout(tm);tm=setTimeout(refresh,scanning?1000:2500)})}
document.addEventListener('visibilitychange',()=>{if(!document.hidden)refresh()});
document.addEventListener('submit',e=>{const f=e.target;if(!('ajax' in f.dataset))return;e.preventDefault();
fetch(f.action+'?j=1',{method:'POST',body:new URLSearchParams(new FormData(f))}).then(r=>{if(r.ok){const m=TM[new URL(f.action).pathname];if(m)toast(m);refresh();return}
return r.text().then(t=>{const m=new DOMParser().parseFromString(t,'text/html').querySelector('.msg');toast(m?m.textContent:'Erreur '+r.status,1)})})
.catch(()=>toast('Erreur de communication avec la passerelle',1))});
const TM={'/busscan':'Recherche lancée','/busstop':'Recherche arrêtée','/busclear':'Statistiques et registres effacés','/regwatch':'Lecture ajoutée','/regdel':'Lecture retirée'};
document.addEventListener('change',e=>{if(e.target.type=='file')set('fn',e.target.files.length?e.target.files[0].name:'Aucun fichier sélectionné')});
document.addEventListener('change',e=>{const k=e.target.dataset&&e.target.dataset.pr;if(k==null)return;const o=prOf(k);
if(e.target.value)localStorage['mbpr'+k]=e.target.value;else delete localStorage['mbpr'+k];
if(o&&last&&last.w)last.w.filter(w=>w[1]==k&&o.w.some(([f,a,n])=>w[2]==f&&w[3]==a&&w[4]==n)).forEach(w=>post('/regdel',{t:T,i:w[0]}));
Object.keys(asked).forEach(x=>{if(x.split(':')[0]==k)delete asked[x]});e.target.blur();pq.then(refresh)});
document.addEventListener('click',e=>{const b=e.target.closest('[data-ed],[data-ew],[data-ec]');if(!b)return;
if(b.dataset.ed){ED={key:b.dataset.ed,v:null};if(last)render(last);const i=document.querySelector('[data-edv]');if(i)i.focus()}
else if('ew' in b.dataset)wr();else edClose()});
document.addEventListener('input',e=>{if(ED&&e.target.dataset&&e.target.dataset.edv!=null)ED.v=e.target.value});
document.addEventListener('keydown',e=>{if(!ED||!e.target.dataset||e.target.dataset.edv==null)return;
if(e.key=='Enter'){e.preventDefault();wr()}else if(e.key=='Escape')edClose()});
document.addEventListener('toggle',e=>{const k=e.target.dataset&&e.target.dataset.k;if(k)ds[k]=e.target.open},true);
document.addEventListener('click',e=>{const c=e.target.closest('[data-sel]');if(!c)return;sel=+c.dataset.sel;localStorage.mbsel=sel;
const si=document.querySelector('input[name=slave]');if(sel&&si)si.value=sel;refresh()});
if($('fm')){$('fm').value=fm;$('fm').onchange=e=>{fm=e.target.value;localStorage.mbfm=fm;if(last)render(last)}}
if($('bus'))refresh();
)JS";

// ---------- Utilitaires ----------

static String htmlEscape(const char* s) {
  String out;
  out.reserve(strlen(s) + 8);
  for (; *s; s++) {
    switch (*s) {
      case '&':  out += F("&amp;");  break;
      case '<':  out += F("&lt;");   break;
      case '>':  out += F("&gt;");   break;
      case '"':  out += F("&quot;"); break;
      case '\'': out += F("&#39;");  break;
      default:   out += *s;
    }
  }
  return out;
}
static String htmlEscape(const String& s) { return htmlEscape(s.c_str()); }

static void jsonEscapeTo(String& out, const String& s) {
  for (char c : s) {
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if ((uint8_t)c < 0x20) out += ' ';
    else out += c;
  }
}

static String ipStr(uint32_t ip) { return IPAddress(ip).toString(); }

// Nom d'une broche tel qu'il est écrit sur la carte : « D1 (GPIO5) » ou « GPIO18 (broche 10) »
static String pinName(uint8_t gpio) {
  String n;
  for (const auto& p : DE_PINS)
    if (p.gpio == gpio) {
#if defined(ESP32)
      n = String(F("GPIO")) + gpio + F(" (broche ") + p.mark + ')';
#else
      n = String('D') + p.mark + F(" (GPIO") + gpio + ')';
#endif
      return n;
    }
  return String(F("GPIO")) + gpio;
}

static String uptimeStr() {
  uint32_t s = uptimeSec();
  char buf[32];
  snprintf(buf, sizeof(buf), "%uj %02uh %02um %02us", (unsigned)(s / 86400), (unsigned)(s / 3600 % 24),
           (unsigned)(s / 60 % 60), (unsigned)(s % 60));
  return buf;
}

static void scheduleRestart(uint32_t delayMs) {
  restartPending = true;
  restartSince = millis();
  restartDelay = delayMs;
}

// Requête arrivée par l'AP de secours (déjà protégé par le mot de passe WPA2)
static bool isApClient() {
  return netApActive() && server.client().localIP() == netApIP();
}

static bool isAuthenticated() {
  return isApClient() || server.authenticate(ADMIN_USER, config.adminPassword);
}

// Sur le réseau local, la page est protégée par une authentification (admin / mot de passe admin)
static bool checkAuth() {
  if (isAuthenticated()) return true;
  server.requestAuthentication(BASIC_AUTH, "Passerelle Modbus");
  return false;
}

static void tableRow(String& h, const __FlashStringHelper* name, const String& value, const char* id = nullptr) {
  h += F("<tr><td>");
  h += name;
  h += F("</td><td");
  if (id) { h += F(" id=\""); h += id; h += '"'; }
  h += '>';
  h += value;
  h += F("</td></tr>");
}

static void pageHeader(String& h) {
  h += F("<!DOCTYPE html><html lang=\"fr\"><head><meta charset=\"utf-8\">"
         "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"><meta name=\"color-scheme\" content=\"dark\">"
         "<title>");
  h += htmlEscape(gatewayName());
  h += F("</title><link rel=\"stylesheet\" href=\"/s.css?v=");
  h += assetTag;
  h += F("\"></head><body><header><div class=\"logo\"><svg viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"#06231f\" "
         "stroke-width=\"2.2\" stroke-linecap=\"round\" stroke-linejoin=\"round\"><path d=\"M4 8h15l-4-4\"/><path d=\"M20 16H5l4 4\"/></svg></div>"
         "<div><h1>");
  h += htmlEscape(gatewayName());
  h += F("</h1><div class=\"sub\">");
  h += netConnected() ? netLocalIP().toString() : netApIP().toString();
  h += F(" &middot; TCP &#8644; RTU</div></div><div class=\"pills\"><div class=\"pill\"><span class=\"dot ");
  if (netEthernet()) {
    h += F("ok\"></span>Ethernet");
  } else if (netConnected()) {
    h += F("ok\"></span>");
    h += htmlEscape(WiFi.SSID());
  } else {
    h += netApActive() ? F("warn\"></span>AP de secours") : F("bad\"></span>Hors réseau");
  }
  h += F("</div><div class=\"pill\"><span id=\"md\" class=\"dot");   // Clients Modbus TCP (mis à jour par la page)
  const uint8_t n = safeMode ? 0 : tcpClientCount();
  if (n) h += F(" ok");
  h += F("\"></span><span id=\"mp\">Modbus &middot; ");
  if (safeMode) h += F("désactivé");
  else if (!n) h += F("aucun client");
  else { h += n; h += n > 1 ? F(" clients") : F(" client"); }
  h += F("</span></div></div></header><main data-t=\"");
  h += token;
  h += F("\">");
}

static void pageFooter(String& h) {
  h += F("<footer>Passerelle Modbus TCP &#8644; RTU &middot; v" FW_VERSION " &middot; " BOARD_NAME " + RS485</footer>"
         "<div id=\"toast\" role=\"status\"></div><script src=\"/a.js?v=");
  h += assetTag;
  h += F("\"></script></main></body></html>");
}

static void sendMessagePage(const String& msg, bool ok, const String& extra = "") {
  String h;
  h.reserve(1200 + msg.length() + extra.length());
  pageHeader(h);
  h += ok ? F("<div class=\"msg ok\">") : F("<div class=\"msg err\">");
  h += msg;
  h += F("</div>");
  h += extra;
  h += F("<p><a href=\"/\">Retour</a></p></main></body></html>");
  server.send(ok ? 200 : 400, F("text/html; charset=utf-8"), h);
}

// ---------- Envoi des réponses sans arrêter la passerelle ----------
// Le tampon d'envoi TCP du cœur ESP8266 ne fait que 1 072 octets (lwIP « faible mémoire »). Écrire plus
// d'un coup oblige le cœur à attendre les accusés de réception du navigateur, boucle principale arrêtée :
// quelques dizaines de ms d'habitude, plus d'une seconde si un paquet Wi-Fi se perd (2,1 s mesurées sous
// forte charge web). Ici on n'écrit que ce qui tient dans la place libre et, en attendant qu'elle se
// libère, on continue de servir le bus RS485 et les clients Modbus TCP.

static const size_t   SEND_PIECE_MIN = 512;    // Morceau minimal (sauf la fin) : peu de paquets en vol
static const size_t   CHUNK_OVERHEAD = 8;      // Encadrement HTTP d'un morceau : "xxx\r\n" ... "\r\n"
static const uint32_t SEND_STALL_MS  = 5000;   // Abandon si le navigateur n'accuse plus réception (comme le cœur)

#if defined(ESP32)
// ESP32 : tampon d'envoi TCP de 5,7 Ko et pile réseau dans sa propre tâche. La place libre n'est pas connue :
// les morceaux sont écrits directement (l'écriture n'attend que si le tampon est plein).
static size_t sendRoom() { return 1460; }
#else
static size_t sendRoom() {
  return (size_t)std::max(0, server.client().availableForWrite());
}
#endif

// Attend que le tampon d'envoi ait la place voulue, en servant la passerelle ; false si la connexion est perdue.
// Navigateur qui n'accuse plus réception : la connexion est fermée, pour que la suite de la réponse
// échoue aussitôt au lieu d'attendre SEND_STALL_MS à chaque morceau (page et réseau figés sinon).
static bool waitRoom(size_t need) {
  WiFiClient& c = server.client();
  const uint32_t t0 = millis();
  while (sendRoom() < need) {
    if (!c.connected()) return false;
    if (millis() - t0 > SEND_STALL_MS) {
      c.stop();
      return false;
    }
    if (!safeMode) gatewayLoop();   // Ne touche pas au serveur web : pas de réentrance
    yield();                        // lwIP traite les accusés de réception
  }
  return true;
}

// Envoie len octets (en RAM ou en flash) de la réponse en cours ; false si la connexion est perdue
static bool sendPieces(PGM_P p, size_t len) {
  while (len) {
    if (!waitRoom(std::min(len + CHUNK_OVERHEAD, SEND_PIECE_MIN))) return false;
    const size_t n = std::min(len, sendRoom() - CHUNK_OVERHEAD);   // sendRoom() > CHUNK_OVERHEAD ici
    server.sendContent_P(p, n);
    p += n;
    len -= n;
  }
  return true;
}

// Réponses envoyées en morceaux : le texte est accumulé dans h puis envoyé par blocs d'environ 1,5 Ko,
// la réponse complète n'est jamais entièrement en mémoire.
static void beginChunked(String& h, bool json = false) {
  h.reserve(1700);
  server.sendHeader(F("Cache-Control"), F("no-store"));
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, json ? F("application/json") : F("text/html; charset=utf-8"), "");
}

// true si h a été envoyé : la passerelle a pu tourner entre-temps (tables d'équipements et de registres modifiées)
static bool flush(String& h, bool force = false) {
  if (!h.length() || (!force && h.length() < 1400)) return false;
  sendPieces(h.c_str(), h.length());
  h = "";   // La capacité réservée est conservée
  return true;
}

static void endChunked(String& h) {
  flush(h, true);
  waitRoom(CHUNK_OVERHEAD);
  server.sendContent("");   // Fin de la réponse
}

// Vérifie le jeton anti-CSRF d'un formulaire
static bool checkToken() {
  if (server.arg("t") == token) return true;
  sendMessagePage(F("Page expirée (la passerelle a redémarré). Rechargez la page et recommencez."), false);
  return false;
}

static void tokenField(String& h) {
  h += F("<input type=\"hidden\" name=\"t\" value=\"");
  h += token;
  h += F("\">");
}

// Fin d'une action : 204 pour la page (requête en arrière-plan, ?j=1), sinon retour à la page
static void actionDone() {
  if (server.hasArg("j")) {
    server.send(204);
  } else {
    server.sendHeader(F("Location"), F("/"));
    server.send(303);
  }
}

// ---------- Pages ----------

static void otaAndMaintenance(String& h);

static void handleRoot() {
  if (!checkAuth()) return;
  String h;
  beginChunked(h);
  pageHeader(h);

  if (safeMode) {   // Page réduite : rien qui dépende de la partie Modbus
    h += F("<div class=\"msg err\"><b>Mode sans échec</b>&nbsp;: la passerelle a redémarré plusieurs fois de suite "
           "sur une erreur. Le Modbus est désactivé. Installez un firmware corrigé ci-dessous, ou redémarrez pour réessayer.</div>"
           "<p class=\"hint\">Firmware actuel&nbsp;: v" FW_VERSION " (" __DATE__ " " __TIME__ "). Dernier démarrage&nbsp;: ");
    h += bootInfo;
    h += F(". Mémoire libre&nbsp;: ");
    h += ESP.getFreeHeap();
    h += F(" octets.</p>");
    otaAndMaintenance(h);
    pageFooter(h);
    endChunked(h);
    return;
  }

  watchRefresh();   // Lectures demandées depuis la page : valeurs fraîches

  // Onglets (affichés par le navigateur : la page reste une seule requête)
  h += F("<div id=\"offline\">Passerelle injoignable &mdash; nouvelle tentative&hellip;</div>"
         "<nav class=\"tabs\" role=\"tablist\"><button role=\"tab\" data-t=\"etat\">Accueil</button><button role=\"tab\" data-t=\"reg\">Registres</button>"
         "<button role=\"tab\" data-t=\"diag\">Diagnostic</button><button role=\"tab\" data-t=\"cfg\">Réglages</button></nav>");

  // Accueil : l'essentiel, mis à jour en direct
  h += F("<div class=\"tab\" id=\"t-etat\"><div class=\"grid hero\"><section class=\"card gauge\"><h2>Réussite des requêtes</h2>"
         "<svg viewBox=\"0 0 140 140\" aria-hidden=\"true\"><circle cx=\"70\" cy=\"70\" r=\"56\" fill=\"none\" stroke=\"rgba(255,255,255,.07)\" stroke-width=\"12\"/>"
         "<circle id=\"ring\" cx=\"70\" cy=\"70\" r=\"56\" fill=\"none\" stroke=\"#555\" stroke-width=\"12\" stroke-linecap=\"round\" "
         "stroke-dasharray=\"0 352\" transform=\"rotate(-90 70 70)\"/>"
         "<text x=\"70\" y=\"78\" text-anchor=\"middle\" class=\"big\" id=\"rv\">&ndash;</text>"
         "<text x=\"70\" y=\"100\" text-anchor=\"middle\" class=\"small\">%</text></svg>"
         "<div class=\"glab\" id=\"rl\">En attente&hellip;</div><div class=\"note\" id=\"rn\">&nbsp;</div></section>"
         "<div class=\"grid g4\">"
         "<div class=\"card metric\"><div class=\"k\"><svg class=\"ico\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\">"
         "<rect x=\"3\" y=\"4\" width=\"18\" height=\"7\" rx=\"2\"/><rect x=\"3\" y=\"13\" width=\"18\" height=\"7\" rx=\"2\"/><path d=\"M7 7.5h.01M7 16.5h.01\"/></svg>"
         "Équipements en ligne</div><div class=\"v\"><span id=\"k2\">&ndash;</span><small id=\"k2s\"></small></div>"
         "<div class=\"d\" id=\"k2d\">&nbsp;</div><div class=\"mbar\"><i id=\"k2b\"></i></div></div>"
         "<div class=\"card metric\"><div class=\"k\"><svg class=\"ico\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linecap=\"round\">");
  const bool eth = netEthernet();
  h += eth ? F("<rect x=\"4\" y=\"3\" width=\"16\" height=\"13\" rx=\"2\"/><path d=\"M8 16v5h8v-5M9 7v3M12 7v3M15 7v3\"/></svg>"
               "<span id=\"k4t\">Liaison Ethernet</span></div><div class=\"v\"><span id=\"k4\">&ndash;</span><small id=\"k4u\">Mb/s</small></div>")
           : F("<path d=\"M2 8.8a15 15 0 0 1 20 0M5 12.4a10 10 0 0 1 14 0M8.5 15.9a5 5 0 0 1 7 0M12 19.5h.01\"/></svg>"
               "<span id=\"k4t\">Signal Wi-Fi</span></div><div class=\"v\"><span id=\"k4\">&ndash;</span><small id=\"k4u\">dBm</small></div>");
  h += F("<div class=\"d\" id=\"k4d\">&nbsp;</div><div class=\"mbar\"><i id=\"k4b\"></i></div></div>"
         "<div class=\"card metric\"><div class=\"k\"><svg class=\"ico\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linecap=\"round\" stroke-linejoin=\"round\">"
         "<path d=\"M3 12h4l3-8 4 16 3-8h4\"/></svg>"
         "Requêtes Modbus</div><div class=\"v\"><span id=\"k1\">&ndash;</span><small>/ s</small></div>"
         "<div class=\"d\" id=\"k1d\">&nbsp;</div></div>"
         "<div class=\"card metric\"><div class=\"k\"><svg class=\"ico\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linecap=\"round\">"
         "<circle cx=\"12\" cy=\"12\" r=\"9\"/><path d=\"M12 7v5l3 2\"/></svg>"
         "En marche depuis</div><div class=\"v\"><span id=\"k5\">&ndash;</span><small id=\"k5s\"></small></div>"
         "<div class=\"d\">Démarrage&nbsp;: ");
  h += bootInfo;
  h += F("</div></div></div></div>"
         "<div class=\"grid g2c\"><section class=\"card\"><h2>Équipements RS485</h2>"
         "<div id=\"bus\"><div class=\"empty\">Chargement&hellip;</div></div></section>"
         "<section class=\"card\"><h2>Connexion</h2><table class=\"kv\">");
#if BOARD_HAS_ETHERNET
  {
    String e = netEthernetState();
    if (eth) e += String(F(", ")) + netEthernetSpeed() + (netEthernetFullDuplex() ? F("&nbsp;Mb/s") : F("&nbsp;Mb/s semi-duplex"));
    tableRow(h, F("Ethernet"), e);
  }
#endif
  if (netWifiConnected()) tableRow(h, F("Wi-Fi"), htmlEscape(WiFi.SSID()));
  else if (!config.ssid[0]) tableRow(h, F("Wi-Fi"), F("Aucun réseau configuré"));
  else tableRow(h, F("Wi-Fi"), String(eth ? F("En réserve (") : F("Non connecté (")) + htmlEscape(config.ssid) + ')');
  if (netConnected()) tableRow(h, F("Adresse IP"), netLocalIP().toString() + (config.dhcp ? F(" (DHCP)") : F(" (fixe)")));
  if (netApActive()) tableRow(h, F("AP de secours"), String(netApName()) + " &ndash; " + netApIP().toString());
  tableRow(h, F("Nom d'hôte"), gatewayHostname());
  tableRow(h, F("Liaison RTU"), String(config.baud) + " bauds, " + serialFormatName(config.serialFormat) +
                                (config.rs485De ? String(F(", DE/RE sur ")) + pinName(config.rs485De) : String()));
  tableRow(h, F("Clients Modbus TCP"), String(tcpClientCount()) + F(" / ") + TCP_MAX_CLIENTS, "cn");
  tableRow(h, F("Firmware"), F("v" FW_VERSION));
  h += F("</table></section></div></div>");
  flush(h);

  // Diagnostic : compteurs, système, détail par équipement, outils du bus
  h += F("<div class=\"tab\" id=\"t-diag\"><div class=\"grid g2c\"><section class=\"card\"><h2>Trafic Modbus</h2><table class=\"kv\">");
  tableRow(h, F("Requêtes transmises"), String(stats.requests), "rq");
  tableRow(h, F("Réponses"), String(stats.responses), "rs");
  tableRow(h, F("Échecs (pas de réponse)"), String(stats.timeouts), "to");
  tableRow(h, F("Lectures répétées (récupérées)"), String(stats.retries) + F(" (") + String(stats.recovered) + ')', "rp");
  tableRow(h, F("Refus (occupé)"), String(stats.busy), "bz");
  tableRow(h, F("Erreurs"), String(stats.errors), "er");
  tableRow(h, F("Diffusions"), String(stats.broadcasts), "bc");
  tableRow(h, F("File d'attente (max)"), String(queueLength()) + F(" (") + stats.queueMax + F(") / ") + QUEUE_SIZE, "qu");
  tableRow(h, F("Connexions refusées"), String(stats.connRefused), "cr");
  h += F("</table></section><section class=\"card\"><h2>Système</h2><table class=\"kv\">");
  tableRow(h, F("Mémoire libre"), String(ESP.getFreeHeap()) + F(" octets"), "hp");
  tableRow(h, F("Plus grand bloc libre"), String(boardMaxBlock()) + F(" octets"), "mb");
  tableRow(h, F("Pile libre au plus bas"), String(boardStackFree()) + F(" octets"), "sk");
  tableRow(h, F("Boucle la plus lente"), F("&hellip;"), "lp");
  tableRow(h, F("Débordements série"), String(stats.serialOverflows), "ov");
  tableRow(h, F("En marche depuis"), uptimeStr(), "up");
  tableRow(h, F("Dernier démarrage"), bootInfo);
  tableRow(h, F("Firmware"), F("v" FW_VERSION " pour " BOARD_NAME " (" __DATE__ ")"));
  h += F("</table></section></div><section class=\"card\"><h2>Détail par équipement</h2>"
         "<div id=\"devd\"><div class=\"empty\">Chargement&hellip;</div></div>"
         "<h3 style=\"margin-top:18px\">Rechercher des équipements</h3><form class=\"line\" data-ajax method=\"post\" action=\"/busscan\">");
  tokenField(h);
  h += F("<span>Adresses de</span><input type=\"number\" name=\"from\" min=\"1\" max=\"247\" value=\"");
  h += scanFrom;
  h += F("\"><span>à</span><input type=\"number\" name=\"to\" min=\"1\" max=\"247\" value=\"");
  h += scanTo;
  h += F("\"><button>Rechercher</button></form>"
         "<div class=\"hint\">Lit le registre 0 à chaque adresse, sans rien modifier (environ 1&nbsp;s par adresse sans équipement). "
         "Les clients Modbus TCP restent servis pendant la recherche.</div>"
         "<form class=\"line\" data-ajax method=\"post\" action=\"/busclear\">");
  tokenField(h);
  h += F("<button>Effacer les statistiques et les registres</button></form></section></div>");

  // Registres (remplis par la page) et lecture à la demande
  if (!readSlave)
    for (const auto& s : slaves)
      if (s.addr && s.responses && (!readSlave || s.addr < readSlave)) readSlave = s.addr;
  const uint8_t slave = readSlave ? readSlave : 1;
  uint16_t firstReg = 0;
  for (uint16_t i = 0; i < regCount; i++)
    if (regs[i].slave == slave && regs[i].fn == 3) { firstReg = regs[i].addr; break; }
  h += F("<div class=\"tab\" id=\"t-reg\"><section class=\"card\" style=\"margin-bottom:16px\"><h2>Registres</h2>"
         "<div class=\"rbar\"><div id=\"chips\" class=\"chips\"></div><label class=\"fm\">Paires de registres "
         "<select id=\"fm\"><option value=\"f\">Float32</option><option value=\"fr\">Float32, mots inversés</option>"
         "<option value=\"u\">Entier 32 bits</option><option value=\"s\">Entier 32 bits signé</option></select></label></div>"
         "<div id=\"regs\"><div class=\"empty\">Chargement&hellip;</div></div>"
         "<h3 style=\"margin-top:18px\">Lire des registres</h3><form class=\"line\" data-ajax method=\"post\" action=\"/regwatch\">");
  tokenField(h);
  h += F("<span>Équipement</span><input type=\"number\" name=\"slave\" min=\"1\" max=\"247\" value=\"");
  h += slave;
  h += F("\"><select name=\"fn\"><option value=\"3\">Maintien (03)</option><option value=\"4\">Entrée (04)</option>"
         "<option value=\"1\">Bobines (01)</option><option value=\"2\">Entrées TOR (02)</option></select>"
         "<span>adresse</span><input type=\"number\" name=\"start\" min=\"0\" max=\"65535\" value=\"");
  h += firstReg;
  h += F("\"><span>nombre</span><input type=\"number\" name=\"count\" min=\"1\" max=\"125\" value=\"10\"><button>Lire</button></form>"
         "<div class=\"hint\">Lecture seule, relue toutes les 2,5&nbsp;s tant que cette page est ouverte (");
  h += WATCH_MAX;
  h += F(" lectures au plus, 125 registres chacune). Les registres lus par vos clients Modbus s'affichent aussi, sans requête "
         "supplémentaire sur le bus (");
  h += REG_SLOTS;
  h += F(" registres mémorisés au plus, partagés entre les équipements). Adresses à partir de 0 (registre 40001 = maintien 0). "
         "Float32&nbsp;: paire de registres, mot de poids fort d'abord.</div></section></div>");
  flush(h);

  // Configuration
  h += F("<div class=\"tab\" id=\"t-cfg\"><form method=\"post\" action=\"/save\" class=\"grid g2c\">");
  tokenField(h);
  h += F("<section class=\"card\"><h2>Wi-Fi</h2>"
         "<label>Réseau (SSID)</label><input name=\"ssid\" maxlength=\"32\" value=\"");
  h += htmlEscape(config.ssid);
  h += F("\"><button type=\"button\" id=\"sb\" onclick=\"scan()\" style=\"margin-top:8px\">Rechercher les réseaux</button><div id=\"nets\"></div>"
         "<label>Mot de passe Wi-Fi</label><input type=\"password\" name=\"pass\" maxlength=\"64\" autocomplete=\"new-password\" placeholder=\"inchangé si vide\">"
         "<div class=\"hint\">Si le SSID change et que le mot de passe est vide, le réseau est considéré comme ouvert. "
#if BOARD_HAS_ETHERNET
         "SSID vide&nbsp;: Ethernet seul (sans câble, la passerelle ouvre son point d'accès).</div></section>");
#else
         "SSID vide&nbsp;: la passerelle reste en mode point d'accès.</div></section>");
#endif

  h += F("<section class=\"card\"><h2>Adresse IP</h2><div class=\"row\">"
         "<label><input type=\"radio\" name=\"dhcp\" value=\"1\"");
  if (config.dhcp) h += F(" checked");
  h += F("> DHCP</label><label><input type=\"radio\" name=\"dhcp\" value=\"0\"");
  if (!config.dhcp) h += F(" checked");
  h += F("> Statique</label></div><div id=\"st\">"
         "<label>Adresse IP</label><input name=\"ip\" value=\"");
  h += ipStr(config.ip);
  h += F("\"><label>Passerelle</label><input name=\"gw\" value=\"");
  h += ipStr(config.gateway);
  h += F("\"><label>Masque</label><input name=\"mask\" value=\"");
  h += ipStr(config.subnet);
  h += F("\"><label>DNS</label><input name=\"dns\" value=\"");
  h += ipStr(config.dns);
  h += F("\"></div>"
#if BOARD_HAS_ETHERNET
         "<div class=\"hint\">Réglages communs à l'Ethernet et au Wi-Fi&nbsp;: un seul est actif à la fois, l'Ethernet "
         "en priorité. En DHCP, l'adresse change quand la passerelle passe de l'un à l'autre (adresses MAC différentes)&nbsp;: "
         "une adresse statique, ou une réservation DHCP pour chacune, garde la passerelle joignable.</div>"
#endif
         "</section>");
  flush(h);

  h += F("<section class=\"card\"><h2>Modbus RTU</h2><label>Vitesse (bauds)</label><select name=\"baud\">");
  for (size_t i = 0; i < BAUD_RATES_COUNT; i++) {
    h += F("<option");
    if (BAUD_RATES[i] == config.baud) h += F(" selected");
    h += '>';
    h += BAUD_RATES[i];
    h += F("</option>");
  }
  h += F("</select><label>Format</label><select name=\"fmt\">");
  for (uint8_t f = 0; f < FMT_COUNT; f++) {
    h += F("<option value=\"");
    h += f;
    h += '"';
    if (f == config.serialFormat) h += F(" selected");
    h += '>';
    h += serialFormatName(f);
    h += F("</option>");
  }
  h += F("</select><label>Commande de direction (DE/RE)</label><select name=\"de\"><option value=\"0\">Aucune "
         "(module à direction automatique)</option>");
  bool listed = !config.rs485De;
  for (const auto& p : DE_PINS) {
    if (p.gpio == RS485_RX_PIN || p.gpio == RS485_TX_PIN) continue;
    h += F("<option value=\"");
    h += p.gpio;
    h += '"';
    if (p.gpio == config.rs485De) { h += F(" selected"); listed = true; }
    h += '>';
    h += pinName(p.gpio);
    h += F("</option>");
  }
  if (!listed) {   // Broche de l'option de compilation RS485_DE_PIN, hors de la liste
    h += F("<option selected value=\"");
    h += config.rs485De;
    h += F("\">");
    h += pinName(config.rs485De);
    h += F("</option>");
  }
#if defined(ESP32)
  h += F("</select><div class=\"hint\">RX = GPIO" BOARD_STR(RS485_RX_PIN) ", TX = GPIO" BOARD_STR(RS485_TX_PIN) ". "
         "Broches proposées pour DE/RE&nbsp;: libres sur le connecteur, sauf avec la caméra.");
#else
  h += F("</select><div class=\"hint\">RX = D6 (GPIO12), TX = D5 (GPIO14).");
#endif
  h += F(" Module à broches DE et RE (MAX485, MAX3485&hellip;)&nbsp;: reliez-les ensemble à la broche choisie, qui "
         "passe au niveau haut pendant l'émission. Port Modbus TCP&nbsp;: 502.</div></section>");

  h += F("<section class=\"card\"><h2>Passerelle</h2><label>Nom</label><input name=\"name\" maxlength=\"32\" "
         "placeholder=\"Passerelle Modbus\" value=\"");
  h += htmlEscape(config.name);
  h += F("\"><div class=\"hint\">Affiché en haut de la page et dans l'onglet du navigateur. Donne aussi le nom de la "
         "passerelle sur le réseau (nom d'hôte&nbsp;: <b>");
  h += gatewayHostname();
  h += F("</b>).</div><label>Nouveau mot de passe administrateur</label><input type=\"password\" name=\"admin\" maxlength=\"32\" autocomplete=\"new-password\" placeholder=\"inchangé si vide\">"
         "<div class=\"hint\">8 caractères minimum. Sert pour l'AP de secours (<b>");
  h += netApName();
  h += F("</b>) et pour cette page depuis le réseau local (utilisateur <b>admin</b>).</div></section>"
         "<div class=\"wide\"><button class=\"primary\">Enregistrer et redémarrer</button></div></form>");

  otaAndMaintenance(h);
  h += F("</div>");
  pageFooter(h);
  endChunked(h);
}

// Mise à jour OTA et maintenance (aussi sur la page du mode sans échec)
static void otaAndMaintenance(String& h) {
  // Mise à jour OTA (jeton dans l'URL : il doit être lu avant la réception du fichier)
  h += F("<div class=\"grid g2c top\"><section class=\"card\"><h2>Mise à jour du firmware (OTA)</h2>"
         "<form method=\"post\" action=\"/update?t=");
  h += token;
  h += F("\" enctype=\"multipart/form-data\" onsubmit=\"return upl(this)\">"
         "<div class=\"hint\">Fichier <b>" BOARD_OTA_FILES "</b> d'une "
         "<a href=\"https://github.com/AlexandreLuce/ModbusTCPgateway/releases/latest\" target=\"_blank\" rel=\"noopener\">release</a>, "
         "ou généré par PlatformIO. La configuration est conservée.</div>"
         "<div class=\"file\"><label for=\"fw\">Choisir un fichier&hellip;</label><input type=\"file\" id=\"fw\" name=\"firmware\" accept=\".bin,.gz\">"
         "<span class=\"fn\" id=\"fn\">Aucun fichier sélectionné</span></div>"
         "<div class=\"actions\"><button class=\"primary\">Installer la mise à jour</button></div>"
         "<progress id=\"pr\" max=\"100\" value=\"0\"></progress><div class=\"hint\" id=\"pt\">Firmware actuel&nbsp;: ");
  h += ESP.getSketchSize() / 1024;
  h += F("&nbsp;Ko, place disponible&nbsp;: ");
  h += ESP.getFreeSketchSpace() / 1024;
  h += F("&nbsp;Ko.</div></form></section>");

  h += F("<section class=\"card\"><h2>Maintenance</h2><div class=\"actions\"><form class=\"inline\" method=\"post\" action=\"/reboot\">");
  tokenField(h);
  h += F("<button>Redémarrer</button></form>"
         "<form class=\"inline\" method=\"post\" action=\"/factory\" onsubmit=\"return confirm('Revenir aux réglages par défaut ?')\">");
  tokenField(h);
  h += F("<button class=\"danger\">Réglages par défaut</button></form></div></section></div>");
}

// Données en direct pour la page (JSON compact, voir render() dans le JS) :
// st = compteurs, sc = recherche, dev = équipements, reg = plages de registres consécutifs, w = lectures demandées
static void handleData() {
  if (!checkAuth()) return;
  const bool withRegs = server.arg("r") != "0";   // r=0 : onglet Registres fermé, rien à relire ni à envoyer
  if (withRegs) watchRefresh();                    // L'onglet est ouvert : relit les registres demandés
  const uint32_t now = uptimeSec();
  String h;
  beginChunked(h, true);

  h += F("{\"up\":");
  h += now;
  h += F(",\"ri\":");
  h += netWifiConnected() ? WiFi.RSSI() : 31;   // 31 : pas de Wi-Fi (valeur de l'ESP8266 hors connexion)
  if (netEthernet()) {
    h += F(",\"et\":");
    h += netEthernetSpeed();
    h += F(",\"fd\":");
    h += netEthernetFullDuplex() ? 1 : 0;
  }
  if (netApActive()) h += F(",\"ap\":1");
  h += F(",\"hp\":");
  h += ESP.getFreeHeap();
  h += F(",\"mb\":");
  h += boardMaxBlock();
  h += F(",\"sk\":");
  h += boardStackFree();   // Marge de pile minimale depuis le démarrage
  h += F(",\"lr\":");
  h += safeMode ? 0 : loopRecentMaxUs();
  const uint64_t st[] = {stats.requests, stats.responses, stats.timeouts, stats.busy, stats.errors, stats.broadcasts,
                         queueLength(), stats.queueMax, tcpClientCount(), TCP_MAX_CLIENTS, QUEUE_SIZE,
                         stats.loopMaxUs, stats.serialOverflows, stats.retries, stats.recovered, stats.connRefused};
  h += F(",\"st\":[");
  for (size_t i = 0; i < sizeof(st) / sizeof(st[0]); i++) { if (i) h += ','; h += st[i]; }
  h += F("],\"sc\":[");
  h += busScan.active ? 1 : 0;
  h += ',';
  h += busScan.next > busScan.first ? busScan.next - 1 : busScan.first;
  h += ',';
  h += busScan.first;
  h += ',';
  h += busScan.last;
  h += ',';
  h += busScan.found;
  h += F("],\"wr\":[");   // Dernière écriture demandée depuis la page
  h += webWrite.id;    h += ',';
  h += webWrite.state; h += ',';
  h += webWrite.exc;

  // Équipements, triés par adresse
  h += F("],\"dev\":[");
  bool first = true;
  for (uint16_t addr = 1, done = 0; addr <= 247; addr = done) {
    done = 248;   // Prochaine adresse présente (tri sans tableau intermédiaire)
    const SlaveStats* s = nullptr;
    for (const auto& x : slaves)
      if (x.addr == addr) s = &x;
      else if (x.addr > addr && x.addr < done) done = x.addr;
    if (!s) continue;
    if (!first) h += ',';
    first = false;
    h += '[';
    h += s->addr;           h += ',';
    h += s->lastResult;     h += ',';
    h += s->lastException;  h += ',';
    h += s->responses;      h += ',';
    h += s->requests;       h += ',';
    h += s->lastRttMs;      h += ',';
    if (s->responses) h += now - s->lastSeen;
    else h += F("-1");
    h += ',';
    h += s->timeouts;       h += ',';
    h += s->garbled;        h += ',';
    h += s->maxGapOkUs;     h += ',';
    h += s->retries;        h += ',';
    h += s->recovered;
    h += ']';
  }

  // Diagnostic : dernières réponses abîmées, la plus récente d'abord
  h += F("],\"ga\":[");
  for (uint8_t i = 0; const GarbledEvent* g = garbledEvent(i); i++) {
    if (i) h += ',';
    h += '[';
    h += now - g->at;   h += ',';
    h += g->slave;      h += ',';
    h += g->fn;         h += ',';
    h += g->start;      h += ',';
    h += g->count;      h += ',';
    h += g->expected;   h += ',';
    h += g->received;   h += ',';
    h += g->chunks;     h += ',';
    h += g->maxGapUs;
    h += ']';
  }

  if (!withRegs) {                // Onglet Registres fermé : ni registres ni lectures demandées
    h += F("]}");
    endChunked(h);
    return;
  }

  // Registres : la table est déjà triée, on regroupe les adresses consécutives.
  // s=N : seulement l'équipement N (la page n'affiche qu'un équipement à la fois s'il y en a plusieurs)
  const long only = server.arg("s").toInt();
  String withRegsList;             // Équipements ayant des registres mémorisés (pour le sélecteur)
  uint8_t listed = 0;              // Dernier équipement ajouté à withRegsList (table triée par équipement)
  h += F("],\"reg\":[");
  first = true;
  for (uint16_t i = 0; i < regCount;) {
    uint16_t j = i;
    uint16_t age = regAge(regs[i]);
    while (j + 1 < regCount && regs[j + 1].slave == regs[i].slave && regs[j + 1].fn == regs[i].fn &&
           regs[j + 1].addr == regs[j].addr + 1) {
      j++;
      age = max(age, regAge(regs[j]));
    }
    if (regs[i].slave != listed) {
      listed = regs[i].slave;
      if (withRegsList.length()) withRegsList += ',';
      withRegsList += listed;
    }
    if (only > 0 && regs[i].slave != only) { i = j + 1; continue; }
    if (!first) h += ',';
    first = false;
    h += '[';
    h += regs[i].slave; h += ',';
    h += regs[i].fn;    h += ',';
    h += regs[i].addr;  h += ',';
    h += age;
    h += F(",[");
    for (uint16_t k = i; k <= j; k++) { if (k > i) h += ','; h += regs[k].value; }
    h += F("]]");
    const RegValue last = regs[j];
    // Pendant l'envoi, la passerelle a pu ajouter ou retirer des registres (la table se décale) :
    // on reprend juste après le dernier registre envoyé, ni doublon ni débordement
    i = flush(h) ? regIndexAfter(last.slave, last.fn, last.addr) : j + 1;
  }

  h += F("],\"rd\":[");
  h += withRegsList;
  h += F("],\"w\":[");
  first = true;
  for (uint8_t i = 0; i < WATCH_MAX; i++) {
    const Watch& w = watches[i];
    if (!w.slave) continue;
    if (!first) h += ',';
    first = false;
    h += '[';
    h += i;               h += ',';
    h += w.slave;         h += ',';
    h += w.fn;            h += ',';
    h += w.start;         h += ',';
    h += w.count;         h += ',';
    h += w.lastResult;    h += ',';
    h += w.lastException;
    h += ']';
  }
  h += F("]}");
  endChunked(h);
}

static void sendAsset(const char* type, PGM_P content, size_t len) {
  server.sendHeader(F("Cache-Control"), F("max-age=31536000, immutable"));
  server.setContentLength(len);
  server.send(200, type, "");
  sendPieces(content, len);   // Directement depuis la flash, sans copie en RAM ni arrêt de la passerelle
}

static bool parseIp(const char* name, uint32_t& out) {
  IPAddress ip;
  if (!ip.fromString(server.arg(name))) return false;
  out = (uint32_t)ip;
  return true;
}

static void handleSave() {
  if (!checkAuth() || !checkToken()) return;

  GatewayConfig c = config;   // On valide tout avant de modifier la config active

  // Wi-Fi
  String ssid = server.arg("ssid");
  ssid.trim();
  const String& pass = server.arg("pass");
  if (ssid.length() > 32) return sendMessagePage(F("SSID trop long (32 caractères max)."), false);
  if (pass.length() && (pass.length() < 8 || pass.length() > 64))
    return sendMessagePage(F("Le mot de passe Wi-Fi doit faire entre 8 et 64 caractères."), false);
  const bool ssidChanged = ssid != c.ssid;
  strlcpy(c.ssid, ssid.c_str(), sizeof(c.ssid));
  if (pass.length()) strlcpy(c.password, pass.c_str(), sizeof(c.password));
  else if (ssidChanged) c.password[0] = 0;   // Nouveau réseau sans mot de passe = réseau ouvert

  // Adresse IP
  c.dhcp = server.arg("dhcp") != "0";
  if (!c.dhcp) {
    if (!parseIp("ip", c.ip) || !parseIp("gw", c.gateway) || !parseIp("mask", c.subnet) || !c.ip || !c.subnet)
      return sendMessagePage(F("Adresse IP, passerelle ou masque invalide."), false);
    if (server.arg("dns").length() == 0) c.dns = c.gateway;
    else if (!parseIp("dns", c.dns)) return sendMessagePage(F("Adresse DNS invalide."), false);
  }

  // Modbus RTU
  uint32_t baud = server.arg("baud").toInt();
  long fmt = server.arg("fmt").toInt();
  if (!isValidBaud(baud)) return sendMessagePage(F("Vitesse invalide."), false);
  if (fmt < 0 || fmt >= FMT_COUNT) return sendMessagePage(F("Format série invalide."), false);
  c.baud = baud;
  c.serialFormat = (uint8_t)fmt;
  if (server.hasArg("de")) {   // Absent (ancien formulaire, outil) : inchangé
    const long de = server.arg("de").toInt();
    if (de < 0 || de > 255 || (de && !boardDePinValid((uint8_t)de)))
      return sendMessagePage(F("Broche DE/RE invalide."), false);
    c.rs485De = (uint8_t)de;
  }

  // Nom de la passerelle
  if (server.hasArg("name")) {
    String name = server.arg("name");
    name.trim();
    if (name.length() > 32) return sendMessagePage(F("Nom trop long (32 octets au plus, un accent en compte 2)."), false);
    strlcpy(c.name, name.c_str(), sizeof(c.name));
  }

  // Mot de passe administrateur
  const String& admin = server.arg("admin");
  if (admin.length()) {
    if (admin.length() < 8 || admin.length() > 32)
      return sendMessagePage(F("Le mot de passe administrateur doit faire entre 8 et 32 caractères."), false);
    strlcpy(c.adminPassword, admin.c_str(), sizeof(c.adminPassword));
  }

  config = c;
  if (!configSave()) return sendMessagePage(F("Erreur d'écriture en flash."), false);

  String info = F("<p>La passerelle redémarre. ");
  if (!config.ssid[0])
    info += String(F("Connectez-vous à l'AP <b>")) + netApName() + F("</b> puis ouvrez http://") + netApIP().toString() + '/';
  else if (!config.dhcp)
    info += String(F("Nouvelle adresse&nbsp;: <a href=\"http://")) + ipStr(config.ip) + F("/\">http://") + ipStr(config.ip) + F("/</a>");
  else
    info += F("L'adresse est attribuée par le DHCP (voir la box/le routeur).");
#if BOARD_HAS_ETHERNET
  info += F(" Sans Ethernet ni Wi-Fi, l'AP de secours s'ouvrira après 2&nbsp;minutes.</p>");
#else
  info += F(" Si la connexion Wi-Fi échoue, l'AP de secours s'ouvrira après 2&nbsp;minutes.</p>");
#endif

  sendMessagePage(F("Configuration enregistrée."), true, info);
  scheduleRestart(1500);
}

static void handleRegWatch() {
  if (!checkAuth() || !checkToken()) return;
  const long slave = server.arg("slave").toInt();
  const long fn    = server.arg("fn").toInt();
  const long start = server.arg("start").toInt();
  const long count = server.arg("count").toInt();
  const long gap   = server.arg("gap").toInt();   // Absent : 0 (pas d'espacement)
  if (slave < 1 || slave > 247 || fn < 1 || fn > 4 || start < 0 || start > 65535 || count < 1 || count > 65535 ||
      gap < 0 || gap > WATCH_MAX_GAP_MS || !watchAdd(slave, fn, start, count, gap))
    return sendMessagePage(F("Lecture impossible : paramètres invalides (125 registres au plus) ou liste pleine "
                             "(supprimez une lecture avec &times;)."), false);
  readSlave = slave;
  actionDone();
}

// Écriture d'une bobine ou de registres depuis une fiche d'appareil (onglet Registres). Réponse : {"id":N},
// puis l'état dans /data ("wr" : numéro, WriteState, code d'exception).
static void handleRegWrite() {
  if (!checkAuth() || !checkToken()) return;
  if (safeMode) return sendMessagePage(F("Mode sans échec : la partie Modbus est arrêtée."), false);
  const long slave = server.arg("slave").toInt();
  const long fn    = server.arg("fn").toInt();
  const long addr  = server.arg("addr").toInt();
  const long gap   = server.arg("gap").toInt();
  uint16_t v[2];
  uint8_t n = 0;
  const String& vs = server.arg("v");   // Une ou deux valeurs (0 à 65535), séparées par une virgule
  for (int p = 0; p < (int)vs.length() && n < 3;) {
    int q = vs.indexOf(',', p);
    if (q < 0) q = vs.length();
    const String part = vs.substring(p, q);
    const long x = part.toInt();
    if (!part.length() || x < 0 || x > 65535 || (x == 0 && part != "0")) { n = 9; break; }
    if (n < 2) v[n] = (uint16_t)x;
    n++;
    p = q + 1;
  }
  if (slave < 1 || slave > 247 || addr < 0 || addr > 65535 || gap < 0 || gap > WATCH_MAX_GAP_MS || n < 1 || n > 2)
    return sendMessagePage(F("Écriture impossible : paramètres invalides."), false);
  const uint16_t id = webWriteStart(slave, fn, addr, v, n, gap);
  if (!id) return sendMessagePage(F("Écriture impossible : une autre écriture est en cours, ou paramètres invalides."), false);
  String j = F("{\"id\":");
  j += id;
  j += '}';
  server.send(200, F("application/json"), j);
}

static void handleRegDel() {
  if (!checkAuth() || !checkToken()) return;
  const long i = server.arg("i").toInt();
  if (i >= 0 && i < WATCH_MAX) watchRemove(i);
  actionDone();
}

static void handleBusScan() {
  if (!checkAuth() || !checkToken()) return;
  const long from = server.arg("from").toInt();
  const long to   = server.arg("to").toInt();
  if (from < 1 || to > 247 || from > to)
    return sendMessagePage(F("Plage d'adresses invalide (de 1 à 247)."), false);
  scanFrom = from;
  scanTo   = to;
  busScanStart(from, to);
  actionDone();
}

static void handleBusStop() {
  if (!checkAuth() || !checkToken()) return;
  busScanStop();
  actionDone();
}

static void handleBusClear() {
  if (!checkAuth() || !checkToken()) return;
  busStatsClear();
  actionDone();
}

static void handleReboot() {
  if (!checkAuth() || !checkToken()) return;
  sendMessagePage(F("Redémarrage en cours..."), true,
                  F("<script>setTimeout(function(){location.href='/'},12000)</script><p>La page se rechargera dans 12&nbsp;secondes.</p>"));
  scheduleRestart(1000);
}

static void handleFactory() {
  if (!checkAuth() || !checkToken()) return;
  configDefaults(config);
  if (!configSave()) return sendMessagePage(F("Erreur d'écriture en flash."), false);
  sendMessagePage(F("Réglages par défaut restaurés. Redémarrage en cours..."), true);
  scheduleRestart(1000);
}

// ---------- Mise à jour OTA ----------

static bool   updateStarted = false;
static String updateError;

// Appelé pour chaque morceau du fichier reçu
// Firmware de l'autre carte (les deux sont dans chaque release) : refusé, il ne démarrerait pas et la carte ne
// serait plus joignable que par l'USB. Contrôle sur le nom du fichier puis sur l'en-tête de l'image.
static const char* otaFileNameError(String name) {
  name.toLowerCase();
#if defined(ESP32)
  if (name.endsWith(".gz")) return "fichier compressé (.gz) : l'ESP32 n'accepte que le fichier esp32s3-eth-firmware.bin";
  if (name.indexOf("factory") >= 0) return "image d'usine (factory) : elle sert au premier chargement par l'USB, envoyez esp32s3-eth-firmware.bin";
#else
  if (name.indexOf("esp32") >= 0) return "ce fichier est prévu pour l'ESP32-S3-ETH, choisissez firmware.bin ou firmware.bin.gz";
#endif
  return nullptr;
}

static const char* otaImageError(const uint8_t* b, size_t n) {
#if defined(ESP32)
  // En-tête étendu de l'image ESP32 : identifiant de la puce aux octets 12 et 13
  if (n < 16 || b[0] != 0xE9) return "ce fichier n'est pas un firmware ESP32";
  if ((uint16_t)(b[12] | b[13] << 8) != CONFIG_IDF_FIRMWARE_CHIP_ID) return "ce firmware est prévu pour une autre puce que l'ESP32-S3";
#else
  // Image ESP8266 : point d'entrée (octets 4 à 7) en IRAM, de 0x40100000 à 0x4010FFFF. Celui d'une image
  // ESP32 est ailleurs. Un fichier compressé (1F 8B) est vérifié après décompression par le chargeur de démarrage.
  if (n >= 8 && b[0] == 0xE9) {
    const uint32_t entry = b[4] | b[5] << 8 | b[6] << 16 | (uint32_t)b[7] << 24;
    if ((entry & 0xFFFF0000) != 0x40100000) return "ce firmware n'est pas prévu pour l'ESP8266";
  }
#endif
  return nullptr;
}

static void handleUpdateUpload() {
  HTTPUpload& up = server.upload();

  switch (up.status) {
    case UPLOAD_FILE_START:
      updateStarted = true;
      updateError = "";
      if (!isAuthenticated()) {
        updateError = F("Non autorisé");
      } else if (server.arg("t") != token) {
        updateError = F("Page expirée, rechargez-la et recommencez");
      } else if (const char* e = otaFileNameError(up.filename)) {
        updateError = e;
      } else {
        Serial.printf_P(PSTR("OTA : réception de %s\r\n"), up.filename.c_str());
#if defined(ESP32)
        if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) updateError = UPDATE_ERROR();   // Partition OTA libre entière
#else
        // Toute la place libre (alignée sur un secteur) : la taille exacte est vérifiée par Update.end()
        uint32_t maxSize = (ESP.getFreeSketchSpace() - 0x1000) & 0xFFFFF000;
        if (!Update.begin(maxSize, U_FLASH)) updateError = UPDATE_ERROR();
#endif
      }
      break;

    case UPLOAD_FILE_WRITE:
      // Début du fichier : firmware prévu pour une autre puce refusé avant toute écriture en flash
      if (!updateError.length() && Update.progress() == 0) {
        if (const char* e = otaImageError(up.buf, up.currentSize)) updateError = e;
      }
      if (!updateError.length() && Update.write(up.buf, up.currentSize) != up.currentSize)
        updateError = UPDATE_ERROR();   // Ex. : le fichier n'est pas un firmware
      break;

    case UPLOAD_FILE_END:
      if (!updateError.length()) {
        if (Update.end(true)) Serial.printf_P(PSTR("OTA : %u octets écrits\r\n"), (unsigned)up.totalSize);
        else updateError = UPDATE_ERROR();
      }
      break;

    case UPLOAD_FILE_ABORTED:
      if (Update.isRunning()) Update.end();
      updateError = F("Transfert interrompu");
      break;
  }
  delay(0);
}

// Appelé une fois la requête entièrement reçue
static void handleUpdateDone() {
  if (!checkAuth()) {
    if (Update.isRunning()) Update.end();
  } else {
    if (!updateStarted) updateError = F("Aucun fichier reçu");
    if (updateError.length()) {
      Serial.printf_P(PSTR("OTA : échec (%s)\r\n"), updateError.c_str());
      if (Update.isRunning()) Update.end();
      sendMessagePage("Échec de la mise à jour&nbsp;: " + htmlEscape(updateError) + ". L'ancien firmware est conservé.", false);
    } else {
      sendMessagePage(F("Mise à jour réussie. Redémarrage en cours..."), true,
                      F("<script>setTimeout(function(){location.href='/'},15000)</script>"
                        "<p>La page se rechargera dans 15&nbsp;secondes.</p>"));
      scheduleRestart(1500);
    }
  }
  updateStarted = false;
  updateError = "";
}

// Recherche des réseaux en tâche de fond : la page interroge /scan jusqu'à obtenir le résultat
// (un scan bloquant de ~2 s gèlerait le Modbus pendant ce temps).
static void handleScan() {
  if (!checkAuth()) return;
  int n = WiFi.scanComplete();
  if (server.hasArg("start") && n != WIFI_SCAN_RUNNING) {
    WiFi.scanDelete();                            // Nouvelle recherche : pas d'anciens résultats non lus
    n = WIFI_SCAN_FAILED;
  }
  if (n < 0) {                                    // Pas encore lancé ou en cours
    if (n == WIFI_SCAN_FAILED) WiFi.scanNetworks(true);
    server.send(202, F("application/json"), F("[]"));
    return;
  }
  String json;
  json.reserve(40 * n + 2);
  json += '[';
  for (int i = 0; i < n; i++) {
    const String ssid = WiFi.SSID(i);
    if (!ssid.length()) continue;                 // Réseau masqué
    bool dup = false;                             // Même SSID sur plusieurs bornes
    for (int j = 0; j < i && !dup; j++) dup = WiFi.SSID(j) == ssid;
    if (dup) continue;
    if (json.length() > 1) json += ',';
    json += F("{\"ssid\":\"");
    jsonEscapeTo(json, ssid);
    json += F("\",\"rssi\":");
    json += WiFi.RSSI(i);
    json += F(",\"open\":");
    json += WiFi.encryptionType(i) == WIFI_OPEN ? F("true}") : F("false}");
  }
  json += ']';
  WiFi.scanDelete();
  server.send(200, F("application/json"), json);
}

static void handleNotFound() {
  // Portail captif : sur l'AP, toute adresse inconnue renvoie vers la page de configuration
  if (isApClient()) {
    server.sendHeader(F("Location"), String(F("http://")) + netApIP().toString() + '/', true);
    server.send(302, F("text/plain"), "");
    return;
  }
  server.send(404, F("text/plain"), F("Page introuvable"));
}

// ---------- API ----------

void webBegin(bool safe, const char* boot) {
  safeMode = safe;
  bootInfo = boot;
  snprintf(token, sizeof(token), "%08x%08x", (unsigned)boardRandom(), (unsigned)boardRandom());

  uint32_t hash = 2166136261UL;                 // FNV-1a de la date de compilation
  for (const char* p = __DATE__ __TIME__; *p; p++) hash = (hash ^ (uint8_t)*p) * 16777619UL;
  snprintf(assetTag, sizeof(assetTag), "%08x", (unsigned)hash);

  server.on("/", HTTP_GET, handleRoot);
  server.on("/s.css", HTTP_GET, [] { sendAsset("text/css", CSS, sizeof(CSS) - 1); });
  server.on("/a.js", HTTP_GET, [] { sendAsset("application/javascript", JS, sizeof(JS) - 1); });
  server.on("/favicon.ico", HTTP_GET, [] { server.send(204); });
  server.on("/data", HTTP_GET, handleData);
  server.on("/save", HTTP_POST, handleSave);
  server.on("/reboot", HTTP_POST, handleReboot);
  server.on("/factory", HTTP_POST, handleFactory);
  server.on("/scan", HTTP_GET, handleScan);
  server.on("/busscan", HTTP_POST, handleBusScan);
  server.on("/busstop", HTTP_POST, handleBusStop);
  server.on("/busclear", HTTP_POST, handleBusClear);
  server.on("/regwatch", HTTP_POST, handleRegWatch);
  server.on("/regdel", HTTP_POST, handleRegDel);
  server.on("/regwrite", HTTP_POST, handleRegWrite);
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.onNotFound(handleNotFound);
  server.begin();
}

void webLoop() {
  if (dnsActive) dns.processNextRequest();
  server.handleClient();
  if (restartPending && millis() - restartSince >= restartDelay) {   // Par différence (voir clock.h)
    delay(100);
    ESP.restart();
  }
}

void webStartCaptive(const IPAddress& apIP) {
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dnsActive = dns.start(53, "*", apIP);
}

void webStopCaptive() {
  if (dnsActive) dns.stop();
  dnsActive = false;
}
