// Page web : état, équipements RS485 et registres (en direct), configuration, mise à jour OTA.
// Le serveur envoie la structure de la page ; les données qui changent (compteurs, équipements,
// registres) sont envoyées en JSON compact par /data et affichées par le navigateur : l'ESP n'a pas
// à fabriquer des dizaines de Ko de HTML à chaque actualisation, le Modbus est moins ralenti.

#include "web.h"
#include "config.h"
#include "network.h"
#include "gateway.h"
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include <Updater.h>

static ESP8266WebServer server(80);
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
:root{--bg:#0a0f1e;--card:#10182b;--card2:#141f37;--in:#0b1324;--line:#22304b;--text:#e6ebf5;--muted:#8b98b4;--acc:#38bdf8;--acc2:#818cf8;--ok:#22c55e;--warn:#f59e0b;color-scheme:dark}
*{box-sizing:border-box}
body{margin:0;font:15px/1.45 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif;color:var(--text);min-height:100vh;
background:radial-gradient(900px 500px at 0% -10%,rgba(56,189,248,.13),transparent 60%),radial-gradient(900px 500px at 100% 0%,rgba(129,140,248,.12),transparent 60%),var(--bg)}
header{display:flex;align-items:center;gap:12px;flex-wrap:wrap;max-width:1200px;margin:0 auto;padding:22px 18px 8px}
.logo{width:40px;height:40px;border-radius:12px;background:linear-gradient(135deg,var(--acc),var(--acc2));display:grid;place-items:center;font-weight:800;color:#0a0f1e;font-size:.9em}
h1{font-size:1.15em;margin:0;font-weight:650}.sub{color:var(--muted);font-size:.82em}
.pill{margin-left:auto;display:inline-flex;align-items:center;gap:8px;padding:6px 13px;border-radius:99px;background:var(--card);border:1px solid var(--line);font-size:.82em;color:var(--muted)}
.dot{width:8px;height:8px;border-radius:50%;background:var(--ok);box-shadow:0 0 10px var(--ok)}.dot.ap{background:var(--warn);box-shadow:0 0 10px var(--warn)}
main{max-width:1200px;margin:0 auto;padding:10px 18px 36px}
.grid{display:grid;gap:16px;grid-template-columns:repeat(auto-fit,minmax(340px,1fr));margin-bottom:16px}
.card{background:linear-gradient(180deg,var(--card2),var(--card));border:1px solid var(--line);border-radius:18px;padding:18px 20px;box-shadow:0 10px 30px rgba(0,0,0,.28)}
.wide{grid-column:1/-1}.g2c{grid-template-columns:repeat(auto-fit,minmax(min(100%,340px),1fr))}@media(min-width:760px){.g2c{grid-template-columns:1fr 1fr}}@media(min-width:1060px){.g2{grid-column:span 2}}.scroll{overflow-x:auto}
h2{font-size:.74em;text-transform:uppercase;letter-spacing:.13em;color:var(--muted);margin:0 0 14px;font-weight:650}
h3{font-size:.98em;margin:0 0 6px;font-weight:650}
label{display:block;margin:12px 0 5px;font-size:.84em;color:var(--muted)}
input,select{width:100%;padding:10px 12px;background:var(--in);border:1px solid var(--line);border-radius:10px;color:var(--text);font-size:.95em;outline:none}
input:focus,select:focus{border-color:var(--acc);box-shadow:0 0 0 3px rgba(56,189,248,.16)}
button{padding:9px 15px;border:1px solid var(--line);border-radius:10px;background:#1a2542;color:var(--text);font-size:.9em;cursor:pointer;transition:border-color .15s,background .15s}
button:hover{border-color:var(--acc);background:#1f2c4f}
.primary{background:linear-gradient(135deg,var(--acc),var(--acc2));border:0;color:#07101f;font-weight:700;width:100%;padding:13px}
.danger{background:rgba(239,68,68,.1);border-color:rgba(239,68,68,.45);color:#fca5a5}
table{width:100%;border-collapse:collapse;font-size:.9em}
td,th{padding:7px 4px;border-bottom:1px solid rgba(255,255,255,.05)}
th{text-align:left;color:var(--muted);font-weight:500;font-size:.78em}
.kv td:first-child{color:var(--muted)}.kv td:last-child{text-align:right;font-weight:550}
.num td,.num th{text-align:right;font-variant-numeric:tabular-nums}.num td:first-child,.num th:first-child{text-align:left}
.mono{font-family:ui-monospace,SFMono-Regular,Consolas,monospace;font-size:.92em}
.b{display:inline-block;padding:2px 9px;border-radius:99px;font-size:.76em;font-weight:650;white-space:nowrap}
.bok{background:rgba(34,197,94,.14);color:#86efac}.bex{background:rgba(245,158,11,.15);color:#fcd34d}.ber{background:rgba(239,68,68,.15);color:#fca5a5}
.msg{padding:12px 15px;border-radius:12px;margin-bottom:14px;border:1px solid}
.ok{background:rgba(34,197,94,.09);border-color:rgba(34,197,94,.35);color:#bbf7d0}.err{background:rgba(239,68,68,.09);border-color:rgba(239,68,68,.35);color:#fecaca}
.hint{font-size:.8em;color:var(--muted);margin-top:9px}
.row{display:flex;gap:18px}.row label{display:flex;align-items:center;gap:7px;margin:4px 0;color:var(--text);font-size:.95em}.row input{width:auto}
.line{display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin-top:14px}.line input{width:6.5em}.line select{width:auto}.line span{color:var(--muted);font-size:.84em}
.inline{display:inline-block;margin:0 8px 0 0}
#nets button{display:block;width:100%;text-align:left;margin-top:6px}
input[type=file]{padding:8px;margin-bottom:10px}progress{width:100%;height:8px;margin-top:12px;display:none;accent-color:var(--acc)}
.devs{display:grid;gap:14px;grid-template-columns:repeat(auto-fit,minmax(310px,1fr))}
.dev{background:rgba(11,19,36,.7);border:1px solid var(--line);border-radius:14px;padding:14px 16px}
.run{margin-top:12px}
.dh{display:flex;justify-content:space-between;align-items:center;gap:10px;flex-wrap:wrap}.dh h3{margin:0}.dh select{width:auto;padding:5px 9px;font-size:.82em}
.prof{display:grid;gap:4px 22px;grid-template-columns:repeat(auto-fit,minmax(250px,1fr));margin:8px 0 2px}
.prof h4{font-size:.7em;text-transform:uppercase;letter-spacing:.12em;color:var(--acc);margin:10px 0 2px;font-weight:650}
.prof td.o{color:var(--muted);font-weight:400}.run summary{font-size:.8em;color:var(--muted);padding:4px 0}.run summary b{color:var(--text);font-weight:600}
.f{color:var(--acc);font-weight:650}.neg{color:var(--muted);font-size:.85em}
.x{padding:1px 9px;font-size:.85em;margin-left:8px}
.wl{display:flex;justify-content:space-between;align-items:center;padding:7px 0;border-bottom:1px solid rgba(255,255,255,.05);font-size:.88em}
.empty{color:var(--muted);font-size:.9em;padding:6px 0}
a{color:var(--acc)}
.tabs{display:flex;gap:6px;overflow-x:auto;white-space:nowrap;margin:4px 0 18px;padding:5px;background:var(--card);border:1px solid var(--line);border-radius:14px;width:fit-content;max-width:100%}
.tabs button{border:0;background:none;color:var(--muted);padding:8px 16px;border-radius:10px;font-weight:600}
.tabs button:hover{color:var(--text);background:#1a2542}
.tabs button.on{background:linear-gradient(135deg,var(--acc),var(--acc2));color:#07101f}
.js .tab{display:none}.js .tab.on{display:block}
.kpis{display:grid;gap:12px;grid-template-columns:repeat(auto-fit,minmax(170px,1fr));margin-bottom:16px}
.kpi{background:linear-gradient(180deg,var(--card2),var(--card));border:1px solid var(--line);border-radius:14px;padding:12px 16px}
.kpi span{display:block;font-size:.72em;text-transform:uppercase;letter-spacing:.1em;color:var(--muted)}
.kpi b{display:block;font-size:1.45em;font-weight:650;margin-top:4px;font-variant-numeric:tabular-nums}
.kpi b.w{color:var(--warn)}.kpi b.g{color:#86efac}
.bar{display:flex;flex-wrap:wrap;gap:10px;align-items:center;justify-content:space-between;margin-bottom:6px}
.chips{display:flex;flex-wrap:wrap;gap:6px}.chips button{padding:5px 12px;border-radius:99px;font-size:.84em}
.chips button.on{background:linear-gradient(135deg,var(--acc),var(--acc2));color:#07101f;border:0;font-weight:650}
.fm{display:flex;align-items:center;gap:8px;margin:0;font-size:.8em}.fm select{width:auto;padding:6px 10px}
details>summary{cursor:pointer;list-style:none}details>summary::-webkit-details-marker{display:none}
details>summary:before{content:'▸';display:inline-block;width:1em;color:var(--muted);transition:transform .15s}
details[open]>summary:before{transform:rotate(90deg)}
)CSS";

static const char JS[] PROGMEM = R"JS(
const $=i=>document.getElementById(i),T=document.querySelector('main').dataset.t,TB=document.querySelectorAll('.tabs button');
let tab='',tm,scanning=0,sel=+localStorage.mbsel||0,fm=localStorage.mbfm||'f',last,pv;
const ds={};   // État ouvert/fermé des blocs repliables, conservé entre deux actualisations
function show(n,init){if(!$('t-'+n))n=TB.length?TB[0].dataset.t:'';tab=n;
document.querySelectorAll('.tab').forEach(e=>e.classList.toggle('on',e.id=='t-'+n));TB.forEach(b=>b.classList.toggle('on',b.dataset.t==n));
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
// ---- Profils : registres connus d'un modèle, affichés avec nom, unité et échelle (lecture seule) ----
// g : groupes [titre, [[fonction, adresse, nom, format]]] ; fonction 0 = valeur calculée ; w : plages relues
const MA=['Arrêt','Marche'],tC=v=>v<=-649||v>=3000?'sonde absente':(v/10).toFixed(1)+' °C',
PR={lg:{n:'PAC LG Therma V',w:[[1,0,4],[2,0,17],[3,0,10],[4,0,14],[4,16,9]],
h:"D'après la table Modbus LG des Therma V à RS485 intégré (9600 8N1). Valeurs relues toutes les 2,5 s tant que cette page est ouverte, sans rien écrire dans la PAC.",g:[
['Fonctionnement',[[1,0,'Chauffage / rafraîchissement',MA],[3,0,'Mode demandé',{0:'Rafraîchissement',3:'Auto',4:'Chauffage'}],
[4,1,'Groupe extérieur',["À l'arrêt",'Rafraîchit','Chauffe']],[2,3,'Compresseur',MA],[2,1,'Circulateur',MA],[2,4,'Dégivrage',['Non','En cours']],
[2,10,'Appoint électrique 1',MA],[2,11,'Appoint électrique 2',MA],[1,2,'Mode silencieux',MA],[4,0,'Défaut',v=>v?'CH'+String(v).padStart(2,'0'):'Aucun']]],
['Eau',[[4,3,'Départ (sortie PAC)',tC],[4,2,'Retour (entrée PAC)',tC],[4,8,'Débit',v=>(v/10).toFixed(1)+' L/min'],
[0,0,'Puissance thermique (calculée)',g=>{const q=g(4,8),o=g(4,3),i=g(4,2);return q&&o&&i&&o[0]>-649&&i[0]>-649?(q[0]/600*4.186*(o[0]-i[0])/10).toFixed(1)+' kW':'–'}],
[4,12,'Extérieur',tC],[4,7,'Ambiance circuit 1',tC],[4,5,'Ballon eau chaude',tC]]],
['Consignes',[[3,1,'Régulation sur',['Température de départ','Température de retour',"Température d'ambiance"]],[3,2,'Consigne circuit 1',tC],
[1,1,'Eau chaude sanitaire',MA],[3,8,'Consigne eau chaude',tC]]],
['Circuit frigorifique',[[4,24,'Compresseur',v=>v+' Hz ('+v*60+' tr/min)'],[4,22,'Haute pression',v=>(v/100).toFixed(2)+' bar'],
[4,23,'Basse pression',v=>(v/100).toFixed(2)+' bar'],[4,19,'Refoulement',tC],[4,18,'Aspiration',tC],[4,16,'Liquide',tC],
[4,20,'Entrée évaporateur',tC],[4,21,'Sortie évaporateur',tC]]]]}},
asked={},prOf=k=>PR[localStorage['mbpr'+k]];
// Ajouts et suppressions de lectures envoyés l'un après l'autre (l'ESP8266 accepte peu de connexions à la fois)
let pq=Promise.resolve();const post=(u,b)=>pq=pq.then(()=>fetch(u+'?j=1',{method:'POST',body:new URLSearchParams(b)})).catch(()=>null);
function profView(k,runs){const p=prOf(k);if(!p)return'';const m={};
runs.forEach(r=>r[4].forEach((x,i)=>m[r[1]+':'+(r[2]+i)]=[r[1]>2&&x>32767?x-65536:x,r[3]]));
const g=(f,a)=>m[f+':'+a];
return'<div class="prof">'+p.g.map(([t,l])=>'<div><h4>'+t+'</h4><table class="kv">'+l.map(([f,a,n,fm])=>{let v='–',c='';
if(!f)v=fm(g);else{const e=g(f,a);if(e){v=typeof fm=='function'?fm(e[0]):fm[e[0]]??e[0];if(e[1]>30)c=' class="o" title="Lu il y a '+ago(e[1])+'"'}}
return'<tr><td>'+n+'</td><td'+c+'>'+v+'</td></tr>'}).join('')+'</table></div>').join('')+'</div><div class="hint">'+p.h+'</div>'}
// Plages du profil demandées en lecture une fois (relues par la passerelle tant que la page est ouverte)
function profWatch(d){d.dev.forEach(v=>{const k=v[0],p=prOf(k);if(p)p.w.forEach(([f,a,n])=>{const id=k+':'+f+':'+a+':'+n;
if(asked[id]||d.w.some(w=>w[1]==k&&w[2]==f&&w[3]==a&&w[4]==n))return;asked[id]=1;
post('/regwatch',{t:T,slave:k,fn:f,start:a,count:n}).then(r=>{if(!r)delete asked[id]})})})}   // Réseau coupé : redemandée
function render(d){const s=d.st,now=Date.now();last=d;
if(pv&&now>pv[0])set('k1',((s[0]-pv[1])*1000/(now-pv[0])).toFixed(1));pv=[now,s[0]];
const on=d.dev.filter(v=>(v[1]==1||v[1]==2)&&v[6]>=0&&v[6]<60).length;set('k2',on+' / '+d.dev.filter(v=>v[3]).length);
const pc=x=>(x>=99.995?'100':x.toFixed(x>=99?2:1))+' %';
const k3=$('k3');if(k3){k3.textContent=s[0]?pc(100*s[1]/s[0]):'–';k3.className=s[0]&&s[1]<.99*s[0]?'w':s[0]?'g':''}
const k4=$('k4');if(k4){k4.textContent=d.ri+' dBm';k4.className=d.ri<-80?'w':''}
set('k5',Math.floor(d.up/86400)+' j '+Math.floor(d.up/3600)%24+' h');
set('cn',s[8]+' / '+s[9]);set('rq',s[0]);set('rs',s[1]);set('to',s[2]);set('rp',s[13]+' ('+s[14]+')');set('bz',s[3]);set('er',s[4]);set('bc',s[5]);
set('qu',s[6]+' ('+s[7]+') / '+s[10]);set('cr',s[15]);set('hp',d.hp+' octets');set('mb',d.mb+' octets');set('sk',d.sk+' octets');set('lp',(s[11]/1000).toFixed(1)+' ms (20 dernières s : '+(d.lr/1000).toFixed(1)+' ms)');set('ov',s[12]);set('up',dur(d.up));
scanning=d.sc[0];
const sc=scanning?'<div class="msg ok">Recherche en cours : adresse '+d.sc[1]+' (de '+d.sc[2]+' à '+d.sc[3]+'), '+d.sc[4]+' trouvé(s). <form class="inline" data-ajax method="post" action="/busstop">'+tok+'<button>Arrêter</button></form></div>':'';
let h=sc+(d.dev.length?'<table class="num"><tr><th>Adresse</th><th>État</th><th>Réussite</th><th>Temps</th><th>Vu il y a</th></tr>'+d.dev.map(v=>
'<tr><td><b>'+v[0]+'</b></td><td>'+badge(v[1],v[2])+'</td><td>'+(v[4]?pc(100*v[3]/v[4]):'–')+'</td><td>'+(v[3]?v[5]+' ms':'–')+'</td><td>'+ago(v[6])+'</td></tr>').join('')+'</table>'
:'<div class="empty">Aucun équipement pour l\'instant. Ils apparaissent dès qu\'un client Modbus les interroge, ou avec la recherche de l\'onglet Diagnostic.</div>');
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
const ae=document.activeElement;if(ae&&ae.dataset&&ae.dataset.pr!=null)return;   // Liste d'affichage ouverte : pas de mise à jour
$('regs').innerHTML=h}
function refresh(){clearTimeout(tm);if(!$('bus'))return;fetch(tab=='reg'?'/data'+(sel?'?s='+sel:''):'/data?r=0').then(r=>{if(!r.ok)throw 0;return r.json()}).then(render).catch(()=>{}).finally(()=>tm=setTimeout(refresh,scanning?1000:2500))}
document.addEventListener('submit',e=>{const f=e.target;if(!('ajax' in f.dataset))return;e.preventDefault();
fetch(f.action+'?j=1',{method:'POST',body:new URLSearchParams(new FormData(f))}).then(r=>r.ok?refresh():r.text().then(t=>{document.open();document.write(t);document.close()}))});
document.addEventListener('change',e=>{const k=e.target.dataset&&e.target.dataset.pr;if(k==null)return;const o=prOf(k);
if(e.target.value)localStorage['mbpr'+k]=e.target.value;else delete localStorage['mbpr'+k];
if(o&&last&&last.w)last.w.filter(w=>w[1]==k&&o.w.some(([f,a,n])=>w[2]==f&&w[3]==a&&w[4]==n)).forEach(w=>post('/regdel',{t:T,i:w[0]}));
Object.keys(asked).forEach(x=>{if(x.split(':')[0]==k)delete asked[x]});e.target.blur();pq.then(refresh)});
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

static String uptimeStr() {
  uint32_t s = uptimeSec();
  char buf[32];
  snprintf(buf, sizeof(buf), "%uj %02uh %02um %02us", s / 86400, (s / 3600) % 24, (s / 60) % 60, s % 60);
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
         "<title>Passerelle Modbus</title><link rel=\"stylesheet\" href=\"/s.css?v=");
  h += assetTag;
  h += F("\"></head><body><header><div class=\"logo\">MB</div><div><h1>Passerelle Modbus</h1>"
         "<div class=\"sub\">TCP &#8644; RTU &middot; v" FW_VERSION "</div></div><span class=\"pill\"><span class=\"dot");
  if (!netConnected()) h += F(" ap");
  h += F("\"></span>");
  h += netConnected() ? WiFi.localIP().toString() : String(F("AP de secours ")) + netApIP().toString();
  h += F("</span></header><main data-t=\"");
  h += token;
  h += F("\">");
}

static void pageFooter(String& h) {
  h += F("<script src=\"/a.js?v=");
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

static size_t sendRoom() {
  return (size_t)std::max(0, server.client().availableForWrite());
}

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
  h += F("<nav class=\"tabs\"><button data-t=\"etat\">Accueil</button><button data-t=\"reg\">Registres</button>"
         "<button data-t=\"diag\">Diagnostic</button><button data-t=\"cfg\">Réglages</button></nav>");

  // Accueil : l'essentiel, mis à jour en direct
  h += F("<div class=\"tab\" id=\"t-etat\"><div class=\"kpis\">"
         "<div class=\"kpi\"><span>Requêtes / s</span><b id=\"k1\">&ndash;</b></div>"
         "<div class=\"kpi\"><span>Équipements en ligne</span><b id=\"k2\">&ndash;</b></div>"
         "<div class=\"kpi\"><span>Réussite</span><b id=\"k3\">&ndash;</b></div>"
         "<div class=\"kpi\"><span>Signal Wi-Fi</span><b id=\"k4\">&ndash;</b></div>"
         "<div class=\"kpi\"><span>En marche depuis</span><b id=\"k5\">&ndash;</b></div></div>"
         "<div class=\"grid\"><section class=\"card g2\"><h2>Équipements RS485</h2>"
         "<div id=\"bus\"><div class=\"empty\">Chargement&hellip;</div></div></section>"
         "<section class=\"card\"><h2>Connexion</h2><table class=\"kv\">");
  if (netConnected()) {
    tableRow(h, F("Wi-Fi"), htmlEscape(WiFi.SSID()));
    tableRow(h, F("Adresse IP"), WiFi.localIP().toString() + (config.dhcp ? F(" (DHCP)") : F(" (fixe)")));
  } else {
    tableRow(h, F("Wi-Fi"), config.ssid[0] ? "Non connecté (" + htmlEscape(config.ssid) + ")" : String(F("Aucun réseau configuré")));
  }
  if (netApActive()) tableRow(h, F("AP de secours"), String(netApName()) + " &ndash; " + netApIP().toString());
  tableRow(h, F("Liaison RTU"), String(config.baud) + " bauds, " + serialFormatName(config.serialFormat));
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
  tableRow(h, F("Plus grand bloc libre"), String(ESP.getMaxFreeBlockSize()) + F(" octets"), "mb");
  tableRow(h, F("Pile libre au plus bas"), String(ESP.getFreeContStack()) + F(" octets"), "sk");
  tableRow(h, F("Boucle la plus lente"), F("&hellip;"), "lp");
  tableRow(h, F("Débordements série"), String(stats.serialOverflows), "ov");
  tableRow(h, F("En marche depuis"), uptimeStr(), "up");
  tableRow(h, F("Dernier démarrage"), bootInfo);
  tableRow(h, F("Firmware"), F("v" FW_VERSION " (" __DATE__ ")"));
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
         "<div class=\"bar\"><div id=\"chips\" class=\"chips\"></div><label class=\"fm\">Paires de registres "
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
  h += F("<div class=\"tab\" id=\"t-cfg\"><form method=\"post\" action=\"/save\" class=\"grid\">");
  tokenField(h);
  h += F("<section class=\"card\"><h2>Wi-Fi</h2>"
         "<label>Réseau (SSID)</label><input name=\"ssid\" maxlength=\"32\" value=\"");
  h += htmlEscape(config.ssid);
  h += F("\"><button type=\"button\" id=\"sb\" onclick=\"scan()\" style=\"margin-top:8px\">Rechercher les réseaux</button><div id=\"nets\"></div>"
         "<label>Mot de passe Wi-Fi</label><input type=\"password\" name=\"pass\" maxlength=\"64\" autocomplete=\"new-password\" placeholder=\"inchangé si vide\">"
         "<div class=\"hint\">Si le SSID change et que le mot de passe est vide, le réseau est considéré comme ouvert. "
         "SSID vide&nbsp;: la passerelle reste en mode point d'accès.</div></section>");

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
  h += F("\"></div></section>");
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
  h += F("</select><div class=\"hint\">RX = D6 (GPIO12), TX = D5 (GPIO14). Port Modbus TCP&nbsp;: 502.</div></section>");

  h += F("<section class=\"card\"><h2>Mot de passe administrateur</h2>"
         "<label>Nouveau mot de passe</label><input type=\"password\" name=\"admin\" maxlength=\"32\" autocomplete=\"new-password\" placeholder=\"inchangé si vide\">"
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
  h += F("<div class=\"grid\"><section class=\"card\"><h2>Mise à jour du firmware</h2>"
         "<form method=\"post\" action=\"/update?t=");
  h += token;
  h += F("\" enctype=\"multipart/form-data\" onsubmit=\"return upl(this)\">"
         "<input type=\"file\" name=\"firmware\" accept=\".bin,.gz\"><button>Installer</button>"
         "<progress id=\"pr\" max=\"100\" value=\"0\"></progress><div class=\"hint\" id=\"pt\">Fichier <b>firmware.bin</b> (ou .bin.gz) généré par PlatformIO. "
         "Actuel&nbsp;: ");
  h += ESP.getSketchSize() / 1024;
  h += F("&nbsp;Ko, place disponible&nbsp;: ");
  h += ESP.getFreeSketchSpace() / 1024;
  h += F("&nbsp;Ko. La configuration est conservée.</div></form></section>");

  h += F("<section class=\"card\"><h2>Maintenance</h2><form class=\"inline\" method=\"post\" action=\"/reboot\">");
  tokenField(h);
  h += F("<button>Redémarrer</button></form>"
         "<form class=\"inline\" method=\"post\" action=\"/factory\" onsubmit=\"return confirm('Revenir aux réglages par défaut ?')\">");
  tokenField(h);
  h += F("<button class=\"danger\">Réglages par défaut</button></form></section></div>");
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
  h += WiFi.RSSI();
  h += F(",\"hp\":");
  h += ESP.getFreeHeap();
  h += F(",\"mb\":");
  h += ESP.getMaxFreeBlockSize();
  h += F(",\"sk\":");
  h += ESP.getFreeContStack();   // Marge de pile minimale depuis le démarrage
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
  info += F(" Si la connexion Wi-Fi échoue, l'AP de secours s'ouvrira après 2&nbsp;minutes.</p>");

  sendMessagePage(F("Configuration enregistrée."), true, info);
  scheduleRestart(1500);
}

static void handleRegWatch() {
  if (!checkAuth() || !checkToken()) return;
  const long slave = server.arg("slave").toInt();
  const long fn    = server.arg("fn").toInt();
  const long start = server.arg("start").toInt();
  const long count = server.arg("count").toInt();
  if (slave < 1 || slave > 247 || fn < 1 || fn > 4 || start < 0 || start > 65535 || count < 1 || count > 65535 ||
      !watchAdd(slave, fn, start, count))
    return sendMessagePage(F("Lecture impossible : paramètres invalides (125 registres au plus) ou liste pleine "
                             "(supprimez une lecture avec &times;)."), false);
  readSlave = slave;
  actionDone();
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
      } else {
        Serial.printf_P(PSTR("OTA : réception de %s\r\n"), up.filename.c_str());
        // Toute la place libre (alignée sur un secteur) : la taille exacte est vérifiée par Update.end()
        uint32_t maxSize = (ESP.getFreeSketchSpace() - 0x1000) & 0xFFFFF000;
        if (!Update.begin(maxSize, U_FLASH)) updateError = Update.getErrorString();
      }
      break;

    case UPLOAD_FILE_WRITE:
      if (!updateError.length() && Update.write(up.buf, up.currentSize) != up.currentSize)
        updateError = Update.getErrorString();   // Ex. : le fichier n'est pas un firmware ESP8266
      break;

    case UPLOAD_FILE_END:
      if (!updateError.length()) {
        if (Update.end(true)) Serial.printf_P(PSTR("OTA : %u octets écrits\r\n"), up.totalSize);
        else updateError = Update.getErrorString();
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
    json += WiFi.encryptionType(i) == ENC_TYPE_NONE ? F("true}") : F("false}");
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
  snprintf(token, sizeof(token), "%08x%08x", ESP.random(), ESP.random());

  uint32_t hash = 2166136261UL;                 // FNV-1a de la date de compilation
  for (const char* p = __DATE__ __TIME__; *p; p++) hash = (hash ^ (uint8_t)*p) * 16777619UL;
  snprintf(assetTag, sizeof(assetTag), "%08x", hash);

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
