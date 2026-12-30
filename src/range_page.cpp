// SPDX-License-Identifier: GPL-3.0-or-later
#include "range_page.h"

#include <ArduinoJson.h>

#include "rf_devices.h"

namespace Gw {
namespace {

WebServer *web = nullptr;

const char kPage[] = R"html(<!DOCTYPE html><html lang="pl"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Pomocnik anteny</title><style>
body{font:15px/1.5 Helvetica,Arial,sans-serif;background:#00d151;color:#222;margin:0;padding:20px 10px 70px}
.b{background:#fff;border-radius:10px;padding:12px 16px;max-width:720px;box-sizing:border-box;margin:0 auto 12px}
h3{font-weight:300;font-size:23px;margin:0 0 6px}p{margin:6px 0}
select,input:not([type]),button,a{font:inherit;box-sizing:border-box;width:100%;border-radius:10px;padding:11px 12px;margin:5px 0}
select,input:not([type]){border:1px solid #ccc;background:#fff;color:#222}
button,a{display:block;border:0;background:#000;color:#fff;text-align:center;text-decoration:none;cursor:pointer}
button:disabled{background:#999}
#p{font-size:84px;font-weight:bold;line-height:1.1;text-align:center}
#o{text-align:center;font-size:18px}
.ok{color:#00852b}.mid{color:#a87400}.bad{color:#c62828}.old{color:#999}
.g{height:14px;border-radius:7px;background:#e6e8eb;overflow:hidden;margin:8px 0}
.g i{display:block;height:14px;width:0;background:currentColor}
svg{width:100%;height:70px;display:block}
small{color:#666}table{width:100%;border-collapse:collapse}
td,th{text-align:left;border-top:1px solid #e6e8eb;padding:7px 6px 7px 0}th{border:0;font-size:13px;color:#666}
tr.top td{font-weight:bold;color:#00852b}label{display:block;margin:8px 0}
nav{position:fixed;left:0;right:0;bottom:0;z-index:5;background:#00d151;padding:8px 10px}nav a{max-width:720px;margin:0 auto}
</style></head><body><div class="b"><h3>Pomocnik ustawiania anteny</h3>
<select id="s"><option value="">wybierz urządzenie...</option></select>
<p id="m">Wybierz czujnik, pilota albo licznik. Na liście jest wszystko, co bramka słyszała od uruchomienia.</p></div>
<div class="b" id="w" hidden><div id="p" class="old">–</div><div id="o">czekam na odbiór</div><div class="g" id="g"><i id="gi"></i></div>
<svg viewBox="0 0 300 70" preserveAspectRatio="none"><polyline id="l" fill="none" stroke="#00852b" stroke-width="2" vector-effect="non-scaling-stroke"/></svg>
<p id="a"></p><label><input type="checkbox" id="z"> dźwięk przy każdym odbiorze (wyższy ton = lepszy zasięg)</label><small id="q"></small></div>
<div class="b" id="c" hidden><h3>Porównanie miejsc</h3>
<p id="h"></p><input id="i" maxlength="40" autocomplete="off"><button id="k" disabled>Zapisz to miejsce</button><button id="r">Zacznij to miejsce od nowa</button>
<table id="t"></table><p id="e" hidden><small>Dotknij nazwy, żeby ją zmienić.</small></p></div><nav><a href="/">Wróć do panelu</a></nav><script>
function pct(d){return d>=-40?100:d<=-100?0:Math.floor((d+100)*100/60);}
function word(p){return p>=60?'bardzo dobry':p>=40?'dobry':p>=20?'średni':'słaby';}
function cls(p){return p>=40?'ok':p>=20?'mid':'bad';}
function fresh(){return{last:null,n:0,sum:0,t0:0,pts:[]};}
// true = nowy odbiór. Pierwszy odczyt po wejściu jest stary, daje tylko punkt odniesienia.
function feed(s,m,now){if(s.last===null){s.last=m.c;s.t0=now;return false;}
if(m.c===s.last)return false;s.n+=m.c>s.last?m.c-s.last:m.c;s.last=m.c;s.sum+=m.r;
s.pts.push(m.r);if(s.pts.length>60)s.pts.shift();s.k=(s.k||0)+1;return true;}
function avg(s){return s.k?s.sum/s.k:null;}
function rate(s,now){var t=(now-s.t0)/60000;return t>0?s.n/t:0;}
function best(l){var b=-1;for(var i=0;i<l.length;i++)if(b<0||l[i].d>l[b].d)b=i;return b;}
var E=function(i){return document.getElementById(i);},S=fresh(),P=[],no=1,ctx=null,hum=null,busy=false,MIN=5;
// Cichy ton w tle nie daje głośnikom zasnąć, bo uśpione połykają krótki dźwięk
function sound(on){try{if(on){ctx=ctx||new(window.AudioContext||window.webkitAudioContext)();ctx.resume();
if(!hum){hum=ctx.createOscillator();var g=ctx.createGain();hum.frequency.value=40;g.gain.value=.001;hum.connect(g);g.connect(ctx.destination);hum.start();}
beep(10,.6);beep(50,1);beep(90,1.4);}else if(hum){hum.stop();hum=null;}}catch(e){E('q').textContent='Ta przeglądarka nie odtworzy dźwięku.';}}
function beep(p,w){if(!ctx)return;ctx.resume();var t=ctx.currentTime+(w||.02),o=ctx.createOscillator(),g=ctx.createGain();
o.type='triangle';o.frequency.value=300+p*9;g.gain.setValueAtTime(0,t);g.gain.linearRampToValueAtTime(.6,t+.02);g.gain.setValueAtTime(.6,t+.26);g.gain.linearRampToValueAtTime(0,t+.3);
o.connect(g);g.connect(ctx.destination);o.start(t);o.stop(t+.32);}
function note(){var q=E('q');q.textContent=ctx&&ctx.state==='running'?'♪ pip':'Przeglądarka zablokowała dźwięk. Odznacz i zaznacz pole.';setTimeout(function(){q.textContent='';},900);}
function draw(){var x=S.pts,t='';for(var i=0;i<x.length;i++)t+=(x.length>1?i*300/(x.length-1):0)+','+(67-pct(x[i])*.64)+' ';E('l').setAttribute('points',t);
var a=avg(S),now=Date.now();E('a').textContent=a===null?'Naciśnij pilota albo poczekaj, aż czujnik nada.':
'Średnio w tym miejscu: '+pct(a)+' % ('+Math.round(a)+' dBm), odebrano '+S.n+', '+rate(S,now).toFixed(1)+' na minutę';
E('k').disabled=S.k===undefined||S.k<MIN;E('h').textContent=E('k').disabled?'Zbierz co najmniej '+MIN+' odbiorów (jest '+(S.k||0)+'), potem zapisz miejsce.':
'Zapisz, przestaw antenę lub bramkę i zmierz jeszcze raz.';}
function table(){var t=E('t'),b=best(P);t.textContent='';E('e').hidden=!P.length;E('i').placeholder='nazwa, np. parapet (albo Miejsce '+no+')';if(!P.length)return;
var row=function(c,tag,top){var r=document.createElement('tr');if(top)r.className='top';c.forEach(function(v){var d=document.createElement(tag);d.textContent=v;r.appendChild(d);});t.appendChild(r);return r;};
row(['miejsce','średni zasięg','na minutę'],'th');P.forEach(function(p,i){var r=row([p.name+(i==b&&P.length>1?' – najlepsze':''),pct(p.d)+' % ('+Math.round(p.d)+' dBm)',p.v.toFixed(1)],'td',i==b&&P.length>1);
r.firstChild.style.cursor='pointer';r.firstChild.onclick=function(){var x=prompt('Nazwa miejsca',p.name);if(x&&x.trim()){p.name=x.trim().slice(0,40);table();}};});}
function again(){S=fresh();E('p').textContent='–';E('p').className='old';E('o').textContent='czekam na odbiór';E('gi').style.width='0';draw();}
function show(m,now){var n=feed(S,m,now),p=m.p;E('p').textContent=p+' %';E('p').className=E('g').className='';
var old=!S.k;E('p').className=old?'old':cls(p);E('g').className='g '+(old?'old':cls(p));E('gi').style.width=Math.max(3,p)+'%';
var a=Math.round(m.a/1000);E('o').textContent=word(p)+', '+m.r+' dBm, '+(a<2?'teraz':a<120?a+' s temu':Math.round(a/60)+' min temu');
if(n&&E('z').checked){beep(p);note();}draw();}
function poll(){var k=E('s').value;if(!k||busy||document.hidden)return;busy=true;
fetch('/zasieg/dane?k='+encodeURIComponent(k),{cache:'no-store'}).then(function(r){if(!r.ok)throw 0;return r.json();}).then(function(j){
if(k!==E('s').value)return;E('m').textContent='';if(j.d.length)show(j.d[0],Date.now());else E('o').textContent='bramka jeszcze go nie słyszała od uruchomienia';})
.catch(function(){E('m').textContent='Bramka nie odpowiada. Jeśli ją przestawiasz, poczekaj, aż połączy się z WiFi.';}).then(function(){busy=false;});}
function list(){return fetch('/zasieg/dane',{cache:'no-store'}).then(function(r){return r.json();}).then(function(j){var s=E('s');
j.d.forEach(function(d){for(var i=0;i<s.options.length;i++)if(s.options[i].value===d.k)return;
var o=document.createElement('option');o.value=d.k;o.textContent=d.n;s.appendChild(o);});}).catch(function(){});}
function pick(){P=[];no=1;table();again();var on=!!E('s').value;E('w').hidden=E('c').hidden=!on;if(on)poll();}
E('z').onchange=function(){sound(this.checked);};E('s').onchange=pick;E('r').onclick=again;
E('k').onclick=function(){P.push({name:E('i').value.trim()||'Miejsce '+no,d:avg(S),v:rate(S,Date.now())});no++;E('i').value='';table();again();};
E('i').onkeydown=function(e){if(e.key==='Enter'&&!E('k').disabled)E('k').click();};
list().then(function(){var k=new URLSearchParams(location.search).get('k');if(!k)return;var s=E('s');s.value=k;
if(s.value!==k){var o=document.createElement('option');o.value=o.textContent=k;s.appendChild(o);s.value=k;}pick();});
setInterval(poll,1000);setInterval(function(){if(!document.hidden)list();},15000);
</script></body></html>)html";

// Bez "k" lista wszystkich słyszanych, z "k" jedno urządzenie
void sendData() {
  String key = web->arg("k");
  JsonDocument doc;
  JsonArray list = doc["d"].to<JsonArray>();
  uint32_t now = millis();
  for (int i = 0; i < rfDevices.discoveredCount(); i++) {
    const DiscoveredDevice *d = rfDevices.discovered(i);
    if (!d || d->count == 0 || (key.length() && key != d->key)) continue;
    JsonObject o = list.add<JsonObject>();
    int dev = rfDevices.findDevice(d->key);
    o["k"] = d->key;
    if (dev >= 0 && rfDevices.device(dev).name[0]) {
      o["n"] = rfDevices.device(dev).name;
    } else {
      o["n"] = String(d->label) + " (" + d->key + ")";
    }
    o["r"] = d->rssi;
    o["p"] = rssiToPercent(d->rssi);
    o["c"] = d->count;
    o["a"] = now - d->lastSeenMs;
  }
  String out;
  serializeJson(doc, out);
  web->sendHeader("Cache-Control", "no-store");
  web->send(200, "application/json; charset=utf-8", out);
}

}  // namespace

void rangePageBegin(WebServer *server) {
  web = server;
  web->on("/zasieg", HTTP_GET, []() {
    web->sendHeader("Cache-Control", "no-store");
    web->send_P(200, "text/html; charset=utf-8", kPage, sizeof(kPage) - 1);
  });
  web->on("/zasieg/dane", HTTP_GET, sendData);
}

}  // namespace Gw
